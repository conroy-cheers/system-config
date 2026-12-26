/* SPDX-License-Identifier: GPL-2.0-only */
/*
 * scx_t8132 - Apple Silicon M4 (J713 / T8132) sched_ext BPF scheduler
 *
 * Implements AppleT8132CLPC-grounded scheduling on Linux 7.3:
 * 1. Asymmetric E-first / P-cluster placement preserving P-cluster idle parking.
 * 2. Exact AppleCLPC Mode 2 P-core thermal rotation (3.50 W engage / 2.50 W
 *    disengage, 10 ms event-driven timer, 250 ms/50 ms residency hysteresis,
 *    non-destructive XNU Edge idle-core eviction).
 * 3. SMC-TO-PPM 0x0c02 (utility_) two-stage throttling (Stage 1 E-cluster
 *    confinement below 15 W; Stage 2 20 ms SFI duty-cycling at/below 2.5 W).
 * 4. Anti-droop schedutil cpuperf handoff with J713's 10 ms downward filter.
 */

#include "scx_t8132_vmlinux.h"
#include <bpf/bpf_helpers.h>
#include <bpf/bpf_tracing.h>
#include "scx_t8132_common.h"

#define BPF_STRUCT_OPS(name, args...) \
	SEC("struct_ops/" #name) BPF_PROG(name, ##args)
#define BPF_STRUCT_OPS_SLEEPABLE(name, args...) \
	SEC("struct_ops.s/" #name) BPF_PROG(name, ##args)

char _license[] SEC("license") = "GPL";

/* Read-only topology initialized by userspace loader before attach */
const volatile u32 nr_cpus = 10;
const volatile u32 nr_p_cpus = 4;
const volatile u32 nr_e_cpus = 6;
const volatile u32 p_cpus[SCX_T8132_MAX_P_CPUS] = {0, 7, 8, 9};
const volatile u32 e_cpus[SCX_T8132_MAX_E_CPUS] = {1, 2, 3, 4, 5, 6};
const volatile u32 p_cpu_mask = (1U << 0) | (1U << 7) | (1U << 8) | (1U << 9);
const volatile u32 e_cpu_mask = (1U << 1) | (1U << 2) | (1U << 3) |
				(1U << 4) | (1U << 5) | (1U << 6);
const volatile s32 cpu_to_p_idx[SCX_T8132_MAX_CPUS] = {
	0, -1, -1, -1, -1, -1, -1, 1, 2, 3, -1, -1, -1, -1, -1, -1
};
const volatile u32 e_cap = 488;
const volatile u32 p_cap = 1024;
const volatile u32 e_util_thresh = 380;		/* ~78% of E-core capacity */

/* Live mutable telemetry (written by userspace loader) and stats (read by loader) */
struct scx_t8132_telem telem;
struct scx_t8132_stats stats;

/* Dynamic online CPU bitmask */
static u32 online_mask = 0x3ff;

/* Per-DSQ virtual time clocks (E, P, UTIL, BG) */
static u64 dsq_vtime[4];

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
};

struct {
	__uint(type, BPF_MAP_TYPE_TASK_STORAGE);
	__uint(map_flags, BPF_F_NO_PREALLOC);
	__type(key, int);
	__type(value, struct task_ctx);
} task_ctx_map SEC(".maps");

/* Per-P-core Mode 2 state */
static u64 p_running_mask;				/* bit i -> p_cpus[i] active */
static u64 p_run_since_ns[SCX_T8132_MAX_P_CPUS];	/* last residency account timestamp */
static u64 p_residency_ns[SCX_T8132_MAX_P_CPUS];	/* cumulative residency since engage */
static volatile u32 rot_engaged;
static volatile u32 pref_p_mask;			/* bit i -> p_cpus[i] preferred */
static volatile u32 migr_p_mask;			/* bit i -> p_cpus[i] migrating */
static u32 rot_p_mw_filt;				/* 50 ms LPF (cpu-rot-cluster-pwr-tc) */
static u64 rot_p_mw_ts;
static u32 rr_p_cursor;
static u32 rr_e_cursor;

/* Per-CPU schedutil perf tracking with 10 ms downward filter */
static u32 cpu_perf_cur[SCX_T8132_MAX_CPUS];
static u64 cpu_perf_ts[SCX_T8132_MAX_CPUS];

/* SFI Stage 2 + CLPC PI utility (0x0c02) & background (0x0c03) & core-mask holdoff */
static volatile u32 sfi_paused;
static volatile u32 bg_sfi_paused;
static volatile u32 active_p_cap = 4;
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

	for (i = 0; i < SCX_T8132_MAX_P_CPUS; i++) {
		if (i >= nr_p_cpus)
			break;
		if (mask & (1ULL << i))
			cnt++;
	}
	return cnt;
}

static __always_inline bool is_p_cpu(s32 cpu)
{
	return cpu >= 0 && cpu < SCX_T8132_MAX_CPUS &&
	       (p_cpu_mask & (1U << cpu));
}

static __always_inline bool is_e_cpu(s32 cpu)
{
	return cpu >= 0 && cpu < SCX_T8132_MAX_CPUS &&
	       (e_cpu_mask & (1U << cpu));
}

static __always_inline bool vtime_before(u64 a, u64 b)
{
	return (s64)(a - b) < 0;
}

static __always_inline u32 effective_util_mw(u64 now)
{
	u64 ts = telem.update_ns;

	if (!ts || now - ts > TELEM_STALE_NS)
		return 30000;	/* fail-open on stale telemetry */
	return telem.util_mw ? telem.util_mw : 30000;
}

static __always_inline u32 effective_bg_mw(u64 now)
{
	u64 ts = telem.update_ns;
	u32 u_mw;

	if (!ts || now - ts > TELEM_STALE_NS)
		return 30000;
	u_mw = telem.util_mw ? telem.util_mw : 30000;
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

/* Estimate P-cluster mW from active P-cores * current OPP power (anchored to PP0b) */
static __always_inline u32 estimate_p_cluster_mw(u64 now)
{
	u32 active_p = 0, opp_mw = 0, est_mw = 0, i;
	u32 cur_perf = 0;

	for (i = 0; i < SCX_T8132_MAX_P_CPUS; i++) {
		if (i >= nr_p_cpus)
			break;
		if (p_running_mask & (1ULL << i))
			active_p++;
	}
	if (active_p > 0) {
		u32 p0 = p_cpus[0];

		if (p0 < SCX_T8132_MAX_CPUS)
			cur_perf = scx_bpf_cpuperf_cur(p0);
		if (telem.nr_p_opps > 0 && telem.nr_p_opps <= SCX_T8132_MAX_OPPS) {
			u32 idx = (cur_perf * (telem.nr_p_opps - 1)) / SCX_CPUPERF_ONE;

			if (idx >= telem.nr_p_opps)
				idx = telem.nr_p_opps - 1;
			if (idx < SCX_T8132_MAX_OPPS)
				opp_mw = telem.p_opp_mw[idx];
		} else {
			/* Fallback quadratic approximation for M4 P-core (279..5006 mW) */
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
	u64 dt;

	if (cpu < 0 || cpu >= SCX_T8132_MAX_CPUS)
		return;
	if (target_perf > SCX_CPUPERF_ONE)
		target_perf = SCX_CPUPERF_ONE;

	cur = cpu_perf_cur[cpu];
	if (target_perf >= cur) {
		/* Instant upward ramp (anti-droop on rotation handoff) */
		next = target_perf;
	} else {
		dt = cpu_perf_ts[cpu] ? now - cpu_perf_ts[cpu] : PERF_DECAY_TC_NS;
		if (dt >= PERF_DECAY_TC_NS * 4) {
			next = target_perf;
		} else {
			/* 1st-order LPF matching J713 cpu-perf-cnt-filter-tc-down (10 ms) */
			u64 diff = cur - target_perf;
			u64 step = (diff * dt) / (PERF_DECAY_TC_NS + dt);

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
 * 1. Accrues active P-core runtime residency for continuous non-switching loops.
 * 2. Runs AppleCLPC Mode 2 engage/disengage + preferred/migration bitmasks.
 * 3. Runs SMC 0x0c02 Stage 2 SFI window gating.
 * 4. Self-disarms when P-cluster is idle and SFI is inactive (0 Hz at idle).
 */
static int rot_timer_cb(void *map, int *key, struct rot_timer_elem *elem)
{
	u64 now = bpf_ktime_get_ns();
	u32 p_mw, u_mw, i;
	bool need_rearm = false;

	__sync_fetch_and_add(&stats.nr_timer_ticks, 1);

	/* 1. Accrue energy-weighted residency for currently running P-cores */
	{
		u32 pcore_sum = 0, pcore_cnt = 0, pcore_avg = 0;
		bool hw_pcore = telem.update_ns && now - telem.update_ns <= TELEM_STALE_NS;

		if (hw_pcore) {
			for (i = 0; i < 4; i++) {
				if (i < nr_p_cpus && (p_running_mask & (1ULL << i)) &&
				    telem.pcore_mw[i] > 0) {
					pcore_sum += telem.pcore_mw[i];
					pcore_cnt++;
				}
			}
			if (pcore_cnt > 0)
				pcore_avg = pcore_sum / pcore_cnt;
		}
		for (i = 0; i < SCX_T8132_MAX_P_CPUS; i++) {
			if (i >= nr_p_cpus)
				break;
			if (p_running_mask & (1ULL << i)) {
				u64 prev = p_run_since_ns[i];

				if (rot_engaged && prev && now > prev) {
					u64 delta = now - prev;

					if (delta < 100000000ULL) {
						/* Weight residency by real hardware per-core mW (0.5x..2.0x) */
						if (pcore_avg >= 250 && i < 4 && telem.pcore_mw[i] > 0) {
							u64 w = ((u64)telem.pcore_mw[i] * 1024ULL) / pcore_avg;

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

	/* 2. Mode 2 engage / disengage (3.50 W engage, 2.50 W disengage, 50 ms LPF) */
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

	if (!rot_engaged && (rot_p_mw_filt > ROT_ENGAGE_MW ||
	    (telem.update_ns && now - telem.update_ns <= TELEM_STALE_NS && telem.high_e))) {
		for (i = 0; i < SCX_T8132_MAX_P_CPUS; i++)
			p_residency_ns[i] = 0;
		pref_p_mask = 0;
		migr_p_mask = 0;
		rot_engaged = 1;
		__sync_fetch_and_add(&stats.nr_rot_engages, 1);
	} else if (rot_engaged && rot_p_mw_filt < ROT_DISENGAGE_MW) {
		rot_engaged = 0;
		pref_p_mask = 0;
		migr_p_mask = 0;
		__sync_fetch_and_add(&stats.nr_rot_disengages, 1);
	}

	/* 3. Compute preferred_bitmask and migration_bitmask (exact AppleCLPC Mode 2) */
	if (rot_engaged && nr_p_cpus >= 2) {
		u64 r[4] = {0, 0, 0, 0};
		u64 s[4];
		u64 r_min, r_med, tmp;
		u32 new_migr = 0, new_pref = 0;

		for (i = 0; i < 4; i++) {
			if (i < nr_p_cpus) {
				r[i] = p_residency_ns[i];
				stats.p_residency_ns[i] = r[i];
			}
			s[i] = r[i];
		}

		/* 4-element sorting network (5 compare-swaps, zero loops for verifier) */
		if (s[0] > s[1]) { tmp = s[0]; s[0] = s[1]; s[1] = tmp; }
		if (s[2] > s[3]) { tmp = s[2]; s[2] = s[3]; s[3] = tmp; }
		if (s[0] > s[2]) { tmp = s[0]; s[0] = s[2]; s[2] = tmp; }
		if (s[1] > s[3]) { tmp = s[1]; s[1] = s[3]; s[3] = tmp; }
		if (s[1] > s[2]) { tmp = s[1]; s[1] = s[2]; s[2] = tmp; }

		r_min = s[0];
		r_med = (s[1] + s[2]) >> 1;

		for (i = 0; i < 4; i++) {
			u64 delta;

			if (i >= nr_p_cpus)
				break;
			delta = r[i] > r_min ? r[i] - r_min : 0;
			if (!(migr_p_mask & (1U << i))) {
				if (delta >= ROT_DELTA_SET_NS)
					new_migr |= (1U << i);
			} else {
				if (delta > ROT_DELTA_CLEAR_NS)
					new_migr |= (1U << i);
			}
			if (r[i] <= r_med)
				new_pref |= (1U << i);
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

	/*
	 * 4. AppleT8132CLPC exact PI utility limiter (0x0c02):
	 *    target = min(UTIL_STAGE1_MW = 16.0 W, 0x0c02)
	 *    kp = 0.050/W (50,000 ppm/W), ki = 0.0363/(W*s) (36,300 ppm/(W*s))
	 *    Stage 0 (effort >= 90%): open (E-first, P can help when idle)
	 *    Stage 1 (50% <= effort < 90%): strict E-cluster confinement
	 *    Stage 2 (effort < 50%): smooth 20 ms SFI duty-cycling (20% floor)
	 */
	u_mw = effective_util_mw(now);
	if (u_mw >= UTIL_STAGE1_MW && util_effort >= UTIL_EFFORT_ONE) {
		util_pi_i = UTIL_EFFORT_ONE;
		util_effort = UTIL_EFFORT_ONE;
		util_pi_last_ns = now;
		stats.util_stage = 0;
		stats.util_effort = util_effort;
		sfi_paused = 0;
	} else {
		u32 target_u = u_mw < UTIL_STAGE1_MW ? u_mw : UTIL_STAGE1_MW;
		/* Measure discretionary power: E-cluster + P-cluster when open */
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

		if (u_mw >= UTIL_STAGE1_MW && util_effort >= 900000) {
			stats.util_stage = 0;
			sfi_paused = 0;
		} else if (util_effort >= 500000 &&
			   !(u_mw <= UTIL_STAGE2_MW && telem.e_mw > u_mw)) {
			/* Stage 1: confine DSQ_UTIL strictly to E-cluster */
			stats.util_stage = 1;
			sfi_paused = 0;
			if (util_effort < UTIL_EFFORT_ONE)
				need_rearm = true;
		} else {
			/* Stage 2: proportional 20 ms SFI duty-cycling (20% floor) */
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
					for (i = 0; i < SCX_T8132_MAX_E_CPUS; i++) {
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

	/*
	 * 5. AppleT8132CLPC separate 0x0c03 (background_) PI + SFI lane
	 *    (_sched_perfcontrol_sfi_set_bg_offtime equivalent).
	 */
	{
		u32 b_mw = effective_bg_mw(now);

		if (b_mw >= UTIL_STAGE1_MW && bg_effort >= UTIL_EFFORT_ONE) {
			bg_pi_i = UTIL_EFFORT_ONE;
			bg_effort = UTIL_EFFORT_ONE;
			bg_pi_last_ns = now;
			stats.bg_stage = 0;
			stats.bg_effort = bg_effort;
			bg_sfi_paused = 0;
		} else {
			u32 target_b = b_mw < UTIL_STAGE1_MW ? b_mw : UTIL_STAGE1_MW;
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

			if (b_mw >= UTIL_STAGE1_MW && bg_effort >= 900000) {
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
						for (i = 0; i < SCX_T8132_MAX_E_CPUS; i++) {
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

	/* Keep timer running only while P-cores are active, rotation engaged, or SFI active */
	if (p_running_mask || rot_engaged || need_rearm) {
		bpf_timer_start(&elem->timer, ROT_INTERVAL_NS, 0);
		return 0;
	}

	/* Self-disarm at 0 Hz idle; re-check after release to close arming race */
	__sync_lock_test_and_set(&timer_armed, 0);
	if (p_running_mask || rot_engaged)
		arm_rot_timer();
	return 0;
}

static __always_inline bool has_allowed_e(struct task_struct *p);

/* Pick an idle P-core honoring AppleCLPC Mode 2 + recommended P-core cap */
static __always_inline s32 pick_idle_p_cpu(struct task_struct *p, s32 prev_cpu)
{
	u32 start = __sync_fetch_and_add(&rr_p_cursor, 1);
	u32 pass, i;

	/* Honor CLPC core consolidation (cpu-power-limit-rm-cores) if task can use E-cores */
	if (active_p_cap < nr_p_cpus && popcount_p_mask(p_running_mask) >= active_p_cap &&
	    has_allowed_e(p))
		return -1;

	/* Fast path: keep prev_cpu if it's an idle preferred P-core */
	if (is_p_cpu(prev_cpu) && (online_mask & (1U << prev_cpu)) &&
	    bpf_cpumask_test_cpu(prev_cpu, p->cpus_ptr)) {
		s32 idx = cpu_to_p_idx[prev_cpu];

		if (idx >= 0 && idx < SCX_T8132_MAX_P_CPUS) {
			bool ok = !rot_engaged || (pref_p_mask & (1U << idx));

			if (ok && scx_bpf_test_and_clear_cpu_idle(prev_cpu))
				return prev_cpu;
		}
	}

	/*
	 * 3-pass XNU Edge priority:
	 * pass 0: preferred_bitmask (when rotation engaged)
	 * pass 1: ~migration_bitmask
	 * pass 2: any idle P-core (non-destructive fallback for 3-4 threads)
	 */
	for (pass = 0; pass < 3; pass++) {
		if (pass == 0 && (!rot_engaged || !pref_p_mask))
			continue;
		if (pass == 1 && !rot_engaged)
			continue;
		for (i = 0; i < SCX_T8132_MAX_P_CPUS; i++) {
			u32 idx, c;

			if (i >= nr_p_cpus)
				break;
			idx = (start + i) % nr_p_cpus;
			if (idx >= SCX_T8132_MAX_P_CPUS)
				continue;
			if (pass == 0 && !(pref_p_mask & (1U << idx)))
				continue;
			if (pass == 1 && (migr_p_mask & (1U << idx)))
				continue;
			c = p_cpus[idx];
			if (c >= SCX_T8132_MAX_CPUS || !(online_mask & (1U << c)))
				continue;
			if (!bpf_cpumask_test_cpu(c, p->cpus_ptr))
				continue;
			if (scx_bpf_test_and_clear_cpu_idle(c)) {
				if (pass == 0)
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

	if (is_e_cpu(prev_cpu) && (online_mask & (1U << prev_cpu)) &&
	    bpf_cpumask_test_cpu(prev_cpu, p->cpus_ptr) &&
	    scx_bpf_test_and_clear_cpu_idle(prev_cpu))
		return prev_cpu;

	for (i = 0; i < SCX_T8132_MAX_E_CPUS; i++) {
		u32 idx, c;

		if (i >= nr_e_cpus)
			break;
		idx = (start + i) % nr_e_cpus;
		if (idx >= SCX_T8132_MAX_E_CPUS)
			continue;
		c = e_cpus[idx];
		if (c >= SCX_T8132_MAX_CPUS || !(online_mask & (1U << c)))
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

	for (i = 0; i < SCX_T8132_MAX_P_CPUS; i++) {
		u32 c;

		if (i >= nr_p_cpus)
			break;
		c = p_cpus[i];
		if (c < SCX_T8132_MAX_CPUS && (online_mask & (1U << c)) &&
		    bpf_cpumask_test_cpu(c, p->cpus_ptr))
			return true;
	}
	return false;
}

static __always_inline bool has_allowed_e(struct task_struct *p)
{
	u32 i;

	for (i = 0; i < SCX_T8132_MAX_E_CPUS; i++) {
		u32 c;

		if (i >= nr_e_cpus)
			break;
		c = e_cpus[i];
		if (c < SCX_T8132_MAX_CPUS && (online_mask & (1U << c)) &&
		    bpf_cpumask_test_cpu(c, p->cpus_ptr))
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

	for (i = 0; i < SCX_T8132_MAX_P_CPUS; i++) {
		u32 c;

		if (i >= nr_p_cpus)
			break;
		if (migr_p_mask & (1U << i))
			continue;
		c = p_cpus[i];
		if (c >= SCX_T8132_MAX_CPUS || !(online_mask & (1U << c)))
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
	u64 now = bpf_ktime_get_ns();

	if (!has_allowed_p(p))
		return false;
	if (!has_allowed_e(p))
		return true;

	if (tctx && tctx->task_class != TASK_CLASS_NORMAL) {
		/* Utility (0x0c02) and Background (0x0c03) always prefer E-cluster first */
		return false;
	}

	/* Under macOS Low Power Mode, raise E->P promotion bar to keep work on E-cores */
	if (telem.low_power && tctx && tctx->util_ewma < 768)
		return false;

	/* Promote heavy tasks (>= 78% of E-core capacity) to P-cores */
	if (tctx && tctx->util_ewma >= e_util_thresh)
		return true;

	/* Interactive sync wakees from a P-core waker stay on P-cluster if non-trivial */
	if ((wake_flags & SCX_WAKE_SYNC) && tctx && tctx->util_ewma >= 256 &&
	    is_p_cpu(bpf_get_smp_processor_id()))
		return true;

	return false;
}

s32 BPF_STRUCT_OPS(t8132_select_cpu, struct task_struct *p, s32 prev_cpu,
		   u64 wake_flags)
{
	struct task_ctx *tctx = get_task_ctx(p);
	u64 now = bpf_ktime_get_ns();
	s32 cpu = -1;
	bool wants_p;

	if (tctx) {
		tctx->wake_ns = now;
		tctx->wake_urgent = (wake_flags & SCX_WAKE_SYNC) ? 1 : 0;
	}

	/* Per-CPU pinned tasks stay on prev_cpu (sched_ext handles real migration_disabled automatically) */
	if (p->nr_cpus_allowed == 1) {
		if (scx_bpf_test_and_clear_cpu_idle(prev_cpu)) {
			scx_bpf_dsq_insert(p, SCX_DSQ_LOCAL, SLICE_E_NS, 0);
			__sync_fetch_and_add(&stats.nr_enq_local, 1);
		}
		return prev_cpu;
	}

	/* Under Stage 2 SFI pause, don't direct-dispatch utility/background tasks */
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
		/* E-first low-util placement keeps P-cluster parked at idle */
		cpu = pick_idle_e_cpu(p, prev_cpu);
		if (cpu < 0) {
			bool p_blocked = tctx &&
				((tctx->task_class == TASK_CLASS_UTIL &&
				  effective_util_mw(now) < UTIL_STAGE1_MW) ||
				 (tctx->task_class == TASK_CLASS_BG &&
				  effective_bg_mw(now) < UTIL_STAGE1_MW));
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

void BPF_STRUCT_OPS(t8132_enqueue, struct task_struct *p, u64 enq_flags)
{
	struct task_ctx *tctx = get_task_ctx(p);
	u64 now = bpf_ktime_get_ns();
	u64 dsq_id, slice, vtime;
	bool wants_p;

	if (tctx)
		tctx->enq_ns = now;

	/* Per-CPU pinned tasks go straight to local DSQ */
	if (p->nr_cpus_allowed == 1) {
		scx_bpf_dsq_insert(p, SCX_DSQ_LOCAL, SLICE_E_NS, enq_flags);
		__sync_fetch_and_add(&stats.nr_enq_local, 1);
		return;
	}

	if (tctx && tctx->task_class == TASK_CLASS_BG) {
		dsq_id = DSQ_BG;
		slice = SLICE_BG_NS;
		__sync_fetch_and_add(&stats.nr_enq_bg, 1);
	} else if (tctx && tctx->task_class == TASK_CLASS_UTIL) {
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

	/* Bounded vtime prevents sleeper starvation while boosting interactive wakeups */
	vtime = p->scx.dsq_vtime;
	if (dsq_id < 4) {
		u64 cur_vtime = dsq_vtime[dsq_id];
		u64 min_vtime = cur_vtime > slice ? cur_vtime - slice : 0;

		if (vtime_before(vtime, min_vtime))
			vtime = min_vtime;
		if (tctx && tctx->wake_urgent) {
			/* Slight deadline edge for SCX_WAKE_SYNC (Hyprland / game futexes) */
			vtime = min_vtime;
			tctx->wake_urgent = 0;
		}
	}

	/*
	 * Fast-path for SCX_ENQ_LAST on the right cluster:
	 * Preserve hot L1/BTB/TLB by keeping a P-core thread on its current
	 * P-core until AppleCLPC Mode 2 marks that core in migr_p_mask
	 * (>= 250 ms residency lead). Similarly keep E-core threads on their
	 * current E-core until they promote to DSQ_P.
	 */
	if (enq_flags & SCX_ENQ_LAST) {
		s32 cur = scx_bpf_task_cpu(p);

		if (dsq_id == DSQ_P && is_p_cpu(cur) && cur >= 0 &&
		    cur < SCX_T8132_MAX_CPUS) {
			s32 idx = cpu_to_p_idx[cur];
			bool must_evict = rot_engaged && idx >= 0 &&
					  idx < SCX_T8132_MAX_P_CPUS &&
					  (migr_p_mask & (1U << idx)) &&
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

	/*
	 * Insert into the target cluster DSQ and kick an idle target CPU.
	 * Using the shared cluster DSQ (instead of SCX_DSQ_LOCAL_ON) works
	 * cleanly both for wakeups and for SCX_ENQ_LAST cross-cluster E->P
	 * promotions and Mode 2 P->P evictions while p is still on_cpu.
	 */
	scx_bpf_dsq_insert_vtime(p, dsq_id, slice, vtime, enq_flags);

	if (dsq_id == DSQ_P) {
		s32 c = pick_idle_p_cpu(p, -1);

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
		} else if (effective_util_mw(now) >= UTIL_STAGE1_MW) {
			c = pick_idle_p_cpu(p, -1);
			if (c >= 0)
				scx_bpf_kick_cpu(c, SCX_KICK_IDLE);
		}
	} else if (dsq_id == DSQ_BG && !bg_sfi_paused) {
		s32 c = pick_idle_e_cpu(p, -1);

		if (c >= 0) {
			scx_bpf_kick_cpu(c, SCX_KICK_IDLE);
		} else if (effective_bg_mw(now) >= UTIL_STAGE1_MW) {
			c = pick_idle_p_cpu(p, -1);
			if (c >= 0)
				scx_bpf_kick_cpu(c, SCX_KICK_IDLE);
		}
	}
}

void BPF_STRUCT_OPS(t8132_dispatch, s32 cpu, struct task_struct *prev)
{
	u64 now = bpf_ktime_get_ns();

	if (is_p_cpu(cpu)) {
		/*
		 * XNU Edge Mode 2 guard: if this P-core is in migration_bitmask
		 * and an idle non-migrating P-core can run the next DSQ_P task,
		 * kick that cooler P-core and yield instead of stealing it back.
		 */
		if (rot_engaged && cpu >= 0 && cpu < SCX_T8132_MAX_CPUS) {
			s32 idx = cpu_to_p_idx[cpu];

			if (idx >= 0 && idx < SCX_T8132_MAX_P_CPUS &&
			    (migr_p_mask & (1U << idx))) {
				struct task_struct *head = scx_bpf_dsq_peek(DSQ_P);

				if (head && has_idle_non_migr_p(head)) {
					s32 c = pick_idle_p_cpu(head, -1);

					if (c >= 0 && c != cpu) {
						scx_bpf_kick_cpu(c, SCX_KICK_IDLE);
						return;
					}
				}
			}
		}

		if (scx_bpf_dsq_move_to_local(DSQ_P))
			return;
		if (scx_bpf_dsq_move_to_local(DSQ_E))
			return;
		/* Only allow P-cores to drain DSQ_UTIL / DSQ_BG when skin is cool (< 38 C) */
		if (effective_util_mw(now) >= UTIL_STAGE1_MW && stats.util_stage == 0) {
			if (scx_bpf_dsq_move_to_local(DSQ_UTIL))
				return;
		}
		if (effective_bg_mw(now) >= UTIL_STAGE1_MW && stats.bg_stage == 0) {
			if (scx_bpf_dsq_move_to_local(DSQ_BG))
				return;
		}
		return;
	}

	/* E-core dispatch order: normal E -> utility -> background -> P spillover if P-cap saturated */
	if (scx_bpf_dsq_move_to_local(DSQ_E))
		return;
	if (!sfi_paused) {
		if (scx_bpf_dsq_move_to_local(DSQ_UTIL))
			return;
	}
	if (!bg_sfi_paused) {
		if (scx_bpf_dsq_move_to_local(DSQ_BG))
			return;
	}
	if (popcount_p_mask(p_running_mask) >= active_p_cap)
		scx_bpf_dsq_move_to_local(DSQ_P);
}

void BPF_STRUCT_OPS(t8132_running, struct task_struct *p)
{
	struct task_ctx *tctx = get_task_ctx(p);
	s32 cpu = scx_bpf_task_cpu(p);
	u64 now = bpf_ktime_get_ns();
	u32 util, target_perf;

	if (tctx)
		tctx->start_ns = now;

	/* Track active P-core residency bitmask + arm 10 ms timer only on real P load */
	if (is_p_cpu(cpu)) {
		s32 idx = cpu_to_p_idx[cpu];
		u64 mask;

		if (idx >= 0 && idx < SCX_T8132_MAX_P_CPUS) {
			p_run_since_ns[idx] = now;
			mask = __sync_or_and_fetch(&p_running_mask, 1ULL << idx);
		} else {
			mask = p_running_mask;
		}
		/* Arm 10 ms timer only when rotation is engaged, P-power is high, or >=2 P-cores / heavy P task runs */
		if (rot_engaged ||
		    (tctx && tctx->util_ewma >= 512) ||
		    (mask & (mask - 1)) != 0 ||
		    telem.p_mw >= (ROT_ENGAGE_MW - 500))
			arm_rot_timer();
	/* Arm 10 ms timer for utility/bg PI limiters when 0x0c02 or 0x0c03 drops below 16 W */
	} else if (tctx && tctx->task_class == TASK_CLASS_UTIL &&
		   effective_util_mw(now) < UTIL_STAGE1_MW) {
		arm_rot_timer();
	} else if (tctx && tctx->task_class == TASK_CLASS_BG &&
		   effective_bg_mw(now) < UTIL_STAGE1_MW) {
		arm_rot_timer();
	}

	/* Advance DSQ vtime clock */
	if (tctx && tctx->task_class == TASK_CLASS_BG) {
		if (vtime_before(dsq_vtime[DSQ_BG], p->scx.dsq_vtime))
			dsq_vtime[DSQ_BG] = p->scx.dsq_vtime;
	} else if (tctx && tctx->task_class == TASK_CLASS_UTIL) {
		if (vtime_before(dsq_vtime[DSQ_UTIL], p->scx.dsq_vtime))
			dsq_vtime[DSQ_UTIL] = p->scx.dsq_vtime;
	} else if (is_p_cpu(cpu)) {
		if (vtime_before(dsq_vtime[DSQ_P], p->scx.dsq_vtime))
			dsq_vtime[DSQ_P] = p->scx.dsq_vtime;
	} else {
		if (vtime_before(dsq_vtime[DSQ_E], p->scx.dsq_vtime))
			dsq_vtime[DSQ_E] = p->scx.dsq_vtime;
	}

	/*
	 * Anti-droop schedutil cpuperf handoff + J713 CLPC dispatch-latency
	 * boost (cpu-sched-lat-ui-target = 1 ms, nonui-target = 4 ms):
	 * raise cpuperf immediately on task start using EWMA + 25% headroom,
	 * and boost further if dispatch wait exceeded the latency target.
	 */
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

void BPF_STRUCT_OPS(t8132_stopping, struct task_struct *p, bool runnable)
{
	struct task_ctx *tctx = get_task_ctx(p);
	s32 cpu = scx_bpf_task_cpu(p);
	u64 now = bpf_ktime_get_ns();
	u64 delta = 0;
	u32 weight = p->scx.weight ? p->scx.weight : 100;

	if (tctx && tctx->start_ns && now > tctx->start_ns)
		delta = now - tctx->start_ns;

	/* Charge vtime proportional to 100 / weight */
	p->scx.dsq_vtime += (delta * 100ULL) / weight;

	/* Update per-task utilization EWMA (0..1024 in P-core capacity units) */
	if (tctx && delta > 0) {
		u32 cap = is_p_cpu(cpu) ? p_cap : e_cap;
		u32 sample_util;
		bool do_update = true;

		if (runnable) {
			/*
			 * Only count slice exhaustion (delta >= 1.5 ms) as full
			 * demand; ignore tiny preemptions (< 1.5 ms) so brief
			 * E-core tasks don't falsely spike onto P-cores.
			 */
			if (delta >= 1500000ULL)
				sample_util = p_cap;
			else
				do_update = false;
		} else {
			/* Voluntary sleep -> duty cycle over elapsed wakeup period */
			u64 period = tctx->wake_ns && now > tctx->wake_ns ?
				     now - tctx->wake_ns : SLICE_E_NS;
			if (period < 500000ULL)
				period = 500000ULL;
			sample_util = (u32)((delta * cap) / period);
			if (sample_util > cap)
				sample_util = cap;
		}
		/* 3/4 old + 1/4 new EWMA */
		if (do_update)
			tctx->util_ewma = ((tctx->util_ewma * 3) + sample_util) >> 2;
	}

	/* Account final residency fragment on P-core & clear active bit */
	if (is_p_cpu(cpu)) {
		s32 idx = cpu_to_p_idx[cpu];

		if (idx >= 0 && idx < SCX_T8132_MAX_P_CPUS) {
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

/*
 * Active Mode 2 eviction (exact XNU Edge rule):
 * Only evict a running thread off a migration_bitmask P-core if an idle
 * non-migration P-core allowed by p->cpus_ptr exists, and only after >= 2 ms
 * on-core so short interactive/render slices are never interrupted mid-work.
 */
void BPF_STRUCT_OPS(t8132_tick, struct task_struct *p)
{
	struct task_ctx *tctx;
	s32 cpu = scx_bpf_task_cpu(p);
	s32 idx;
	u64 now;

	if (cpu < 0 || cpu >= SCX_T8132_MAX_CPUS || p->nr_cpus_allowed <= 1)
		return;

	tctx = get_task_ctx(p);
	now = bpf_ktime_get_ns();

	/* Fast E->P promotion for non-utility CPU-bound threads running alone on an E-core */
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
	idx = cpu_to_p_idx[cpu];
	if (idx < 0 || idx >= SCX_T8132_MAX_P_CPUS)
		return;
	if (!(migr_p_mask & (1U << idx)))
		return;

	if (tctx && tctx->start_ns && now - tctx->start_ns < 2000000ULL)
		return;

	if (has_idle_non_migr_p(p)) {
		p->scx.slice = 0;
		__sync_fetch_and_add(&stats.nr_rot_evicts, 1);
	}
}

void BPF_STRUCT_OPS(t8132_update_idle, s32 cpu, bool idle)
{
	if (!idle)
		return;
	if (is_e_cpu(cpu)) {
		u64 now = bpf_ktime_get_ns();

		update_cpuperf(cpu, 0, now);
	} else if (is_p_cpu(cpu)) {
		if (!rot_engaged) {
			if (cpu >= 0 && cpu < SCX_T8132_MAX_CPUS)
				cpu_perf_cur[cpu] = 0;
			scx_bpf_cpuperf_set(cpu, 0);
		} else {
			u64 now = bpf_ktime_get_ns();

			update_cpuperf(cpu, 0, now);
		}
	}
}

void BPF_STRUCT_OPS(t8132_enable, struct task_struct *p)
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

s32 BPF_STRUCT_OPS(t8132_init_task, struct task_struct *p,
		   struct scx_init_task_args *args)
{
	struct task_ctx *tctx = get_task_ctx(p);

	if (!tctx)
		return -12; /* -ENOMEM */
	tctx->util_ewma = 128;
	tctx->task_class = task_class_check(p, args->cgroup);
	return 0;
}

void BPF_STRUCT_OPS(t8132_set_weight, struct task_struct *p, u32 weight)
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

void BPF_STRUCT_OPS(t8132_cgroup_move, struct task_struct *p,
		    struct cgroup *from, struct cgroup *to)
{
	struct task_ctx *tctx = get_task_ctx(p);

	if (!tctx)
		return;
	tctx->task_class = task_class_check(p, to);
}

void BPF_STRUCT_OPS(t8132_cpu_online, s32 cpu)
{
	if (cpu >= 0 && cpu < SCX_T8132_MAX_CPUS)
		__sync_fetch_and_or(&online_mask, 1U << cpu);
}

void BPF_STRUCT_OPS(t8132_cpu_offline, s32 cpu)
{
	if (cpu >= 0 && cpu < SCX_T8132_MAX_CPUS)
		__sync_fetch_and_and(&online_mask, ~(1U << cpu));
}

s32 BPF_STRUCT_OPS_SLEEPABLE(t8132_init)
{
	u32 key = 0;
	struct rot_timer_elem *elem;
	s32 ret;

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

	elem = bpf_map_lookup_elem(&timer_map, &key);
	if (!elem)
		return -22; /* -EINVAL */
	ret = bpf_timer_init(&elem->timer, &timer_map, CLOCK_MONOTONIC);
	if (ret)
		return ret;
	return bpf_timer_set_callback(&elem->timer, rot_timer_cb);
}

void BPF_STRUCT_OPS(t8132_exit, struct scx_exit_info *ei)
{
	/* Clean detach; kernel restores EEVDF + EAS automatically */
	stats.exited = 1;
	if (ei)
		stats.exit_kind = (int)ei->exit_code;
}

/*
 * Kernel-direct 4 ms telemetry push from apple_pmp_thermal.ko
 * (apple_pmp_fast_power_work / apple_pmp_power_work) via ARM64 fentry
 * trampoline: zero userspace polling wakeups, zero sysfs formatting.
 * Marked optional ('?') so loader enables it only when the kernel exposes
 * apple_pmp_sched_telem_push, falling back cleanly to userspace pread().
 */
SEC("?fentry/apple_pmp_sched_telem_push")
int BPF_PROG(on_pmp_sched_telem, const void *data, u32 size)
{
	struct scx_t8132_kpush kp;

	if (!data || size != sizeof(kp))
		return 0;
	if (bpf_probe_read_kernel(&kp, sizeof(kp), data) != 0)
		return 0;

	telem.p_mw = kp.p_mw;
	telem.e_mw = kp.e_mw;
	telem.gpu_mw = kp.gpu_mw;
	if (kp.pkg_mw > 0)
		telem.pkg_mw = kp.pkg_mw;
	if (kp.util_mw > 0)
		telem.util_mw = kp.util_mw;
	telem.bg_mw = kp.bg_mw;
	telem.skin_mc = kp.skin_mc;
	telem.rec_p_cores = (kp.rec_p_cores > 0 && kp.rec_p_cores <= nr_p_cpus) ?
			    kp.rec_p_cores : nr_p_cpus;
	telem.low_power = kp.low_power ? 1 : 0;
	telem.high_e = kp.high_e ? 1 : 0;
	telem.pcore_mw[0] = kp.pcore_mw[0];
	telem.pcore_mw[1] = kp.pcore_mw[1];
	telem.pcore_mw[2] = kp.pcore_mw[2];
	telem.pcore_mw[3] = kp.pcore_mw[3];
	telem.update_ns = bpf_ktime_get_ns();
	stats.kern_push_active = 1;
	__sync_fetch_and_add(&stats.nr_kern_pushes, 1);
	return 0;
}

SEC(".struct_ops.link")
struct sched_ext_ops t8132_ops = {
	.select_cpu		= (void *)t8132_select_cpu,
	.enqueue		= (void *)t8132_enqueue,
	.dispatch		= (void *)t8132_dispatch,
	.tick			= (void *)t8132_tick,
	.running		= (void *)t8132_running,
	.stopping		= (void *)t8132_stopping,
	.update_idle		= (void *)t8132_update_idle,
	.enable			= (void *)t8132_enable,
	.init_task		= (void *)t8132_init_task,
	.set_weight		= (void *)t8132_set_weight,
	.cgroup_move		= (void *)t8132_cgroup_move,
	.cpu_online		= (void *)t8132_cpu_online,
	.cpu_offline		= (void *)t8132_cpu_offline,
	.init			= (void *)t8132_init,
	.exit			= (void *)t8132_exit,
	.flags			= SCX_OPS_KEEP_BUILTIN_IDLE | SCX_OPS_ENQ_LAST,
	.timeout_ms		= 5000,
	.name			= "t8132",
};
