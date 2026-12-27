/* SPDX-License-Identifier: GPL-2.0-only */
/*
 * Userspace loader & live thermal/power telemetry bridge for scx_apple_clpc.
 *
 * - Auto-detects Apple Silicon E/P-core and cluster topology (up to 64 CPUs)
 * - Loads board-specific CLPC thresholds from apple_pmp_thermal policy_cfg
 *   (projected from live iBoot ADT) into BPF .rodata before verification
 * - Loads P-core Energy Model OPP power table from debugfs
 * - Populates utility/background cgroup IDs
 * - Feeds apple-pmp-thermal telemetry directly in-kernel at 4 ms from its typed
 *   tracepoint (zero userspace polling wakeups), with adaptive 50/10 Hz pread()
 *   fallback
 * - Cleanly detaches back to EEVDF+EAS on SIGINT/SIGTERM
 */

#define _GNU_SOURCE
#include <bpf/bpf.h>
#include <bpf/btf.h>
#include <bpf/libbpf.h>
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <getopt.h>
#include <signal.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

typedef uint8_t u8;
typedef uint32_t u32;
typedef int32_t s32;
typedef uint64_t u64;

#include "scx_apple_clpc_common.h"
#include "scx_apple_clpc.skel.h"

static volatile sig_atomic_t exit_req = 0;
static volatile sig_atomic_t dump_req = 0;

static void handle_sig(int sig)
{
	if (sig == SIGUSR1)
		dump_req = 1;
	else
		exit_req = 1;
}

static unsigned long long monotonic_ns(void)
{
	struct timespec ts;

	clock_gettime(CLOCK_MONOTONIC, &ts);
	return (unsigned long long)ts.tv_sec * 1000000000ULL + ts.tv_nsec;
}

static int read_uint_file(const char *path, unsigned int *out)
{
	FILE *f = fopen(path, "r");
	unsigned int val = 0;
	int ret;

	if (!f)
		return -errno;
	ret = fscanf(f, "%u", &val);
	fclose(f);
	if (ret != 1)
		return -EINVAL;
	*out = val;
	return 0;
}

static bool parse_u32_kv(const char *buf, const char *key, unsigned int *out)
{
	const char *p = strstr(buf, key);
	unsigned int val;

	if (!p)
		return false;
	p += strlen(key);
	if (sscanf(p, "%u", &val) == 1) {
		*out = val;
		return true;
	}
	return false;
}

static int cmp_u32_pair(const void *a, const void *b)
{
	const unsigned int *pa = a, *pb = b;

	return (pa[0] > pb[0]) - (pa[0] < pb[0]);
}

static u8 read_cpu_cluster_id(unsigned int cpu)
{
	char path[128];
	unsigned int val = 0;

	snprintf(path, sizeof(path),
		 "/sys/devices/system/cpu/cpu%u/topology/cluster_id", cpu);
	if (read_uint_file(path, &val) == 0 && val < 255)
		return (u8)val;

	snprintf(path, sizeof(path),
		 "/sys/devices/system/cpu/cpu%u/cpufreq/related_cpus", cpu);
	if (read_uint_file(path, &val) == 0 && val < 255)
		return (u8)val;

	return 0;
}

static void load_topology(struct scx_apple_clpc_bpf *skel)
{
	unsigned int caps[SCX_APPLE_MAX_CPUS] = {};
	u8 clusters[SCX_APPLE_MAX_CPUS] = {};
	unsigned int max_cap = 0, min_cap = 0xffffffffU;
	unsigned int ncpus = 0, np = 0, ne = 0;
	u64 pmask = 0, emask = 0;
	u8 seen_p_cl[SCX_APPLE_MAX_CLUSTERS];
	unsigned int nr_p_cl = 0;

	for (unsigned int c = 0; c < SCX_APPLE_MAX_CPUS; c++) {
		char path[128];

		snprintf(path, sizeof(path),
			 "/sys/devices/system/cpu/cpu%u/cpu_capacity", c);
		if (read_uint_file(path, &caps[c]) != 0)
			break;
		clusters[c] = read_cpu_cluster_id(c);
		ncpus = c + 1;
		if (caps[c] > max_cap)
			max_cap = caps[c];
		if (caps[c] < min_cap)
			min_cap = caps[c];
	}

	if (ncpus == 0) {
		fprintf(stderr, "scx_apple_clpc: using fallback topology (10 CPUs)\n");
		return;
	}

	for (unsigned int c = 0; c < SCX_APPLE_MAX_CPUS; c++) {
		skel->rodata->cpu_to_p_idx[c] = -1;
		skel->rodata->cpu_cluster[c] = clusters[c];
	}

	for (unsigned int c = 0; c < ncpus; c++) {
		bool is_p = (min_cap == max_cap) || (caps[c] == max_cap);

		if (is_p && np < SCX_APPLE_MAX_P_CPUS) {
			bool known = false;

			skel->rodata->p_cpus[np] = c;
			skel->rodata->cpu_to_p_idx[c] = (int)np;
			pmask |= (1ULL << c);
			np++;
			for (unsigned int k = 0; k < nr_p_cl; k++) {
				if (seen_p_cl[k] == clusters[c]) {
					known = true;
					break;
				}
			}
			if (!known && nr_p_cl < SCX_APPLE_MAX_CLUSTERS)
				seen_p_cl[nr_p_cl++] = clusters[c];
		} else if (ne < SCX_APPLE_MAX_E_CPUS) {
			skel->rodata->e_cpus[ne] = c;
			emask |= (1ULL << c);
			ne++;
		}
	}

	skel->rodata->nr_cpus = ncpus;
	skel->rodata->nr_p_cpus = np;
	skel->rodata->nr_e_cpus = ne;
	skel->rodata->nr_p_clusters = nr_p_cl ? nr_p_cl : 1U;
	skel->rodata->p_cpu_mask = pmask;
	skel->rodata->e_cpu_mask = emask;
	skel->rodata->e_cap = min_cap;
	skel->rodata->p_cap = max_cap;
	skel->rodata->e_util_thresh = (min_cap * 78U) / 100U;

	fprintf(stderr,
		"scx_apple_clpc: topology %u CPUs: %u P-cores (%u P-clusters, mask=%#llx cap=%u), %u E-cores (mask=%#llx cap=%u, thresh=%u)\n",
		ncpus, np, skel->rodata->nr_p_clusters,
		(unsigned long long)pmask, max_cap, ne,
		(unsigned long long)emask, min_cap,
		skel->rodata->e_util_thresh);
}

static void load_policy_cfg(struct scx_apple_clpc_bpf *skel)
{
	char buf[2048];
	FILE *f = fopen("/sys/module/apple_pmp_thermal/parameters/policy_cfg", "r");
	unsigned int v;

	/* Topology-scaled fallback before checking kernel ADT policy_cfg */
	if (skel->rodata->nr_p_cpus > 4) {
		skel->rodata->cfg_rot_engage_mw = (ROT_ENGAGE_MW * skel->rodata->nr_p_cpus) / 4U;
		skel->rodata->cfg_rot_disengage_mw = (ROT_DISENGAGE_MW * skel->rodata->nr_p_cpus) / 4U;
		skel->rodata->cfg_util_target_mw = (UTIL_STAGE1_MW * skel->rodata->nr_p_cpus) / 4U;
	}

	if (!f) {
		fprintf(stderr,
			"scx_apple_clpc: policy_cfg unavailable; using topology defaults (rot=%u/%u mW util=%u mW tc=%llums)\n",
			skel->rodata->cfg_rot_engage_mw,
			skel->rodata->cfg_rot_disengage_mw,
			skel->rodata->cfg_util_target_mw,
			(unsigned long long)(skel->rodata->cfg_perf_decay_tc_ns / 1000000ULL));
		return;
	}

	size_t n = fread(buf, 1, sizeof(buf) - 1, f);

	fclose(f);
	buf[n] = '\0';

	if (parse_u32_kv(buf, "rot_engage_mw=", &v) && v >= 500)
		skel->rodata->cfg_rot_engage_mw = v;
	if (parse_u32_kv(buf, "rot_disengage_mw=", &v) && v >= 500)
		skel->rodata->cfg_rot_disengage_mw = v;
	if (parse_u32_kv(buf, "rot_min_cores=", &v) && v >= 1)
		skel->rodata->cfg_rot_min_cores = v;
	if (parse_u32_kv(buf, "util_target_mw=", &v) && v >= 2000)
		skel->rodata->cfg_util_target_mw = v;
	if (parse_u32_kv(buf, "perf_down_tc_ms=", &v) && v >= 1)
		skel->rodata->cfg_perf_decay_tc_ns = (u64)v * 1000000ULL;

	fprintf(stderr,
		"scx_apple_clpc: loaded policy_cfg (rot=%u/%u mW min_cores=%u util_tgt=%u mW perf_down_tc=%llums)\n",
		skel->rodata->cfg_rot_engage_mw,
		skel->rodata->cfg_rot_disengage_mw,
		skel->rodata->cfg_rot_min_cores,
		skel->rodata->cfg_util_target_mw,
		(unsigned long long)(skel->rodata->cfg_perf_decay_tc_ns / 1000000ULL));
}

static void load_p_energy_model(struct scx_apple_clpc_bpf *skel)
{
	static const unsigned int fallback_p_opps[] = {
		279, 396, 510, 632, 818, 1014, 1188, 1456, 1733, 2031,
		2337, 2485, 2763, 3192, 3077, 3067, 3062, 3062, 5389, 5006,
	};
	unsigned int pairs[SCX_APPLE_MAX_OPPS][2];
	unsigned int n = 0;
	char dirpath[128];
	DIR *d;

	snprintf(dirpath, sizeof(dirpath),
		 "/sys/kernel/debug/energy_model/cpu%u", skel->rodata->p_cpus[0]);
	d = opendir(dirpath);
	if (d) {
		struct dirent *de;

		while ((de = readdir(d)) != NULL && n < SCX_APPLE_MAX_OPPS) {
			char fpath[512], ppath[512];
			unsigned int freq = 0, pwr_uw = 0;

			if (strncmp(de->d_name, "ps:", 3) != 0)
				continue;
			snprintf(fpath, sizeof(fpath), "%s/%s/frequency", dirpath, de->d_name);
			snprintf(ppath, sizeof(ppath), "%s/%s/power", dirpath, de->d_name);
			if (read_uint_file(fpath, &freq) == 0 &&
			    read_uint_file(ppath, &pwr_uw) == 0) {
				pairs[n][0] = freq;
				pairs[n][1] = pwr_uw / 1000U;
				n++;
			}
		}
		closedir(d);
	}

	if (n > 0) {
		qsort(pairs, n, sizeof(pairs[0]), cmp_u32_pair);
		for (unsigned int i = 0; i < n; i++)
			skel->bss->telem.p_opp_mw[i] = pairs[i][1];
		skel->bss->telem.nr_p_opps = n;
		fprintf(stderr, "scx_apple_clpc: loaded %u P-core Energy Model OPPs (%u..%u mW)\n",
			n, pairs[0][1], pairs[n - 1][1]);
	} else {
		n = sizeof(fallback_p_opps) / sizeof(fallback_p_opps[0]);
		for (unsigned int i = 0; i < n; i++)
			skel->bss->telem.p_opp_mw[i] = fallback_p_opps[i];
		skel->bss->telem.nr_p_opps = n;
		fprintf(stderr, "scx_apple_clpc: using fallback P-core OPP table (%u entries)\n", n);
	}
}

static void refresh_util_cgroups(int map_fd)
{
	static const struct {
		const char *path;
		unsigned char cls;
	} cgroups[] = {
		{ "/sys/fs/cgroup/system.slice/nix-daemon.service", TASK_CLASS_UTIL },
		{ "/sys/fs/cgroup/system.slice/nix-daemon.socket", TASK_CLASS_UTIL },
		{ "/sys/fs/cgroup/background.slice", TASK_CLASS_BG },
		{ "/sys/fs/cgroup/user.slice/user-1000.slice/user@1000.service/background.slice", TASK_CLASS_BG },
	};

	for (size_t i = 0; i < sizeof(cgroups) / sizeof(cgroups[0]); i++) {
		struct stat st;

		if (stat(cgroups[i].path, &st) == 0) {
			uint64_t id = (uint64_t)st.st_ino;
			unsigned char cls = cgroups[i].cls;

			bpf_map_update_elem(map_fd, &id, &cls, BPF_ANY);
		}
	}
}

struct telem_fds {
	int power_status_fd;
	int profile_fd;
};

static ssize_t pread_sysfs_fd(int *fdp, const char *path, char *buf, size_t cap)
{
	ssize_t n;

	if (*fdp < 0) {
		*fdp = open(path, O_RDONLY | O_CLOEXEC);
		if (*fdp < 0)
			return -1;
	}
	n = pread(*fdp, buf, cap - 1, 0);
	if (n <= 0) {
		close(*fdp);
		*fdp = open(path, O_RDONLY | O_CLOEXEC);
		if (*fdp < 0)
			return -1;
		n = pread(*fdp, buf, cap - 1, 0);
		if (n <= 0) {
			close(*fdp);
			*fdp = -1;
			return -1;
		}
	}
	buf[n] = '\0';
	return n;
}

static bool poll_telemetry(struct scx_apple_clpc_bpf *skel, struct telem_fds *fds)
{
	char buf[2048];
	ssize_t n;
	unsigned int v;

	n = pread_sysfs_fd(&fds->power_status_fd,
			   "/sys/module/apple_pmp_thermal/parameters/power_status",
			   buf, sizeof(buf));
	if (n > 0) {
		if (parse_u32_kv(buf, "p_mw=", &v))
			skel->bss->telem.p_mw = v;
		if (parse_u32_kv(buf, "e_mw=", &v))
			skel->bss->telem.e_mw = v;
		if (parse_u32_kv(buf, "gpu_mw=", &v))
			skel->bss->telem.gpu_mw = v;
		if (parse_u32_kv(buf, "ptd_budget_mw=", &v) && v > 0)
			skel->bss->telem.pkg_mw = v;
		if (parse_u32_kv(buf, "skin_mc=", &v))
			skel->bss->telem.skin_mc = v;
		if (parse_u32_kv(buf, "util_mw=", &v) && v > 0)
			skel->bss->telem.util_mw = v;
		if (parse_u32_kv(buf, "bg_mw=", &v))
			skel->bss->telem.bg_mw = v;
		if (parse_u32_kv(buf, "rec_p=", &v) && v > 0)
			skel->bss->telem.rec_p_cores = v;
		else
			skel->bss->telem.rec_p_cores = skel->rodata->nr_p_cpus;
		if (parse_u32_kv(buf, "high_e=", &v))
			skel->bss->telem.high_e = v ? 1 : 0;
		{
			const char *pc = strstr(buf, "pcore_mw=");

			if (pc) {
				pc += 9;
				for (unsigned int i = 0; i < SCX_APPLE_MAX_P_CPUS; i++) {
					char *end = NULL;
					unsigned long mw = strtoul(pc, &end, 10);

					if (end == pc)
						break;
					skel->bss->telem.pcore_mw[i] = (unsigned int)mw;
					if (*end != ',')
						break;
					pc = end + 1;
				}
			}
		}
	}

	n = pread_sysfs_fd(&fds->profile_fd, "/sys/firmware/acpi/platform_profile",
			   buf, sizeof(buf));
	if (n > 0)
		skel->bss->telem.low_power = (strncmp(buf, "low-power", 9) == 0) ? 1 : 0;
	else
		skel->bss->telem.low_power = 0;

	skel->bss->telem.update_ns = monotonic_ns();

	return (skel->bss->telem.p_mw + skel->bss->telem.e_mw >= 1500U) ||
	       (skel->bss->telem.gpu_mw >= 1500U) ||
	       (skel->bss->telem.high_e != 0) ||
	       (skel->bss->telem.low_power != 0) ||
	       (skel->bss->telem.rec_p_cores < skel->rodata->nr_p_cpus) ||
	       (skel->bss->stats.rot_engaged != 0) ||
	       (skel->bss->stats.util_stage != 0) ||
	       (skel->bss->stats.bg_stage != 0);
}

/* Whether the running thermal governor, module or built in, has the tracepoint. */
static bool kernel_has_telem_tracepoint(void)
{
	static const char type[] = "btf_trace_apple_pmp_sched_telem_tp";
	struct btf *vmlinux = btf__load_vmlinux_btf();
	struct btf *mod;
	bool found;

	if (!vmlinux)
		return false;
	found = btf__find_by_name_kind(vmlinux, type, BTF_KIND_TYPEDEF) > 0;
	mod = found ? NULL : btf__load_module_btf("apple_pmp_thermal", vmlinux);
	if (mod)
		found = btf__find_by_name_kind(mod, type, BTF_KIND_TYPEDEF) > 0;
	btf__free(mod);
	btf__free(vmlinux);
	return found;
}

static void print_stats(const struct scx_apple_clpc_bpf *skel)
{
	const struct scx_apple_stats *st = &skel->bss->stats;
	const struct scx_apple_telem *tm = &skel->bss->telem;
	unsigned int np = skel->rodata->nr_p_cpus;

	fprintf(stderr,
		"scx_apple_clpc: p=%umW(est=%u) e=%umW pkg=%umW util=%umW(s%u:%u%%) bg=%umW(s%u:%u%%) rec_p=%u/%u rot=%u(pref=%#llx migr=%#llx evict=%llu xcl=%llu) kpush=%llu lat_b=%llu tmr=%llu enq(E=%llu P=%llu U=%llu B=%llu L=%llu pin=%llu) turns=%llu res_ms=[",
		tm->p_mw, st->est_p_mw, tm->e_mw, tm->pkg_mw,
		tm->util_mw, st->util_stage, st->util_effort / 10000U,
		tm->bg_mw, st->bg_stage, st->bg_effort / 10000U,
		st->active_p_cap, tm->rec_p_cores,
		st->rot_engaged,
		(unsigned long long)st->pref_mask,
		(unsigned long long)st->migr_mask,
		st->nr_rot_evicts, st->nr_rot_xcluster_picks,
		st->nr_kern_pushes,
		st->nr_lat_boosts, st->nr_timer_ticks,
		st->nr_enq_e, st->nr_enq_p, st->nr_enq_util, st->nr_enq_bg,
		st->nr_enq_local, st->nr_enq_pin, st->nr_turns);
	for (unsigned int i = 0; i < np && i < SCX_APPLE_MAX_P_CPUS; i++)
		fprintf(stderr, "%s%llu", i ? "," : "",
			st->p_residency_ns[i] / 1000000ULL);
	fprintf(stderr, "]\n");
}

int main(int argc, char **argv)
{
	struct scx_apple_clpc_bpf *skel = NULL;
	struct bpf_link *link = NULL;
	struct bpf_link *telem_link = NULL;
	unsigned int stats_interval_s = 0;
	bool want_kpush;
	int opt, err;

	while ((opt = getopt(argc, argv, "s:h")) != -1) {
		switch (opt) {
		case 's':
			stats_interval_s = (unsigned int)atoi(optarg);
			break;
		default:
			fprintf(stderr, "Usage: %s [-s stats_interval_sec]\n", argv[0]);
			return opt == 'h' ? 0 : 1;
		}
	}

	signal(SIGINT, handle_sig);
	signal(SIGTERM, handle_sig);
	signal(SIGUSR1, handle_sig);

	libbpf_set_strict_mode(LIBBPF_STRICT_ALL);

	skel = scx_apple_clpc_bpf__open();
	if (!skel) {
		fprintf(stderr, "scx_apple_clpc: failed to open BPF skeleton\n");
		return 1;
	}

	load_topology(skel);
	load_policy_cfg(skel);

	want_kpush = kernel_has_telem_tracepoint();
	bpf_program__set_autoload(skel->progs.on_pmp_sched_telem, want_kpush);

	err = scx_apple_clpc_bpf__load(skel);
	if (err && want_kpush) {
		fprintf(stderr,
			"scx_apple_clpc: telemetry tracepoint load failed (%d), falling back to userspace pread()\n",
			err);
		scx_apple_clpc_bpf__destroy(skel);
		skel = scx_apple_clpc_bpf__open();
		if (!skel)
			return 1;
		load_topology(skel);
		load_policy_cfg(skel);
		want_kpush = false;
		bpf_program__set_autoload(skel->progs.on_pmp_sched_telem, false);
		err = scx_apple_clpc_bpf__load(skel);
	}
	if (err) {
		fprintf(stderr, "scx_apple_clpc: failed to load BPF program: %s (%d)\n",
			strerror(-err), err);
		goto cleanup;
	}

	struct telem_fds fds = { .power_status_fd = -1, .profile_fd = -1 };
	bool active;
	unsigned long long last_cg_ns, last_stats_ns;

	load_p_energy_model(skel);
	refresh_util_cgroups(bpf_map__fd(skel->maps.util_cgroups));
	active = poll_telemetry(skel, &fds);

	if (want_kpush) {
		telem_link = bpf_program__attach(skel->progs.on_pmp_sched_telem);
		if (!telem_link) {
			fprintf(stderr,
				"scx_apple_clpc: telemetry tracepoint attach failed (%s), using userspace pread()\n",
				strerror(errno));
			want_kpush = false;
		}
	}

	link = bpf_map__attach_struct_ops(skel->maps.apple_clpc_ops);
	if (!link) {
		fprintf(stderr, "scx_apple_clpc: failed to attach sched_ext ops: %s\n",
			strerror(errno));
		err = -errno;
		goto cleanup;
	}

	fprintf(stderr,
		"scx_apple_clpc: attached (AppleCLPC Mode 2 + SMC 0x0c02/0x0c03 limiters, %s)\n",
		telem_link ? "kernel-direct 4 ms telemetry tracepoint active" :
			      "adaptive 50/10 Hz pread telemetry");

	last_cg_ns = monotonic_ns();
	last_stats_ns = last_cg_ns;

	while (!exit_req && !skel->bss->stats.exited) {
		unsigned long long now_ns;

		if (telem_link) {
			usleep(1000000);
			now_ns = monotonic_ns();
			if (!skel->bss->telem.update_ns ||
			    now_ns - skel->bss->telem.update_ns > 5000000000ULL)
				active = poll_telemetry(skel, &fds);
		} else {
			usleep(active ? 20000 : 100000);
			active = poll_telemetry(skel, &fds);
			now_ns = skel->bss->telem.update_ns;
		}
		if (now_ns - last_cg_ns >= 10000000000ULL) {
			refresh_util_cgroups(bpf_map__fd(skel->maps.util_cgroups));
			last_cg_ns = now_ns;
		}
		if (dump_req || (stats_interval_s > 0 &&
		    now_ns - last_stats_ns >= (unsigned long long)stats_interval_s * 1000000000ULL)) {
			dump_req = 0;
			last_stats_ns = now_ns;
			print_stats(skel);
		}
	}

	print_stats(skel);
	if (skel->bss->stats.exited) {
		fprintf(stderr, "scx_apple_clpc: exited by kernel (kind=%d); see dmesg\n",
			skel->bss->stats.exit_kind);
		err = -EIO;
	} else {
		fprintf(stderr, "scx_apple_clpc: detaching and returning to EEVDF+EAS\n");
	}
cleanup:
	if (fds.power_status_fd >= 0)
		close(fds.power_status_fd);
	if (fds.profile_fd >= 0)
		close(fds.profile_fd);
	bpf_link__destroy(telem_link);
	bpf_link__destroy(link);
	scx_apple_clpc_bpf__destroy(skel);
	return err ? 1 : 0;
}
