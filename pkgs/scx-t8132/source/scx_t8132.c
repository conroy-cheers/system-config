/* SPDX-License-Identifier: GPL-2.0-only */
/*
 * Userspace loader & live thermal/power telemetry bridge for scx_t8132.
 *
 * - Auto-detects M4 E-core / P-core topology from sysfs cpu_capacity
 * - Loads P-core Energy Model OPP power table from debugfs (with J713 fallback)
 * - Populates utility cgroup IDs (nix-daemon.service, background.slice, etc.)
 * - Feeds apple-pmp-thermal telemetry directly in-kernel at 4 ms via fentry
 *   (zero userspace polling wakeups), with adaptive 50/10 Hz pread() fallback
 * - Cleanly detaches back to EEVDF+EAS on SIGINT/SIGTERM
 */

#define _GNU_SOURCE
#include <bpf/bpf.h>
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

typedef uint32_t u32;
typedef int32_t s32;

#include "scx_t8132_common.h"
#include "scx_t8132.skel.h"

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

static int cmp_u32_pair(const void *a, const void *b)
{
	const unsigned int *pa = a, *pb = b;

	return (pa[0] > pb[0]) - (pa[0] < pb[0]);
}

static void load_topology(struct scx_t8132_bpf *skel)
{
	unsigned int caps[SCX_T8132_MAX_CPUS] = {};
	unsigned int max_cap = 0, min_cap = 0xffffffffU;
	unsigned int ncpus = 0, np = 0, ne = 0;
	unsigned int pmask = 0, emask = 0;

	for (unsigned int c = 0; c < SCX_T8132_MAX_CPUS; c++) {
		char path[128];

		snprintf(path, sizeof(path),
			 "/sys/devices/system/cpu/cpu%u/cpu_capacity", c);
		if (read_uint_file(path, &caps[c]) != 0)
			break;
		ncpus = c + 1;
		if (caps[c] > max_cap)
			max_cap = caps[c];
		if (caps[c] < min_cap)
			min_cap = caps[c];
	}

	if (ncpus == 0 || min_cap == max_cap) {
		fprintf(stderr, "scx_t8132: using built-in J713 M4 topology (10 CPUs)\n");
		return;
	}

	for (unsigned int c = 0; c < SCX_T8132_MAX_CPUS; c++)
		skel->rodata->cpu_to_p_idx[c] = -1;

	for (unsigned int c = 0; c < ncpus; c++) {
		if (caps[c] == max_cap && np < SCX_T8132_MAX_P_CPUS) {
			skel->rodata->p_cpus[np] = c;
			skel->rodata->cpu_to_p_idx[c] = (int)np;
			pmask |= (1U << c);
			np++;
		} else if (ne < SCX_T8132_MAX_E_CPUS) {
			skel->rodata->e_cpus[ne] = c;
			emask |= (1U << c);
			ne++;
		}
	}

	skel->rodata->nr_cpus = ncpus;
	skel->rodata->nr_p_cpus = np;
	skel->rodata->nr_e_cpus = ne;
	skel->rodata->p_cpu_mask = pmask;
	skel->rodata->e_cpu_mask = emask;
	skel->rodata->e_cap = min_cap;
	skel->rodata->p_cap = max_cap;
	skel->rodata->e_util_thresh = (min_cap * 78U) / 100U;

	fprintf(stderr,
		"scx_t8132: topology %u CPUs: %u P-cores (mask=%#x cap=%u), %u E-cores (mask=%#x cap=%u, thresh=%u)\n",
		ncpus, np, pmask, max_cap, ne, emask, min_cap,
		skel->rodata->e_util_thresh);
}

static void load_p_energy_model(struct scx_t8132_bpf *skel)
{
	/* Default J713 M4 Donan-P OPP table (mW per P-core) */
	static const unsigned int j713_p_opps[] = {
		279, 396, 510, 632, 818, 1014, 1188, 1456, 1733, 2031,
		2337, 2485, 2763, 3192, 3077, 3067, 3062, 3062, 5389, 5006,
	};
	unsigned int pairs[SCX_T8132_MAX_OPPS][2];
	unsigned int n = 0;
	char dirpath[128];
	DIR *d;

	snprintf(dirpath, sizeof(dirpath),
		 "/sys/kernel/debug/energy_model/cpu%u", skel->rodata->p_cpus[0]);
	d = opendir(dirpath);
	if (d) {
		struct dirent *de;

		while ((de = readdir(d)) != NULL && n < SCX_T8132_MAX_OPPS) {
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
		fprintf(stderr, "scx_t8132: loaded %u P-core Energy Model OPPs (%u..%u mW)\n",
			n, pairs[0][1], pairs[n - 1][1]);
	} else {
		n = sizeof(j713_p_opps) / sizeof(j713_p_opps[0]);
		for (unsigned int i = 0; i < n; i++)
			skel->bss->telem.p_opp_mw[i] = j713_p_opps[i];
		skel->bss->telem.nr_p_opps = n;
		fprintf(stderr, "scx_t8132: using built-in J713 P-core OPP table (%u entries)\n", n);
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

static bool poll_telemetry(struct scx_t8132_bpf *skel, struct telem_fds *fds)
{
	char buf[2048];
	FILE *f;
	ssize_t n;
	bool got_util = false;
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
		if (parse_u32_kv(buf, "util_mw=", &v) && v > 0) {
			skel->bss->telem.util_mw = v;
			got_util = true;
		}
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
			unsigned int c0, c1, c2, c3;

			if (pc && sscanf(pc + 9, "%u,%u,%u,%u", &c0, &c1, &c2, &c3) == 4) {
				skel->bss->telem.pcore_mw[0] = c0;
				skel->bss->telem.pcore_mw[1] = c1;
				skel->bss->telem.pcore_mw[2] = c2;
				skel->bss->telem.pcore_mw[3] = c3;
			}
		}
	}

	/* Read platform_profile (low-power -> macOS Low Power Mode E-cluster bias) */
	n = pread_sysfs_fd(&fds->profile_fd, "/sys/firmware/acpi/platform_profile",
			   buf, sizeof(buf));
	if (n > 0)
		skel->bss->telem.low_power = (strncmp(buf, "low-power", 9) == 0) ? 1 : 0;
	else
		skel->bss->telem.low_power = 0;

	/* Fallback for kernels before util_mw was exported in power_status */
	if (!got_util) {
		f = fopen("/sys/kernel/debug/apple-pmp-report/3803c0000.pmp-report", "r");
		if (f) {
			size_t r = fread(buf, 1, sizeof(buf) - 1, f);

			fclose(f);
			buf[r] = '\0';
			if (parse_u32_kv(buf, "util=", &v) && v > 0)
				skel->bss->telem.util_mw = v;
			if (parse_u32_kv(buf, "bg=", &v))
				skel->bss->telem.bg_mw = v;
		}
	}

	skel->bss->telem.update_ns = monotonic_ns();

	/* Active 50 Hz (20 ms) whenever loaded, rotating, or throttled; 10 Hz at quiet idle */
	return (skel->bss->telem.p_mw + skel->bss->telem.e_mw >= 1500U) ||
	       (skel->bss->telem.gpu_mw >= 1500U) ||
	       (skel->bss->telem.high_e != 0) ||
	       (skel->bss->telem.low_power != 0) ||
	       (skel->bss->telem.rec_p_cores < skel->rodata->nr_p_cpus) ||
	       (skel->bss->stats.rot_engaged != 0) ||
	       (skel->bss->stats.util_stage != 0) ||
	       (skel->bss->stats.bg_stage != 0);
}

static bool kernel_has_fentry_hook(const char *func_name)
{
	static const char * const paths[] = {
		"/sys/kernel/tracing/available_filter_functions",
		"/sys/kernel/debug/tracing/available_filter_functions",
	};
	char line[256];
	size_t len = strlen(func_name);

	for (size_t i = 0; i < sizeof(paths) / sizeof(paths[0]); i++) {
		FILE *f = fopen(paths[i], "r");

		if (!f)
			continue;
		while (fgets(line, sizeof(line), f)) {
			if (strncmp(line, func_name, len) == 0 &&
			    (line[len] == ' ' || line[len] == '\t' ||
			     line[len] == '\n' || line[len] == '\0')) {
				fclose(f);
				return true;
			}
		}
		fclose(f);
		return false;
	}
	return false;
}

static void print_stats(const struct scx_t8132_bpf *skel)
{
	const struct scx_t8132_stats *st = &skel->bss->stats;
	const struct scx_t8132_telem *tm = &skel->bss->telem;

	fprintf(stderr,
		"scx_t8132: p=%umW(est=%u) e=%umW pkg=%umW util=%umW(s%u:%u%%) bg=%umW(s%u:%u%%) rec_p=%u/%u rot=%u(pref=%#x migr=%#x evict=%llu) kpush=%llu lat_b=%llu tmr=%llu enq(E=%llu P=%llu U=%llu B=%llu L=%llu) res_ms=[%llu,%llu,%llu,%llu]\n",
		tm->p_mw, st->est_p_mw, tm->e_mw, tm->pkg_mw,
		tm->util_mw, st->util_stage, st->util_effort / 10000U,
		tm->bg_mw, st->bg_stage, st->bg_effort / 10000U,
		st->active_p_cap, tm->rec_p_cores,
		st->rot_engaged, st->pref_mask, st->migr_mask, st->nr_rot_evicts,
		st->nr_kern_pushes,
		st->nr_lat_boosts, st->nr_timer_ticks,
		st->nr_enq_e, st->nr_enq_p, st->nr_enq_util, st->nr_enq_bg,
		st->nr_enq_local,
		st->p_residency_ns[0] / 1000000ULL,
		st->p_residency_ns[1] / 1000000ULL,
		st->p_residency_ns[2] / 1000000ULL,
		st->p_residency_ns[3] / 1000000ULL);
}

int main(int argc, char **argv)
{
	struct scx_t8132_bpf *skel = NULL;
	struct bpf_link *link = NULL;
	struct bpf_link *fentry_link = NULL;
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

	skel = scx_t8132_bpf__open();
	if (!skel) {
		fprintf(stderr, "scx_t8132: failed to open BPF skeleton\n");
		return 1;
	}

	load_topology(skel);

	want_kpush = kernel_has_fentry_hook("apple_pmp_sched_telem_push");
	bpf_program__set_autoload(skel->progs.on_pmp_sched_telem, want_kpush);

	err = scx_t8132_bpf__load(skel);
	if (err && want_kpush) {
		fprintf(stderr,
			"scx_t8132: fentry push load failed (%d), falling back to userspace pread()\n",
			err);
		scx_t8132_bpf__destroy(skel);
		skel = scx_t8132_bpf__open();
		if (!skel)
			return 1;
		load_topology(skel);
		want_kpush = false;
		bpf_program__set_autoload(skel->progs.on_pmp_sched_telem, false);
		err = scx_t8132_bpf__load(skel);
	}
	if (err) {
		fprintf(stderr, "scx_t8132: failed to load BPF program: %s (%d)\n",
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
		fentry_link = bpf_program__attach(skel->progs.on_pmp_sched_telem);
		if (!fentry_link) {
			fprintf(stderr,
				"scx_t8132: fentry attach failed (%s), using userspace pread()\n",
				strerror(errno));
			want_kpush = false;
		}
	}

	link = bpf_map__attach_struct_ops(skel->maps.t8132_ops);
	if (!link) {
		fprintf(stderr, "scx_t8132: failed to attach sched_ext ops: %s\n",
			strerror(errno));
		err = -errno;
		goto cleanup;
	}

	fprintf(stderr,
		"scx_t8132: attached (AppleCLPC Mode 2 + SMC 0x0c02 utility limiter, %s)\n",
		fentry_link ? "kernel-direct 4 ms fentry push active" :
			      "adaptive 50/10 Hz pread telemetry");

	last_cg_ns = monotonic_ns();
	last_stats_ns = last_cg_ns;

	while (!exit_req && !skel->bss->stats.exited) {
		unsigned long long now_ns;

		if (fentry_link) {
			usleep(1000000); /* 0 Hz telemetry wakeups; 1 s maintenance loop */
			now_ns = monotonic_ns();
			/* Safety fallback if kernel push ever stalls > 5 s */
			if (!skel->bss->telem.update_ns ||
			    now_ns - skel->bss->telem.update_ns > 5000000000ULL)
				active = poll_telemetry(skel, &fds);
		} else {
			usleep(active ? 20000 : 100000); /* 50 Hz active / 10 Hz idle */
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
		fprintf(stderr, "scx_t8132: exited by kernel (kind=%d); see dmesg\n",
			skel->bss->stats.exit_kind);
		err = -EIO;
	} else {
		fprintf(stderr, "scx_t8132: detaching and returning to EEVDF+EAS\n");
	}
cleanup:
	if (fds.power_status_fd >= 0)
		close(fds.power_status_fd);
	if (fds.profile_fd >= 0)
		close(fds.profile_fd);
	bpf_link__destroy(fentry_link);
	bpf_link__destroy(link);
	scx_t8132_bpf__destroy(skel);
	return err ? 1 : 0;
}
