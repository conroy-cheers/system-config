/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef _SCX_T8132_COMMON_H
#define _SCX_T8132_COMMON_H

#define SCX_T8132_MAX_CPUS	16
#define SCX_T8132_MAX_P_CPUS	8
#define SCX_T8132_MAX_E_CPUS	8
#define SCX_T8132_MAX_OPPS	24

/* Dispatch Queue IDs */
#define DSQ_E			0ULL
#define DSQ_P			1ULL
#define DSQ_UTIL		2ULL
#define DSQ_BG			3ULL

/* Task QoS classes matching macOS XNU Clutch + SMC 0x0c02/0x0c03 */
#define TASK_CLASS_NORMAL	0U
#define TASK_CLASS_UTIL		1U
#define TASK_CLASS_BG		2U

/*
 * Apple J713AP (M4 MacBook Air) ADT / AppleT8132CLPC constants:
 * - cpu-dynamic-core-rotation-mode = 2
 * - cpu-rot-pwr-engage-thresh      = 0x38000 (3.50 W = 3500 mW)
 * - cpu-rot-pwr-disengage-thresh   = 0x28000 (2.50 W = 2500 mW)
 * - cpu-rot-cluster-pwr-tc         = 0x32 (50 ms LPF on P-cluster power)
 * - cpu-pref-mask-update-interval  = 10 ms
 * - cpu-migr-mask-update-interval  = 10 ms
 * - cpu-migr-delta-set-threshold   = 250 ms
 * - cpu-migr-delta-clear-threshold = 50 ms
 * - cpu-core-mask-raise-holdoff    = 10 ms
 * - cpu-perf-cnt-filter-tc-down    = 10 ms
 * - cpu-utility-limiter-target     = 0x100000 (16.0 W, overridden by SMC 0x0c02)
 * - cpu-utility-limiter-kp         = 0xccccd (0.050/W)
 * - cpu-utility-limiter-ki         = 0x17ca  (0.0363/(W*s))
 */
#define ROT_ENGAGE_MW		3500U
#define ROT_DISENGAGE_MW	2500U
#define ROT_PWR_TC_NS		50000000ULL	/* 50 ms LPF (cpu-rot-cluster-pwr-tc) */
#define ROT_INTERVAL_NS		10000000ULL	/* 10 ms */
#define ROT_DELTA_SET_NS	250000000ULL	/* 250 ms */
#define ROT_DELTA_CLEAR_NS	50000000ULL	/* 50 ms */
#define CORE_MASK_HOLDOFF_NS	10000000ULL	/* 10 ms (cpu-core-mask-raise-holdoff) */
#define PERF_DECAY_TC_NS	10000000ULL	/* 10 ms */
/* J713 ADT cpu-sched-lat-{ui,nonui}-target (1000 us / 4000 us) */
#define LAT_UI_TARGET_NS	1000000ULL	/* 1 ms UI/normal dispatch-latency target */
#define LAT_NONUI_TARGET_NS	4000000ULL	/* 4 ms non-UI/utility latency target */

/* 0x0c02 (utility_) PI limiter constants (effort scale 0..1,000,000) */
#define UTIL_EFFORT_ONE		1000000
#define UTIL_STAGE1_MW		16000U		/* J713 cpu-utility-limiter-target (16.0 W) */
#define UTIL_STAGE2_MW		2500U		/* Direct SFI trigger fallback */
#define SFI_WINDOW_NS		20000000ULL	/* 20 ms SFI window */
#define SFI_MIN_ON_NS		4000000ULL	/* 20% floor -> never deadlock utility */
#define SFI_BG_MIN_ON_NS	3000000ULL	/* 15% floor -> never deadlock background */
#define TELEM_STALE_NS		15000000000ULL	/* 15 s stale fail-open */

/* Slices (ns) */
#define SLICE_P_NS		3000000ULL	/* 3 ms for snappy P-core gaming/UI */
#define SLICE_E_NS		4000000ULL	/* 4 ms for E-cores */
#define SLICE_UTIL_NS		2000000ULL	/* 2 ms for utility */
#define SLICE_BG_NS		1500000ULL	/* 1.5 ms for background */

/*
 * Kernel-direct 4 ms push payload (matches struct apple_pmp_sched_telem in
 * drivers/thermal/apple-pmp-thermal.c). Validated by exact sizeof match.
 */
struct scx_t8132_kpush {
	unsigned int p_mw;
	unsigned int e_mw;
	unsigned int gpu_mw;
	unsigned int pkg_mw;
	unsigned int util_mw;
	unsigned int bg_mw;
	unsigned int skin_mc;
	unsigned int rec_p_cores;
	unsigned int low_power;
	unsigned int high_e;
	unsigned int pcore_mw[4];
};

struct scx_t8132_telem {
	unsigned int p_mw;		/* SMC PP0b P-cluster rail (mW) */
	unsigned int e_mw;		/* SMC PPbb E-cluster rail (mW) */
	unsigned int gpu_mw;		/* SMC PP1b GPU rail (mW) */
	unsigned int pkg_mw;		/* SMC-TO-PPM 0x0c01 package budget (mW) */
	unsigned int util_mw;		/* SMC-TO-PPM 0x0c02 utility budget (mW) */
	unsigned int bg_mw;		/* SMC-TO-PPM 0x0c03 background budget (mW) */
	unsigned int skin_mc;		/* max(TVS0, TVS1) in mC */
	unsigned int rec_p_cores;	/* CLPC Layer 2 recommended P-core count (1..4) */
	unsigned int low_power;		/* 1 if platform_profile == low-power */
	unsigned int pcore_mw[4];	/* Hardware 4 ms ACC per-P-core power (mW) */
	unsigned int high_e;		/* 1 when P-cluster > 11 W (hyst 6.5 W) */
	unsigned int p_opp_mw[SCX_T8132_MAX_OPPS];
	unsigned int nr_p_opps;
	unsigned long long update_ns;	/* CLOCK_MONOTONIC ns of last userspace update */
};

struct scx_t8132_stats {
	unsigned long long nr_enq_e;
	unsigned long long nr_enq_p;
	unsigned long long nr_enq_util;
	unsigned long long nr_enq_bg;
	unsigned long long nr_enq_local;
	unsigned long long nr_rot_engages;
	unsigned long long nr_rot_disengages;
	unsigned long long nr_rot_evicts;
	unsigned long long nr_rot_pref_picks;
	unsigned long long nr_timer_ticks;
	unsigned long long nr_sfi_pauses;
	unsigned long long nr_bg_sfi_pauses;
	unsigned long long nr_lat_boosts;
	unsigned long long nr_kern_pushes;
	unsigned int kern_push_active;
	unsigned int rot_engaged;
	unsigned int pref_mask;
	unsigned int migr_mask;
	unsigned int util_stage;	/* 0 = open, 1 = E-confined, 2 = SFI duty-cycled */
	unsigned int util_effort;	/* 0..1,000,000 CLPC PI utility effort (0x0c02) */
	unsigned int bg_stage;		/* 0 = open, 1 = E-confined, 2 = SFI duty-cycled */
	unsigned int bg_effort;		/* 0..1,000,000 CLPC PI background effort (0x0c03) */
	unsigned int active_p_cap;	/* Effective recommended P-core count (1..4) */
	unsigned int est_p_mw;
	unsigned int exited;
	int exit_kind;
	unsigned long long p_residency_ns[SCX_T8132_MAX_P_CPUS];
};

#endif /* _SCX_T8132_COMMON_H */
