/* SPDX-License-Identifier: GPL-2.0-only */
/*
 * scx_apple_clpc - Chip-independent Apple Silicon (M1-M5) sched_ext BPF scheduler
 *
 * Implements AppleCLPC-grounded scheduling across Base, Pro, Max, and Ultra SoCs
 * (up to 64 CPUs, 32 P-cores, 16 E-cores, 8 clusters):
 * 1. Asymmetric E-first / P-cluster placement preserving P-cluster idle parking.
 * 2. General N-P-core AppleCLPC Mode 2 thermal rotation with multi-cluster
 *    thermal spreading, energy-weighted residency, and runtime-loaded ADT thresholds.
 * 3. SMC-TO-PPM 0x0c02 (utility_) & 0x0c03 (background_) two-stage PI + SFI throttling.
 * 4. Anti-droop schedutil cpuperf handoff with runtime-loaded downward filter TC.
 * 5. Kernel-direct 4 ms telemetry from the thermal governor's typed tracepoint.
 */

#include "scx_apple_clpc_vmlinux.h"
#include <bpf/bpf_helpers.h>
#include <bpf/bpf_core_read.h>
#include <bpf/bpf_tracing.h>
#include "scx_apple_clpc_common.h"

#define BPF_STRUCT_OPS(name, args...) \
	SEC("struct_ops/" #name) BPF_PROG(name, ##args)
#define BPF_STRUCT_OPS_SLEEPABLE(name, args...) \
	SEC("struct_ops.s/" #name) BPF_PROG(name, ##args)

char _license[] SEC("license") = "GPL";

/* Read-only topology initialized by userspace loader before attach */
const volatile u32 nr_cpus = 10;
const volatile u32 nr_p_cpus = 4;
const volatile u32 nr_e_cpus = 6;
const volatile u32 nr_p_clusters = 1;
const volatile u32 p_cpus[SCX_APPLE_MAX_P_CPUS] = {0, 7, 8, 9};
const volatile u32 e_cpus[SCX_APPLE_MAX_E_CPUS] = {1, 2, 3, 4, 5, 6};
const volatile u64 p_cpu_mask = (1ULL << 0) | (1ULL << 7) | (1ULL << 8) | (1ULL << 9);
const volatile u64 e_cpu_mask = (1ULL << 1) | (1ULL << 2) | (1ULL << 3) |
				(1ULL << 4) | (1ULL << 5) | (1ULL << 6);
const volatile s32 cpu_to_p_idx[SCX_APPLE_MAX_CPUS] = {
	0, -1, -1, -1, -1, -1, -1, 1, 2, 3
};
const volatile u8 cpu_cluster[SCX_APPLE_MAX_CPUS] = {
	1, 0, 0, 0, 0, 0, 0, 1, 1, 1
};
const volatile u32 e_cap = 488;
const volatile u32 p_cap = 1024;
const volatile u32 e_util_thresh = 380;

/* Runtime board calibration loaded from apple_pmp_thermal policy_cfg into .rodata */
const volatile u32 cfg_rot_engage_mw = ROT_ENGAGE_MW;
const volatile u32 cfg_rot_disengage_mw = ROT_DISENGAGE_MW;
const volatile u32 cfg_rot_min_cores = 2;
const volatile u32 cfg_util_target_mw = UTIL_STAGE1_MW;
const volatile u64 cfg_perf_decay_tc_ns = PERF_DECAY_TC_NS;

/* Live mutable telemetry and stats */
struct scx_apple_telem telem;
struct scx_apple_stats stats;

/* Dynamic online CPU bitmask (64-bit) */
static u64 online_mask = ~0ULL;

/* Virtual time clocks of the E and P queues */
static u64 dsq_vtime[2];

/* When the utility and background queues last got a turn, or were empty */
static u64 last_turn_ns[NR_SHARED_DSQS];

/* Whether a CPU's last turn went to its pinned queue */
static u8 pin_had_turn[SCX_APPLE_MAX_CPUS];

/* Event-driven 10 ms timer for Mode 2 rotation + SFI window */
struct rot_timer_elem {
	struct bpf_timer timer;
};

struct {
	__uint(type, BPF_MAP_TYPE_ARRAY);
	__uint(max_entries, 1);
	__type(key, u32);
	__type(value, struct rot_timer_elem);
} timer_map SEC(".maps");

static u32 timer_armed;

/* Configured utility (value=1) and background (value=2) cgroup IDs */
struct {
	__uint(type, BPF_MAP_TYPE_HASH);
	__uint(max_entries, 64);
	__type(key, u64);
	__type(value, u8);
} util_cgroups SEC(".maps");

/* Per-task scheduler state */
struct task_ctx {
	u64 start_ns;
	u64 wake_ns;
	u64 enq_ns;
	u32 util_ewma;		/* 0..1024 in P-core capacity units */
	u8 task_class;		/* TASK_CLASS_{NORMAL,UTIL,BG} */
	u8 wake_urgent;
	u8 clock;		/* DSQ_E or DSQ_P while dsq_vtime is on its clock */
};

#define NO_CLOCK	0xff

struct {
	__uint(type, BPF_MAP_TYPE_TASK_STORAGE);
	__uint(map_flags, BPF_F_NO_PREALLOC);
	__type(key, int);
	__type(value, struct task_ctx);
} task_ctx_map SEC(".maps");

/* Per-P-core Mode 2 state (up to 32 P-cores) */
static u64 p_running_mask;				/* bit i -> p_cpus[i] active */
static u64 p_run_since_ns[SCX_APPLE_MAX_P_CPUS];	/* last residency account timestamp */
static u64 p_residency_ns[SCX_APPLE_MAX_P_CPUS];	/* cumulative residency since engage */
static volatile u32 rot_engaged;
static volatile u64 pref_p_mask;			/* bit i -> p_cpus[i] preferred */
static volatile u64 migr_p_mask;			/* bit i -> p_cpus[i] migrating */
static u32 rot_p_mw_filt;				/* 50 ms LPF (cpu-rot-cluster-pwr-tc) */
static u64 rot_p_mw_ts;
static u32 rr_p_cursor;
static u32 rr_e_cursor;

/* Per-CPU schedutil perf tracking with downward filter */
static u32 cpu_perf_cur[SCX_APPLE_MAX_CPUS];
static u64 cpu_perf_ts[SCX_APPLE_MAX_CPUS];

/* SFI Stage 2 + CLPC PI utility (0x0c02) & background (0x0c03) & core-mask holdoff */
static volatile u32 sfi_paused;
static volatile u32 bg_sfi_paused;
static volatile u32 active_p_cap = SCX_APPLE_MAX_P_CPUS;
static u64 core_mask_last_change_ns;
static u64 sfi_window_start_ns;
static u64 bg_sfi_window_start_ns;
static s64 util_pi_i = UTIL_EFFORT_ONE;
static u32 util_effort = UTIL_EFFORT_ONE;
static u64 util_pi_last_ns;
static s64 bg_pi_i = UTIL_EFFORT_ONE;
static u32 bg_effort = UTIL_EFFORT_ONE;
static u64 bg_pi_last_ns;

static __always_inline u32 popcount_p_mask(u64 mask)
{
	u32 cnt = 0, i;

	for (i = 0; i < SCX_APPLE_MAX_P_CPUS; i++) {
		if (i >= nr_p_cpus)
			break;
		if (mask & (1ULL << i))
			cnt++;
	}
	return cnt;
}

static __always_inline bool is_p_cpu(s32 cpu)
{
	return cpu >= 0 && cpu < SCX_APPLE_MAX_CPUS &&
	       (p_cpu_mask & (1ULL << (u32)cpu));
}

static __always_inline bool is_e_cpu(s32 cpu)
{
	return cpu >= 0 && cpu < SCX_APPLE_MAX_CPUS &&
	       (e_cpu_mask & (1ULL << (u32)cpu));
}

static __always_inline bool cpu_is_online(u32 cpu)
{
	return cpu < SCX_APPLE_MAX_CPUS && (online_mask & (1ULL << cpu));
}

static __always_inline bool vtime_before(u64 a, u64 b)
{
	return (s64)(a - b) < 0;
}

static __always_inline u32 task_weight(struct task_struct *p)
{
	u32 weight = p->scx.weight ? p->scx.weight : 100;

	return weight < WEIGHT_MAX ? weight : WEIGHT_MAX;
}

/* A task only its current CPU can run, for good or until migrate_enable(). */
static __always_inline bool task_is_pinned(struct task_struct *p)
{
	u32 disabled = p->migration_disabled;

	/* Running this program disables migration of the current task once. */
	if (disabled == 1 && bpf_get_current_task_btf() == p)
		disabled = 0;
	return p->nr_cpus_allowed == 1 || disabled;
}

static __always_inline u32 effective_util_mw(u64 now)
{
	u64 ts = telem.update_ns;

	if (!ts || now - ts > TELEM_STALE_NS)
		return 100000;	/* fail-open on stale telemetry */
	return telem.util_mw ? telem.util_mw : 100000;
}

static __always_inline u32 effective_bg_mw(u64 now)
{
	u64 ts = telem.update_ns;
	u32 u_mw;

	if (!ts || now - ts > TELEM_STALE_NS)
		return 100000;
	u_mw = telem.util_mw ? telem.util_mw : 100000;
	if (telem.bg_mw && telem.bg_mw < u_mw)
		return telem.bg_mw;
	return u_mw;
}

static __always_inline u8 task_class_check(struct task_struct *p,
					   struct cgroup *cgrp)
{
	u8 cls = TASK_CLASS_NORMAL;

	if (p->policy == SCHED_IDLE || p->static_prio >= 135)
		return TASK_CLASS_BG;
	if (p->policy == SCHED_BATCH || p->static_prio >= 125)
		cls = TASK_CLASS_UTIL;
	if (cgrp && cgrp->kn) {
		u64 cgid = cgrp->kn->id;
		u8 *val = bpf_map_lookup_elem(&util_cgroups, &cgid);

		if (val && *val > cls)
			cls = *val;
	}
	return cls;
}

static __always_inline struct task_ctx *get_task_ctx(struct task_struct *p)
{
	struct task_ctx *tctx;

	tctx = bpf_task_storage_get(&task_ctx_map, p, NULL, 0);
	if (tctx)
		return tctx;
	return bpf_task_storage_get(&task_ctx_map, p, NULL,
				    BPF_LOCAL_STORAGE_GET_F_CREATE);
}

static __always_inline void arm_rot_timer(void)
{
	u32 key = 0;
	struct rot_timer_elem *elem;

	if (!__sync_bool_compare_and_swap(&timer_armed, 0, 1))
		return;
	elem = bpf_map_lookup_elem(&timer_map, &key);
	if (elem)
		bpf_timer_start(&elem->timer, ROT_INTERVAL_NS, 0);
	else
		__sync_lock_test_and_set(&timer_armed, 0);
}

/* Estimate P-cluster mW from active P-cores * current OPP power (anchored to telemetry) */
static __always_inline u32 estimate_p_cluster_mw(u64 now)
{
	u32 active_p = popcount_p_mask(p_running_mask);
	u32 opp_mw = 0, est_mw = 0;
	u32 cur_perf = 0;

	if (active_p > 0 && nr_p_cpus > 0) {
		u32 p0 = p_cpus[0];

		if (p0 < SCX_APPLE_MAX_CPUS)
			cur_perf = scx_bpf_cpuperf_cur(p0);
		if (telem.nr_p_opps > 0 && telem.nr_p_opps <= SCX_APPLE_MAX_OPPS) {
			u32 idx = (cur_perf * (telem.nr_p_opps - 1)) / SCX_CPUPERF_ONE;

			if (idx >= telem.nr_p_opps)
				idx = telem.nr_p_opps - 1;
			if (idx < SCX_APPLE_MAX_OPPS)
				opp_mw = telem.p_opp_mw[idx];
		} else {
			opp_mw = 279 + ((cur_perf * cur_perf) >> 8);
		}
		est_mw = active_p * opp_mw;
	}

	if (telem.update_ns && now - telem.update_ns <= TELEM_STALE_NS) {
		if (telem.p_mw > est_mw)
			est_mw = telem.p_mw;
	}
	stats.est_p_mw = est_mw;
	return est_mw;
}

static __always_inline void update_cpuperf(s32 cpu, u32 target_perf, u64 now)
{
	u32 cur, next;
	u64 dt, tc = cfg_perf_decay_tc_ns ? cfg_perf_decay_tc_ns : PERF_DECAY_TC_NS;

	if (cpu < 0 || cpu >= SCX_APPLE_MAX_CPUS)
		return;
	if (target_perf > SCX_CPUPERF_ONE)
		target_perf = SCX_CPUPERF_ONE;

	cur = cpu_perf_cur[cpu];
	if (target_perf >= cur) {
		next = target_perf;
	} else {
		dt = cpu_perf_ts[cpu] ? now - cpu_perf_ts[cpu] : tc;
		if (dt >= tc * 4) {
			next = target_perf;
		} else {
			u64 diff = cur - target_perf;
			u64 step = (diff * dt) / (tc + dt);

			if (!step && cur > target_perf)
				step = 1;
			next = cur > step ? cur - (u32)step : target_perf;
		}
	}
	cpu_perf_cur[cpu] = next;
	cpu_perf_ts[cpu] = now;
	scx_bpf_cpuperf_set(cpu, next);
}

/*
 * Event-driven 10 ms callback:
 * 1. Accrues energy-weighted active P-core runtime residency across 2..32 P-cores.
 * 2. Runs general O(N) AppleCLPC Mode 2 engage/disengage + preferred/migration bitmasks.
 * 3. Enforces CLPC recommended P-core count with 10 ms raise holdoff.
 * 4. Runs SMC 0x0c02 (utility_) & 0x0c03 (background_) PI + SFI window gating.
 * 5. Self-disarms at 0 Hz when P-cluster is idle and SFI is inactive.
 */
static int rot_timer_cb(void *map, int *key, struct rot_timer_elem *elem)
{
	u64 now = bpf_ktime_get_ns();
	u32 p_mw, u_mw, i;
	u32 util_tgt_cfg = cfg_util_target_mw ? cfg_util_target_mw : UTIL_STAGE1_MW;
	bool need_rearm = false;

	__sync_fetch_and_add(&stats.nr_timer_ticks, 1);

	/* 1. Accrue energy-weighted residency for currently running P-cores */
	{
		u32 pcore_sum = 0, pcore_cnt = 0, pcore_avg = 0;
		bool hw_pcore = telem.update_ns && now - telem.update_ns <= TELEM_STALE_NS;

		if (hw_pcore) {
			for (i = 0; i < SCX_APPLE_MAX_P_CPUS; i++) {
				if (i >= nr_p_cpus)
					break;
				if ((p_running_mask & (1ULL << i)) && telem.pcore_mw[i] > 0) {
					pcore_sum += telem.pcore_mw[i];
					pcore_cnt++;
				}
			}
			if (pcore_cnt > 0)
				pcore_avg = pcore_sum / pcore_cnt;
		}
		for (i = 0; i < SCX_APPLE_MAX_P_CPUS; i++) {
			if (i >= nr_p_cpus)
				break;
			if (p_running_mask & (1ULL << i)) {
				u64 prev = p_run_since_ns[i];

				if (rot_engaged && prev && now > prev) {
					u64 delta = now - prev;

					if (delta < 100000000ULL) {
						if (pcore_avg >= 250 && telem.pcore_mw[i] > 0) {
							u64 w = ((u64)telem.pcore_mw[i] * 1024ULL) /
								pcore_avg;

							if (w < 512ULL)
								w = 512ULL;
							else if (w > 2048ULL)
								w = 2048ULL;
							delta = (delta * w) >> 10;
						}
						__sync_fetch_and_add(&p_residency_ns[i], delta);
					}
				}
				p_run_since_ns[i] = now;
			}
		}
	}

	/* 2. Mode 2 engage / disengage using runtime-calibrated thresholds */
	p_mw = estimate_p_cluster_mw(now);
	{
		u64 dt = rot_p_mw_ts && now > rot_p_mw_ts ?
			 now - rot_p_mw_ts : ROT_INTERVAL_NS;

		if (dt > 500000000ULL)
			dt = 500000000ULL;
		if (p_mw >= rot_p_mw_filt) {
			u64 diff = p_mw - rot_p_mw_filt;

			rot_p_mw_filt += (u32)((diff * dt) / (ROT_PWR_TC_NS + dt));
		} else {
			u64 diff = rot_p_mw_filt - p_mw;

			rot_p_mw_filt -= (u32)((diff * dt) / (ROT_PWR_TC_NS + dt));
		}
		rot_p_mw_ts = now;
	}
	stats.est_p_mw = rot_p_mw_filt;

	if (!rot_engaged && nr_p_cpus >= cfg_rot_min_cores &&
	    (rot_p_mw_filt > cfg_rot_engage_mw ||
	     (telem.update_ns && now - telem.update_ns <= TELEM_STALE_NS && telem.high_e))) {
		for (i = 0; i < SCX_APPLE_MAX_P_CPUS; i++) {
			if (i >= nr_p_cpus)
				break;
			p_residency_ns[i] = 0;
		}
		pref_p_mask = 0;
		migr_p_mask = 0;
		rot_engaged = 1;
		__sync_fetch_and_add(&stats.nr_rot_engages, 1);
	} else if (rot_engaged && rot_p_mw_filt < cfg_rot_disengage_mw) {
		rot_engaged = 0;
		pref_p_mask = 0;
		migr_p_mask = 0;
		__sync_fetch_and_add(&stats.nr_rot_disengages, 1);
	}

	/* 3. General O(N) preferred_bitmask and migration_bitmask (2..32 P-cores) */
	if (rot_engaged && nr_p_cpus >= 2) {
		u64 r_min = ~0ULL;
		u64 r_sum = 0;
		u32 r_cnt = 0;
		u64 r_avg;
		u64 new_migr = 0, new_pref = 0;

		for (i = 0; i < SCX_APPLE_MAX_P_CPUS; i++) {
			u64 rv;
			u32 c;

			if (i >= nr_p_cpus)
				break;
			rv = p_residency_ns[i];
			stats.p_residency_ns[i] = rv;
			c = p_cpus[i];
			if (!cpu_is_online(c))
				continue;
			if (rv < r_min)
				r_min = rv;
			r_sum += rv;
			r_cnt++;
		}

		if (r_cnt > 0 && r_min != ~0ULL) {
			r_avg = r_sum / r_cnt;
			for (i = 0; i < SCX_APPLE_MAX_P_CPUS; i++) {
				u64 rv, delta;
				u32 c;

				if (i >= nr_p_cpus)
					break;
				c = p_cpus[i];
				if (!cpu_is_online(c))
					continue;
				rv = p_residency_ns[i];
				delta = rv > r_min ? rv - r_min : 0;
				if (!(migr_p_mask & (1ULL << i))) {
					if (delta >= ROT_DELTA_SET_NS)
						new_migr |= (1ULL << i);
				} else {
					if (delta > ROT_DELTA_CLEAR_NS)
						new_migr |= (1ULL << i);
				}
				if (rv <= r_avg)
					new_pref |= (1ULL << i);
			}
		}
		new_pref &= ~new_migr;
		migr_p_mask = new_migr;
		pref_p_mask = new_pref;
	}

	stats.rot_engaged = rot_engaged;
	stats.pref_mask = pref_p_mask;
	stats.migr_mask = migr_p_mask;

	/* 3b. Enforce CLPC recommended P-core count with 10 ms raise holdoff */
	{
		u32 target_p = nr_p_cpus;

		if (active_p_cap > nr_p_cpus)
			active_p_cap = nr_p_cpus;
		if (telem.update_ns && now - telem.update_ns <= TELEM_STALE_NS &&
		    telem.rec_p_cores > 0 && telem.rec_p_cores < nr_p_cpus)
			target_p = telem.rec_p_cores;
		if (target_p < active_p_cap) {
			active_p_cap = target_p;
			core_mask_last_change_ns = now;
		} else if (target_p > active_p_cap &&
			   (!core_mask_last_change_ns ||
			    now - core_mask_last_change_ns >= CORE_MASK_HOLDOFF_NS)) {
			active_p_cap = target_p;
			core_mask_last_change_ns = now;
		}
		stats.active_p_cap = active_p_cap;
	}

	/* 4. AppleCLPC PI utility limiter (0x0c02) */
	u_mw = effective_util_mw(now);
	if (u_mw >= util_tgt_cfg && util_effort >= UTIL_EFFORT_ONE) {
		util_pi_i = UTIL_EFFORT_ONE;
		util_effort = UTIL_EFFORT_ONE;
		util_pi_last_ns = now;
		stats.util_stage = 0;
		stats.util_effort = util_effort;
		sfi_paused = 0;
	} else {
		u32 target_u = u_mw < util_tgt_cfg ? u_mw : util_tgt_cfg;
		u32 meas_u = telem.e_mw + (stats.util_stage == 0 ? telem.p_mw : 0);
		s64 err_mw = (s64)target_u - (s64)meas_u;
		u64 dt_ms = util_pi_last_ns && now > util_pi_last_ns ?
			    (now - util_pi_last_ns) / 1000000ULL : 10ULL;
		s64 p_term, di, eff;

		if (dt_ms > 500)
			dt_ms = 500;
		util_pi_last_ns = now;

		if (err_mw >= 0) {
			u64 ae = (u64)err_mw;

			p_term = (s64)((ae * 50000ULL) / 1000ULL);
			di = (s64)((ae * 36300ULL * dt_ms) / 1000000ULL);
		} else {
			u64 ae = (u64)(-err_mw);

			p_term = -(s64)((ae * 50000ULL) / 1000ULL);
			di = -(s64)((ae * 36300ULL * dt_ms) / 1000000ULL);
		}
		util_pi_i += di;
		if (util_pi_i < 0)
			util_pi_i = 0;
		if (util_pi_i > UTIL_EFFORT_ONE)
			util_pi_i = UTIL_EFFORT_ONE;
		eff = util_pi_i + p_term;
		if (eff < 0)
			eff = 0;
		if (eff > UTIL_EFFORT_ONE)
			eff = UTIL_EFFORT_ONE;
		util_effort = (u32)eff;
		stats.util_effort = util_effort;

		if (u_mw >= util_tgt_cfg && util_effort >= 900000) {
			stats.util_stage = 0;
			sfi_paused = 0;
		} else if (util_effort >= 500000 &&
			   !(u_mw <= UTIL_STAGE2_MW && telem.e_mw > u_mw)) {
			stats.util_stage = 1;
			sfi_paused = 0;
			if (util_effort < UTIL_EFFORT_ONE)
				need_rearm = true;
		} else {
			u64 elapsed, on_ns;
			u32 was_paused = sfi_paused;

			stats.util_stage = 2;
			if (!sfi_window_start_ns || now - sfi_window_start_ns >= SFI_WINDOW_NS)
				sfi_window_start_ns = now;
			elapsed = now - sfi_window_start_ns;
			on_ns = (SFI_WINDOW_NS * util_effort) / 500000ULL;
			if (on_ns < SFI_MIN_ON_NS)
				on_ns = SFI_MIN_ON_NS;
			if (on_ns > SFI_WINDOW_NS)
				on_ns = SFI_WINDOW_NS;

			if (elapsed < on_ns) {
				sfi_paused = 0;
				if (was_paused && scx_bpf_dsq_nr_queued(DSQ_UTIL) > 0) {
					for (i = 0; i < SCX_APPLE_MAX_E_CPUS; i++) {
						if (i >= nr_e_cpus)
							break;
						scx_bpf_kick_cpu(e_cpus[i], SCX_KICK_IDLE);
					}
				}
			} else {
				sfi_paused = 1;
				__sync_fetch_and_add(&stats.nr_sfi_pauses, 1);
			}
			if (scx_bpf_dsq_nr_queued(DSQ_UTIL) > 0 || util_effort < UTIL_EFFORT_ONE)
				need_rearm = true;
		}
	}

	/* 5. AppleCLPC separate 0x0c03 (background_) PI + SFI lane */
	{
		u32 b_mw = effective_bg_mw(now);

		if (b_mw >= util_tgt_cfg && bg_effort >= UTIL_EFFORT_ONE) {
			bg_pi_i = UTIL_EFFORT_ONE;
			bg_effort = UTIL_EFFORT_ONE;
			bg_pi_last_ns = now;
			stats.bg_stage = 0;
			stats.bg_effort = bg_effort;
			bg_sfi_paused = 0;
		} else {
			u32 target_b = b_mw < util_tgt_cfg ? b_mw : util_tgt_cfg;
			u32 meas_b = telem.e_mw + (stats.bg_stage == 0 ? telem.p_mw : 0);
			s64 err_mw = (s64)target_b - (s64)meas_b;
			u64 dt_ms = bg_pi_last_ns && now > bg_pi_last_ns ?
				    (now - bg_pi_last_ns) / 1000000ULL : 10ULL;
			s64 p_term, di, eff;

			if (dt_ms > 500)
				dt_ms = 500;
			bg_pi_last_ns = now;
			if (err_mw >= 0) {
				u64 ae = (u64)err_mw;

				p_term = (s64)((ae * 50000ULL) / 1000ULL);
				di = (s64)((ae * 36300ULL * dt_ms) / 1000000ULL);
			} else {
				u64 ae = (u64)(-err_mw);

				p_term = -(s64)((ae * 50000ULL) / 1000ULL);
				di = -(s64)((ae * 36300ULL * dt_ms) / 1000000ULL);
			}
			bg_pi_i += di;
			if (bg_pi_i < 0)
				bg_pi_i = 0;
			if (bg_pi_i > UTIL_EFFORT_ONE)
				bg_pi_i = UTIL_EFFORT_ONE;
			eff = bg_pi_i + p_term;
			if (eff < 0)
				eff = 0;
			if (eff > UTIL_EFFORT_ONE)
				eff = UTIL_EFFORT_ONE;
			bg_effort = (u32)eff;
			stats.bg_effort = bg_effort;

			if (b_mw >= util_tgt_cfg && bg_effort >= 900000) {
				stats.bg_stage = 0;
				bg_sfi_paused = 0;
			} else if (bg_effort >= 500000 &&
				   !(b_mw <= UTIL_STAGE2_MW && telem.e_mw > b_mw)) {
				stats.bg_stage = 1;
				bg_sfi_paused = 0;
				if (bg_effort < UTIL_EFFORT_ONE)
					need_rearm = true;
			} else {
				u64 elapsed, on_ns;
				u32 was_paused = bg_sfi_paused;

				stats.bg_stage = 2;
				if (!bg_sfi_window_start_ns ||
				    now - bg_sfi_window_start_ns >= SFI_WINDOW_NS)
					bg_sfi_window_start_ns = now;
				elapsed = now - bg_sfi_window_start_ns;
				on_ns = (SFI_WINDOW_NS * bg_effort) / 500000ULL;
				if (on_ns < SFI_BG_MIN_ON_NS)
					on_ns = SFI_BG_MIN_ON_NS;
				if (on_ns > SFI_WINDOW_NS)
					on_ns = SFI_WINDOW_NS;

				if (elapsed < on_ns) {
					bg_sfi_paused = 0;
					if (was_paused && scx_bpf_dsq_nr_queued(DSQ_BG) > 0) {
						for (i = 0; i < SCX_APPLE_MAX_E_CPUS; i++) {
							if (i >= nr_e_cpus)
								break;
							scx_bpf_kick_cpu(e_cpus[i], SCX_KICK_IDLE);
						}
					}
				} else {
					bg_sfi_paused = 1;
					__sync_fetch_and_add(&stats.nr_bg_sfi_pauses, 1);
				}
				if (scx_bpf_dsq_nr_queued(DSQ_BG) > 0 || bg_effort < UTIL_EFFORT_ONE)
					need_rearm = true;
			}
		}
	}

	if (p_running_mask || rot_engaged || need_rearm) {
		bpf_timer_start(&elem->timer, ROT_INTERVAL_NS, 0);
		return 0;
	}

	__sync_lock_test_and_set(&timer_armed, 0);
	if (p_running_mask || rot_engaged)
		arm_rot_timer();
	return 0;
}

static __always_inline bool has_allowed_e(struct task_struct *p);

/*
 * Pick an idle P-core honoring AppleCLPC Mode 2, multi-cluster thermal
 * spreading on Pro/Max/Ultra, and recommended P-core consolidation cap.
 */
static __always_inline s32 pick_idle_p_cpu(struct task_struct *p, s32 prev_cpu)
{
	u32 start = __sync_fetch_and_add(&rr_p_cursor, 1);
	u32 pass, i;
	bool prev_hot = false;
	u8 prev_cl = 0xff;

	if (active_p_cap < nr_p_cpus && popcount_p_mask(p_running_mask) >= active_p_cap &&
	    has_allowed_e(p))
		return -1;

	if (is_p_cpu(prev_cpu) && cpu_is_online((u32)prev_cpu)) {
		s32 idx = cpu_to_p_idx[(u32)prev_cpu];

		prev_cl = cpu_cluster[(u32)prev_cpu];
		if (idx >= 0 && idx < SCX_APPLE_MAX_P_CPUS) {
			bool ok = !rot_engaged || (pref_p_mask & (1ULL << idx));

			prev_hot = rot_engaged && (migr_p_mask & (1ULL << idx));
			if (ok && bpf_cpumask_test_cpu(prev_cpu, p->cpus_ptr) &&
			    scx_bpf_test_and_clear_cpu_idle(prev_cpu))
				return prev_cpu;
		}
	}

	/*
	 * 4-pass multi-cluster XNU Edge priority:
	 * pass 0: preferred_bitmask in a DIFFERENT P-cluster when evicting hot P-core (Pro/Max/Ultra)
	 * pass 1: preferred_bitmask (any P-cluster)
	 * pass 2: ~migration_bitmask
	 * pass 3: any idle P-core (non-destructive fallback)
	 */
	for (pass = 0; pass < 4; pass++) {
		if (pass == 0 && (!prev_hot || nr_p_clusters <= 1 || !pref_p_mask))
			continue;
		if (pass == 1 && (!rot_engaged || !pref_p_mask))
			continue;
		if (pass == 2 && !rot_engaged)
			continue;
		for (i = 0; i < SCX_APPLE_MAX_P_CPUS; i++) {
			u32 idx, c;

			if (i >= nr_p_cpus)
				break;
			idx = (start + i) % nr_p_cpus;
			if (idx >= SCX_APPLE_MAX_P_CPUS)
				continue;
			if ((pass == 0 || pass == 1) && !(pref_p_mask & (1ULL << idx)))
				continue;
			if (pass == 2 && (migr_p_mask & (1ULL << idx)))
				continue;
			c = p_cpus[idx];
			if (!cpu_is_online(c))
				continue;
			if (pass == 0 && cpu_cluster[c] == prev_cl)
				continue;
			if (!bpf_cpumask_test_cpu(c, p->cpus_ptr))
				continue;
			if (scx_bpf_test_and_clear_cpu_idle(c)) {
				if (pass == 0)
					__sync_fetch_and_add(&stats.nr_rot_xcluster_picks, 1);
				else if (pass == 1)
					__sync_fetch_and_add(&stats.nr_rot_pref_picks, 1);
				return c;
			}
		}
	}
	return -1;
}

static __always_inline s32 pick_idle_e_cpu(struct task_struct *p, s32 prev_cpu)
{
	u32 start = __sync_fetch_and_add(&rr_e_cursor, 1);
	u32 i;

	if (is_e_cpu(prev_cpu) && cpu_is_online((u32)prev_cpu) &&
	    bpf_cpumask_test_cpu(prev_cpu, p->cpus_ptr) &&
	    scx_bpf_test_and_clear_cpu_idle(prev_cpu))
		return prev_cpu;

	for (i = 0; i < SCX_APPLE_MAX_E_CPUS; i++) {
		u32 idx, c;

		if (i >= nr_e_cpus)
			break;
		idx = (start + i) % nr_e_cpus;
		if (idx >= SCX_APPLE_MAX_E_CPUS)
			continue;
		c = e_cpus[idx];
		if (!cpu_is_online(c))
			continue;
		if (!bpf_cpumask_test_cpu(c, p->cpus_ptr))
			continue;
		if (scx_bpf_test_and_clear_cpu_idle(c))
			return c;
	}
	return -1;
}

static __always_inline bool has_allowed_p(struct task_struct *p)
{
	u32 i;

	for (i = 0; i < SCX_APPLE_MAX_P_CPUS; i++) {
		u32 c;

		if (i >= nr_p_cpus)
			break;
		c = p_cpus[i];
		if (cpu_is_online(c) && bpf_cpumask_test_cpu(c, p->cpus_ptr))
			return true;
	}
	return false;
}

static __always_inline bool has_allowed_e(struct task_struct *p)
{
	u32 i;

	for (i = 0; i < SCX_APPLE_MAX_E_CPUS; i++) {
		u32 c;

		if (i >= nr_e_cpus)
			break;
		c = e_cpus[i];
		if (cpu_is_online(c) && bpf_cpumask_test_cpu(c, p->cpus_ptr))
			return true;
	}
	return false;
}

static __always_inline bool has_idle_non_migr_p(struct task_struct *p)
{
	const struct cpumask *idle_mask = scx_bpf_get_idle_cpumask();
	bool found = false;
	u32 i;

	if (!idle_mask)
		return false;

	for (i = 0; i < SCX_APPLE_MAX_P_CPUS; i++) {
		u32 c;

		if (i >= nr_p_cpus)
			break;
		if (migr_p_mask & (1ULL << i))
			continue;
		c = p_cpus[i];
		if (!cpu_is_online(c))
			continue;
		if (bpf_cpumask_test_cpu(c, idle_mask) &&
		    bpf_cpumask_test_cpu(c, p->cpus_ptr)) {
			found = true;
			break;
		}
	}
	scx_bpf_put_idle_cpumask(idle_mask);
	return found;
}

static __always_inline bool task_wants_p_core(struct task_struct *p,
					      struct task_ctx *tctx,
					      u64 wake_flags)
{
	if (!has_allowed_p(p))
		return false;
	if (!has_allowed_e(p))
		return true;

	if (tctx && tctx->task_class != TASK_CLASS_NORMAL)
		return false;

	if (telem.low_power && tctx && tctx->util_ewma < 768)
		return false;

	if (tctx && tctx->util_ewma >= e_util_thresh)
		return true;

	if ((wake_flags & SCX_WAKE_SYNC) && tctx && tctx->util_ewma >= 256 &&
	    is_p_cpu(bpf_get_smp_processor_id()))
		return true;

	return false;
}

s32 BPF_STRUCT_OPS(apple_clpc_select_cpu, struct task_struct *p, s32 prev_cpu,
		   u64 wake_flags)
{
	struct task_ctx *tctx = get_task_ctx(p);
	u64 now = bpf_ktime_get_ns();
	u32 util_tgt_cfg = cfg_util_target_mw ? cfg_util_target_mw : UTIL_STAGE1_MW;
	s32 cpu = -1;
	bool wants_p;

	if (tctx) {
		tctx->wake_ns = now;
		tctx->wake_urgent = (wake_flags & SCX_WAKE_SYNC) ? 1 : 0;
		tctx->clock = NO_CLOCK;
	}

	if (p->nr_cpus_allowed == 1) {
		if (scx_bpf_test_and_clear_cpu_idle(prev_cpu)) {
			scx_bpf_dsq_insert(p, SCX_DSQ_LOCAL, SLICE_E_NS, 0);
			__sync_fetch_and_add(&stats.nr_enq_local, 1);
		}
		return prev_cpu;
	}

	if (tctx) {
		if (tctx->task_class == TASK_CLASS_UTIL && sfi_paused)
			return prev_cpu;
		if (tctx->task_class == TASK_CLASS_BG && bg_sfi_paused)
			return prev_cpu;
	}

	wants_p = task_wants_p_core(p, tctx, wake_flags);
	if (wants_p) {
		cpu = pick_idle_p_cpu(p, prev_cpu);
		if (cpu < 0)
			cpu = pick_idle_e_cpu(p, prev_cpu);
	} else {
		cpu = pick_idle_e_cpu(p, prev_cpu);
		if (cpu < 0) {
			bool p_blocked = tctx &&
				((tctx->task_class == TASK_CLASS_UTIL &&
				  effective_util_mw(now) < util_tgt_cfg) ||
				 (tctx->task_class == TASK_CLASS_BG &&
				  effective_bg_mw(now) < util_tgt_cfg));
			if (!p_blocked)
				cpu = pick_idle_p_cpu(p, prev_cpu);
		}
	}

	if (cpu >= 0) {
		u64 slice = is_p_cpu(cpu) ? SLICE_P_NS :
			    ((tctx && tctx->task_class == TASK_CLASS_BG) ? SLICE_BG_NS :
			     ((tctx && tctx->task_class == TASK_CLASS_UTIL) ? SLICE_UTIL_NS : SLICE_E_NS));
		scx_bpf_dsq_insert(p, SCX_DSQ_LOCAL, slice, 0);
		__sync_fetch_and_add(&stats.nr_enq_local, 1);
		return cpu;
	}

	return prev_cpu;
}

/* Real-time order for queues that may wait long: lower weights yield, a little. */
static __always_inline u64 task_deadline(struct task_struct *p, u64 now, u64 slice)
{
	u64 defer = slice * 100ULL / task_weight(p);

	return now + (defer < DEADLINE_MAX_NS ? defer : DEADLINE_MAX_NS);
}

void BPF_STRUCT_OPS(apple_clpc_enqueue, struct task_struct *p, u64 enq_flags)
{
	struct task_ctx *tctx = get_task_ctx(p);
	u64 now = bpf_ktime_get_ns();
	u32 util_tgt_cfg = cfg_util_target_mw ? cfg_util_target_mw : UTIL_STAGE1_MW;
	u64 dsq_id, slice, vtime;
	bool wants_p;

	if (tctx)
		tctx->enq_ns = now;

	if (task_is_pinned(p)) {
		s32 cpu = scx_bpf_task_cpu(p);

		/*
		 * Kernel threads keep the CPU's own queue. User tasks there
		 * would keep it from ever looking at the shared ones.
		 */
		if ((p->flags & PF_KTHREAD) || (enq_flags & SCX_ENQ_LAST) ||
		    cpu < 0 || cpu >= SCX_APPLE_MAX_CPUS) {
			scx_bpf_dsq_insert(p, SCX_DSQ_LOCAL, SLICE_E_NS, enq_flags);
			__sync_fetch_and_add(&stats.nr_enq_local, 1);
			return;
		}
		scx_bpf_dsq_insert_vtime(p, DSQ_PIN_BASE + cpu, SLICE_E_NS,
					 task_deadline(p, now, SLICE_E_NS), enq_flags);
		__sync_fetch_and_add(&stats.nr_enq_pin, 1);
		scx_bpf_kick_cpu(cpu, SCX_KICK_IDLE);
		return;
	}

	/* Off the E cores a utility or background task is only a P task. */
	if (tctx && tctx->task_class == TASK_CLASS_BG && has_allowed_e(p)) {
		dsq_id = DSQ_BG;
		slice = SLICE_BG_NS;
		__sync_fetch_and_add(&stats.nr_enq_bg, 1);
	} else if (tctx && tctx->task_class == TASK_CLASS_UTIL && has_allowed_e(p)) {
		dsq_id = DSQ_UTIL;
		slice = SLICE_UTIL_NS;
		__sync_fetch_and_add(&stats.nr_enq_util, 1);
	} else {
		wants_p = task_wants_p_core(p, tctx,
					    (tctx && tctx->wake_urgent) ? SCX_WAKE_SYNC : 0);
		if (wants_p) {
			dsq_id = DSQ_P;
			slice = SLICE_P_NS;
			__sync_fetch_and_add(&stats.nr_enq_p, 1);
		} else {
			dsq_id = DSQ_E;
			slice = SLICE_E_NS;
			__sync_fetch_and_add(&stats.nr_enq_e, 1);
		}
	}

	if (dsq_id == DSQ_E || dsq_id == DSQ_P) {
		/*
		 * The two clocks run at different rates, so a task's virtual
		 * time means nothing on the other one. Keep it within a slice
		 * of this queue's clock either way: no hoarded credit, and no
		 * wait for the clock to reach a time from the other queue.
		 */
		u64 clock = dsq_vtime[dsq_id];
		u64 min_vtime = clock > slice ? clock - slice : 0;
		u64 max_vtime = clock + slice * 100ULL / task_weight(p);

		vtime = p->scx.dsq_vtime;
		if (vtime_before(vtime, min_vtime) || (tctx && tctx->wake_urgent))
			vtime = min_vtime;
		else if (vtime_before(max_vtime, vtime))
			vtime = max_vtime;
		p->scx.dsq_vtime = vtime;
		if (tctx)
			tctx->clock = dsq_id;
	} else {
		/* Real time, so a waiting task only ever moves forward. */
		vtime = task_deadline(p, now, slice);
		if (tctx)
			tctx->clock = NO_CLOCK;
		if (!scx_bpf_dsq_nr_queued(dsq_id))
			last_turn_ns[dsq_id & 3] = now;
	}
	if (tctx)
		tctx->wake_urgent = 0;

	if (enq_flags & SCX_ENQ_LAST) {
		s32 cur = scx_bpf_task_cpu(p);

		if (dsq_id == DSQ_P && is_p_cpu(cur) && cur >= 0 &&
		    cur < SCX_APPLE_MAX_CPUS) {
			s32 idx = cpu_to_p_idx[(u32)cur];
			bool must_evict = rot_engaged && idx >= 0 &&
					  idx < SCX_APPLE_MAX_P_CPUS &&
					  (migr_p_mask & (1ULL << idx)) &&
					  has_idle_non_migr_p(p);

			if (!must_evict) {
				scx_bpf_dsq_insert(p, SCX_DSQ_LOCAL, slice, enq_flags);
				__sync_fetch_and_add(&stats.nr_enq_local, 1);
				return;
			}
		} else if (dsq_id == DSQ_E && is_e_cpu(cur)) {
			scx_bpf_dsq_insert(p, SCX_DSQ_LOCAL, slice, enq_flags);
			__sync_fetch_and_add(&stats.nr_enq_local, 1);
			return;
		}
	}

	scx_bpf_dsq_insert_vtime(p, dsq_id, slice, vtime, enq_flags);

	if (dsq_id == DSQ_P) {
		s32 c = pick_idle_p_cpu(p, scx_bpf_task_cpu(p));

		if (c >= 0) {
			scx_bpf_kick_cpu(c, SCX_KICK_IDLE);
		} else if (popcount_p_mask(p_running_mask) >= active_p_cap) {
			c = pick_idle_e_cpu(p, -1);
			if (c >= 0)
				scx_bpf_kick_cpu(c, SCX_KICK_IDLE);
		}
	} else if (dsq_id == DSQ_E) {
		s32 c = pick_idle_e_cpu(p, -1);

		if (c >= 0)
			scx_bpf_kick_cpu(c, SCX_KICK_IDLE);
	} else if (dsq_id == DSQ_UTIL && !sfi_paused) {
		s32 c = pick_idle_e_cpu(p, -1);

		if (c >= 0) {
			scx_bpf_kick_cpu(c, SCX_KICK_IDLE);
		} else if (effective_util_mw(now) >= util_tgt_cfg) {
			c = pick_idle_p_cpu(p, -1);
			if (c >= 0)
				scx_bpf_kick_cpu(c, SCX_KICK_IDLE);
		}
	} else if (dsq_id == DSQ_BG && !bg_sfi_paused) {
		s32 c = pick_idle_e_cpu(p, -1);

		if (c >= 0) {
			scx_bpf_kick_cpu(c, SCX_KICK_IDLE);
		} else if (effective_bg_mw(now) >= util_tgt_cfg) {
			c = pick_idle_p_cpu(p, -1);
			if (c >= 0)
				scx_bpf_kick_cpu(c, SCX_KICK_IDLE);
		}
	}
}

/* Whether a queue that is waiting behind foreground work should go first now. */
static __always_inline bool take_due_turn(u64 dsq_id, u64 turn_ns, u64 now)
{
	s32 nr = scx_bpf_dsq_nr_queued(dsq_id);
	u64 last = last_turn_ns[dsq_id & 3];

	if (nr <= 0)
		return false;
	if (QUEUE_ROUND_NS / nr < turn_ns)
		turn_ns = QUEUE_ROUND_NS / nr;
	if (turn_ns < TURN_MIN_NS)
		turn_ns = TURN_MIN_NS;
	if (now < last + turn_ns)
		return false;
	/* One CPU takes it; the claim is given back if none of it can run here. */
	if (!__sync_bool_compare_and_swap(&last_turn_ns[dsq_id & 3], last, now))
		return false;
	if (scx_bpf_dsq_move_to_local(dsq_id)) {
		__sync_fetch_and_add(&stats.nr_turns, 1);
		return true;
	}
	__sync_bool_compare_and_swap(&last_turn_ns[dsq_id & 3], now, last);
	return false;
}

static __always_inline bool take_turn(u64 dsq_id, u64 now)
{
	if (!scx_bpf_dsq_move_to_local(dsq_id))
		return false;
	last_turn_ns[dsq_id & 3] = now;
	return true;
}

/* Foreground queues first, then utility, then background. */
static __always_inline bool dispatch_shared(s32 cpu, u64 now, bool util_ok, bool bg_ok)
{
	if (is_p_cpu(cpu)) {
		if (rot_engaged && cpu >= 0 && cpu < SCX_APPLE_MAX_CPUS) {
			s32 idx = cpu_to_p_idx[(u32)cpu];

			if (idx >= 0 && idx < SCX_APPLE_MAX_P_CPUS &&
			    (migr_p_mask & (1ULL << idx))) {
				struct task_struct *head = scx_bpf_dsq_peek(DSQ_P);

				if (head && has_idle_non_migr_p(head)) {
					s32 c = pick_idle_p_cpu(head, cpu);

					if (c >= 0 && c != cpu) {
						scx_bpf_kick_cpu(c, SCX_KICK_IDLE);
						return true;
					}
				}
			}
		}

		if (scx_bpf_dsq_move_to_local(DSQ_P) || scx_bpf_dsq_move_to_local(DSQ_E))
			return true;
		return (util_ok && take_turn(DSQ_UTIL, now)) || (bg_ok && take_turn(DSQ_BG, now));
	}

	if (scx_bpf_dsq_move_to_local(DSQ_E))
		return true;
	if ((util_ok && take_turn(DSQ_UTIL, now)) || (bg_ok && take_turn(DSQ_BG, now)))
		return true;
	return popcount_p_mask(p_running_mask) >= active_p_cap &&
	       scx_bpf_dsq_move_to_local(DSQ_P);
}

void BPF_STRUCT_OPS(apple_clpc_dispatch, s32 cpu, struct task_struct *prev)
{
	u64 now = bpf_ktime_get_ns();
	u32 util_tgt_cfg = cfg_util_target_mw ? cfg_util_target_mw : UTIL_STAGE1_MW;
	bool util_ok, bg_ok, pin_first = false;

	/* Where the power limiters let utility and background work run now. */
	if (is_p_cpu(cpu)) {
		util_ok = effective_util_mw(now) >= util_tgt_cfg && stats.util_stage == 0;
		bg_ok = effective_bg_mw(now) >= util_tgt_cfg && stats.bg_stage == 0;
	} else {
		util_ok = !sfi_paused;
		bg_ok = !bg_sfi_paused;
	}

	if (bg_ok && take_due_turn(DSQ_BG, BG_TURN_NS, now))
		return;
	if (util_ok && take_due_turn(DSQ_UTIL, UTIL_TURN_NS, now))
		return;

	/* Pinned tasks and the shared queues take turns. */
	if (cpu >= 0 && cpu < SCX_APPLE_MAX_CPUS) {
		pin_first = !pin_had_turn[cpu];
		if (pin_first && scx_bpf_dsq_move_to_local(DSQ_PIN_BASE + cpu)) {
			pin_had_turn[cpu] = 1;
			return;
		}
		pin_had_turn[cpu] = 0;
	}

	if (dispatch_shared(cpu, now, util_ok, bg_ok))
		return;
	if (!pin_first && cpu >= 0 && cpu < SCX_APPLE_MAX_CPUS)
		scx_bpf_dsq_move_to_local(DSQ_PIN_BASE + cpu);
}

void BPF_STRUCT_OPS(apple_clpc_running, struct task_struct *p)
{
	struct task_ctx *tctx = get_task_ctx(p);
	s32 cpu = scx_bpf_task_cpu(p);
	u64 now = bpf_ktime_get_ns();
	u32 util_tgt_cfg = cfg_util_target_mw ? cfg_util_target_mw : UTIL_STAGE1_MW;
	u32 util, target_perf;

	if (tctx)
		tctx->start_ns = now;

	if (is_p_cpu(cpu)) {
		s32 idx = cpu_to_p_idx[(u32)cpu];
		u64 mask;

		if (idx >= 0 && idx < SCX_APPLE_MAX_P_CPUS) {
			p_run_since_ns[idx] = now;
			mask = __sync_or_and_fetch(&p_running_mask, 1ULL << idx);
		} else {
			mask = p_running_mask;
		}
		if (rot_engaged ||
		    (tctx && tctx->util_ewma >= 512) ||
		    (mask & (mask - 1)) != 0 ||
		    (cfg_rot_engage_mw > 500 && telem.p_mw >= cfg_rot_engage_mw - 500))
			arm_rot_timer();
	} else if (tctx && tctx->task_class == TASK_CLASS_UTIL &&
		   effective_util_mw(now) < util_tgt_cfg) {
		arm_rot_timer();
	} else if (tctx && tctx->task_class == TASK_CLASS_BG &&
		   effective_bg_mw(now) < util_tgt_cfg) {
		arm_rot_timer();
	}

	if (tctx && tctx->clock <= DSQ_P &&
	    vtime_before(dsq_vtime[tctx->clock & 1], p->scx.dsq_vtime))
		dsq_vtime[tctx->clock & 1] = p->scx.dsq_vtime;

	util = tctx ? tctx->util_ewma : 256;
	if (is_e_cpu(cpu) && e_cap > 0)
		target_perf = (util * SCX_CPUPERF_ONE) / e_cap;
	else
		target_perf = util;
	target_perf += target_perf >> 2;
	if (tctx && tctx->enq_ns && now > tctx->enq_ns) {
		u64 wait_ns = now - tctx->enq_ns;

		tctx->enq_ns = 0;
		if (tctx->task_class == TASK_CLASS_NORMAL &&
		    wait_ns > LAT_UI_TARGET_NS && wait_ns < 200000000ULL) {
			u64 boost = (wait_ns - LAT_UI_TARGET_NS) / 4000ULL;

			if (boost > SCX_CPUPERF_ONE)
				boost = SCX_CPUPERF_ONE;
			target_perf += (u32)boost;
			__sync_fetch_and_add(&stats.nr_lat_boosts, 1);
		} else if (tctx->task_class == TASK_CLASS_UTIL && !sfi_paused &&
			   wait_ns > LAT_NONUI_TARGET_NS && wait_ns < 200000000ULL) {
			u64 boost = (wait_ns - LAT_NONUI_TARGET_NS) / 16000ULL;

			if (boost > 256)
				boost = 256;
			target_perf += (u32)boost;
			__sync_fetch_and_add(&stats.nr_lat_boosts, 1);
		}
	}
	if (target_perf > SCX_CPUPERF_ONE)
		target_perf = SCX_CPUPERF_ONE;
	if (target_perf < 128)
		target_perf = 128;
	update_cpuperf(cpu, target_perf, now);
}

void BPF_STRUCT_OPS(apple_clpc_stopping, struct task_struct *p, bool runnable)
{
	struct task_ctx *tctx = get_task_ctx(p);
	s32 cpu = scx_bpf_task_cpu(p);
	u64 now = bpf_ktime_get_ns();
	u64 delta = 0;

	if (tctx && tctx->start_ns && now > tctx->start_ns)
		delta = now - tctx->start_ns;

	p->scx.dsq_vtime += (delta * 100ULL) / task_weight(p);

	if (tctx && delta > 0) {
		u32 cap = is_p_cpu(cpu) ? p_cap : e_cap;
		u32 sample_util;
		bool do_update = true;

		if (runnable) {
			if (delta >= 1500000ULL)
				sample_util = p_cap;
			else
				do_update = false;
		} else {
			u64 period = tctx->wake_ns && now > tctx->wake_ns ?
				     now - tctx->wake_ns : SLICE_E_NS;
			if (period < 500000ULL)
				period = 500000ULL;
			sample_util = (u32)((delta * cap) / period);
			if (sample_util > cap)
				sample_util = cap;
		}
		if (do_update)
			tctx->util_ewma = ((tctx->util_ewma * 3) + sample_util) >> 2;
	}

	if (is_p_cpu(cpu)) {
		s32 idx = cpu_to_p_idx[(u32)cpu];

		if (idx >= 0 && idx < SCX_APPLE_MAX_P_CPUS) {
			u64 prev = p_run_since_ns[idx];

			if (rot_engaged && prev && now > prev) {
				u64 rdelta = now - prev;

				if (rdelta < 100000000ULL)
					__sync_fetch_and_add(&p_residency_ns[idx], rdelta);
			}
			p_run_since_ns[idx] = now;
			__sync_fetch_and_and(&p_running_mask, ~(1ULL << idx));
		}
	}
}

void BPF_STRUCT_OPS(apple_clpc_tick, struct task_struct *p)
{
	struct task_ctx *tctx;
	s32 cpu = scx_bpf_task_cpu(p);
	s32 idx;
	u64 now;

	if (cpu < 0 || cpu >= SCX_APPLE_MAX_CPUS || p->nr_cpus_allowed <= 1)
		return;

	tctx = get_task_ctx(p);
	now = bpf_ktime_get_ns();

	if (is_e_cpu(cpu)) {
		if (tctx && tctx->task_class == TASK_CLASS_NORMAL && tctx->start_ns &&
		    now - tctx->start_ns >= 2000000ULL && has_allowed_p(p)) {
			tctx->util_ewma = ((tctx->util_ewma * 3) + p_cap) >> 2;
			if (tctx->util_ewma >= e_util_thresh)
				p->scx.slice = 0;
		}
		return;
	}

	if (!rot_engaged || !is_p_cpu(cpu))
		return;
	idx = cpu_to_p_idx[(u32)cpu];
	if (idx < 0 || idx >= SCX_APPLE_MAX_P_CPUS)
		return;
	if (!(migr_p_mask & (1ULL << idx)))
		return;

	if (tctx && tctx->start_ns && now - tctx->start_ns < 2000000ULL)
		return;

	if (has_idle_non_migr_p(p)) {
		p->scx.slice = 0;
		__sync_fetch_and_add(&stats.nr_rot_evicts, 1);
	}
}

void BPF_STRUCT_OPS(apple_clpc_update_idle, s32 cpu, bool idle)
{
	if (!idle)
		return;
	if (is_e_cpu(cpu)) {
		u64 now = bpf_ktime_get_ns();

		update_cpuperf(cpu, 0, now);
	} else if (is_p_cpu(cpu)) {
		if (!rot_engaged) {
			if (cpu >= 0 && cpu < SCX_APPLE_MAX_CPUS)
				cpu_perf_cur[(u32)cpu] = 0;
			scx_bpf_cpuperf_set(cpu, 0);
		} else {
			u64 now = bpf_ktime_get_ns();

			update_cpuperf(cpu, 0, now);
		}
	}
}

void BPF_STRUCT_OPS(apple_clpc_enable, struct task_struct *p)
{
	struct task_ctx *tctx = get_task_ctx(p);
	struct cgroup *cgrp;

	p->scx.dsq_vtime = dsq_vtime[DSQ_E];
	if (!tctx)
		return;
	cgrp = scx_bpf_task_cgroup(p);
	tctx->task_class = task_class_check(p, cgrp);
	if (cgrp)
		bpf_cgroup_release(cgrp);
	if (!tctx->util_ewma)
		tctx->util_ewma = 128;
}

s32 BPF_STRUCT_OPS(apple_clpc_init_task, struct task_struct *p,
		   struct scx_init_task_args *args)
{
	struct task_ctx *tctx = get_task_ctx(p);

	if (!tctx)
		return -12;
	tctx->util_ewma = 128;
	tctx->task_class = task_class_check(p, args->cgroup);
	return 0;
}

void BPF_STRUCT_OPS(apple_clpc_set_weight, struct task_struct *p, u32 weight)
{
	struct task_ctx *tctx = get_task_ctx(p);
	struct cgroup *cgrp;

	if (!tctx)
		return;
	cgrp = scx_bpf_task_cgroup(p);
	tctx->task_class = task_class_check(p, cgrp);
	if (cgrp)
		bpf_cgroup_release(cgrp);
}

void BPF_STRUCT_OPS(apple_clpc_cgroup_move, struct task_struct *p,
		    struct cgroup *from, struct cgroup *to)
{
	struct task_ctx *tctx = get_task_ctx(p);

	if (!tctx)
		return;
	tctx->task_class = task_class_check(p, to);
}

void BPF_STRUCT_OPS(apple_clpc_cpu_online, s32 cpu)
{
	if (cpu >= 0 && cpu < SCX_APPLE_MAX_CPUS)
		__sync_fetch_and_or(&online_mask, 1ULL << (u32)cpu);
}

void BPF_STRUCT_OPS(apple_clpc_cpu_offline, s32 cpu)
{
	if (cpu >= 0 && cpu < SCX_APPLE_MAX_CPUS)
		__sync_fetch_and_and(&online_mask, ~(1ULL << (u32)cpu));
}

s32 BPF_STRUCT_OPS_SLEEPABLE(apple_clpc_init)
{
	u32 key = 0;
	struct rot_timer_elem *elem;
	s32 ret, cpu;

	active_p_cap = nr_p_cpus;
	ret = scx_bpf_create_dsq(DSQ_E, -1);
	if (ret)
		return ret;
	ret = scx_bpf_create_dsq(DSQ_P, -1);
	if (ret)
		return ret;
	ret = scx_bpf_create_dsq(DSQ_UTIL, -1);
	if (ret)
		return ret;
	ret = scx_bpf_create_dsq(DSQ_BG, -1);
	if (ret)
		return ret;
	for (cpu = 0; cpu < SCX_APPLE_MAX_CPUS; cpu++) {
		if (cpu >= nr_cpus)
			break;
		ret = scx_bpf_create_dsq(DSQ_PIN_BASE + cpu, -1);
		if (ret)
			return ret;
	}

	elem = bpf_map_lookup_elem(&timer_map, &key);
	if (!elem)
		return -22;
	ret = bpf_timer_init(&elem->timer, &timer_map, CLOCK_MONOTONIC);
	if (ret)
		return ret;
	return bpf_timer_set_callback(&elem->timer, rot_timer_cb);
}

void BPF_STRUCT_OPS(apple_clpc_exit, struct scx_exit_info *ei)
{
	stats.exited = 1;
	if (ei)
		stats.exit_kind = (int)ei->exit_code;
}

/*
 * The thermal governor's telemetry, straight from apple_pmp_thermal.ko's
 * tracepoint after every power sample: no userspace polling wakeups.
 */
SEC("?tp_btf/apple_pmp_sched_telem_tp")
int BPF_PROG(on_pmp_sched_telem, const struct apple_pmp_sched_telem *kt)
{
	u32 pcore_mw[SCX_APPLE_MAX_P_CPUS] = {};
	u32 i, nr, rec;

	/* The verifier wants this of every module's tracepoint. */
	if (!kt)
		return 0;

	nr = kt->nr_pcores;
	rec = kt->rec_p_cores;
	if (bpf_core_read(pcore_mw, sizeof(pcore_mw), &kt->pcore_mw))
		return 0;

	telem.p_mw = kt->p_mw;
	telem.e_mw = kt->e_mw;
	telem.gpu_mw = kt->gpu_mw;
	if (kt->pkg_mw > 0)
		telem.pkg_mw = kt->pkg_mw;
	if (kt->util_mw > 0)
		telem.util_mw = kt->util_mw;
	telem.bg_mw = kt->bg_mw;
	telem.skin_mc = kt->skin_mc;
	telem.rec_p_cores = (rec > 0 && rec <= nr_p_cpus) ? rec : nr_p_cpus;
	telem.low_power = kt->low_power ? 1 : 0;
	telem.high_e = kt->high_e ? 1 : 0;
	for (i = 0; i < SCX_APPLE_MAX_P_CPUS; i++) {
		if (i >= nr || i >= nr_p_cpus)
			break;
		telem.pcore_mw[i] = pcore_mw[i];
	}
	telem.update_ns = bpf_ktime_get_ns();
	stats.kern_push_active = 1;
	__sync_fetch_and_add(&stats.nr_kern_pushes, 1);
	return 0;
}

SEC(".struct_ops.link")
struct sched_ext_ops apple_clpc_ops = {
	.select_cpu		= (void *)apple_clpc_select_cpu,
	.enqueue		= (void *)apple_clpc_enqueue,
	.dispatch		= (void *)apple_clpc_dispatch,
	.tick			= (void *)apple_clpc_tick,
	.running		= (void *)apple_clpc_running,
	.stopping		= (void *)apple_clpc_stopping,
	.update_idle		= (void *)apple_clpc_update_idle,
	.enable			= (void *)apple_clpc_enable,
	.init_task		= (void *)apple_clpc_init_task,
	.set_weight		= (void *)apple_clpc_set_weight,
	.cgroup_move		= (void *)apple_clpc_cgroup_move,
	.cpu_online		= (void *)apple_clpc_cpu_online,
	.cpu_offline		= (void *)apple_clpc_cpu_offline,
	.init			= (void *)apple_clpc_init,
	.exit			= (void *)apple_clpc_exit,
	.flags			= SCX_OPS_KEEP_BUILTIN_IDLE | SCX_OPS_ENQ_LAST,
	.timeout_ms		= 5000,
	.name			= "apple_clpc",
};
