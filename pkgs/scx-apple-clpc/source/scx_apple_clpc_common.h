/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef _SCX_APPLE_CLPC_COMMON_H
#define _SCX_APPLE_CLPC_COMMON_H

/* Supports all Apple Silicon SoCs (M1-M5 Base/Pro/Max/Ultra, up to 64 CPUs) */
#define SCX_APPLE_MAX_CPUS	64
#define SCX_APPLE_MAX_P_CPUS	32
#define SCX_APPLE_MAX_E_CPUS	16
#define SCX_APPLE_MAX_CLUSTERS	8
#define SCX_APPLE_MAX_OPPS	32

/* Dispatch Queue IDs */
#define DSQ_E			0ULL
#define DSQ_P			1ULL
#define DSQ_UTIL		2ULL
#define DSQ_BG			3ULL
#define NR_SHARED_DSQS		4U
#define DSQ_PIN_BASE		64ULL	/* + CPU: user tasks that can only run there */

/* Task QoS classes matching macOS XNU Clutch + SMC 0x0c02/0x0c03 */
#define TASK_CLASS_NORMAL	0U
#define TASK_CLASS_UTIL		1U
#define TASK_CLASS_BG		2U

/*
 * Default AppleCLPC timing & threshold constants (overridden at startup via
 * /sys/module/apple_pmp_thermal/parameters/policy_cfg from live iBoot ADT):
 */
#define ROT_ENGAGE_MW		3500U
#define ROT_DISENGAGE_MW	2500U
#define ROT_PWR_TC_NS		50000000ULL	/* 50 ms LPF (cpu-rot-cluster-pwr-tc) */
#define ROT_INTERVAL_NS		10000000ULL	/* 10 ms */
#define ROT_DELTA_SET_NS	250000000ULL	/* 250 ms */
#define ROT_DELTA_CLEAR_NS	50000000ULL	/* 50 ms */
#define CORE_MASK_HOLDOFF_NS	10000000ULL	/* 10 ms (cpu-core-mask-raise-holdoff) */
#define PERF_DECAY_TC_NS	10000000ULL	/* 10 ms (cpu-perf-cnt-filter-tc-down) */
#define LAT_UI_TARGET_NS	1000000ULL	/* 1 ms UI/normal dispatch-latency target */
#define LAT_NONUI_TARGET_NS	4000000ULL	/* 4 ms non-UI/utility latency target */

/* 0x0c02 (utility_) / 0x0c03 (background_) PI limiter constants */
#define UTIL_EFFORT_ONE		1000000
#define UTIL_STAGE1_MW		16000U		/* Default cpu-utility-limiter-target */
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
 * Forward progress. Foreground work goes first, but a waiting utility or
 * background queue always gets a turn: at least every *_TURN_NS, sooner the
 * more tasks wait, so that each of them runs about every QUEUE_ROUND_NS.
 */
#define UTIL_TURN_NS		10000000ULL	/* 10 ms */
#define BG_TURN_NS		20000000ULL	/* 20 ms */
#define QUEUE_ROUND_NS		500000000ULL	/* 500 ms */
#define TURN_MIN_NS		1000000ULL	/* 1 ms: at most ~2 CPUs per queue */
#define DEADLINE_MAX_NS		400000000ULL	/* 400 ms: furthest a low weight defers */
#define WEIGHT_MAX		1000U		/* about nice -10 */

struct scx_apple_telem {
	unsigned int p_mw;		/* P-cluster power (mW) */
	unsigned int e_mw;		/* E-cluster power (mW) */
	unsigned int gpu_mw;		/* GPU power (mW) */
	unsigned int pkg_mw;		/* Package thermal budget (mW) */
	unsigned int util_mw;		/* SMC-TO-PPM 0x0c02 utility budget (mW) */
	unsigned int bg_mw;		/* SMC-TO-PPM 0x0c03 background budget (mW) */
	unsigned int skin_mc;		/* Skin temperature (mC) */
	unsigned int rec_p_cores;	/* CLPC Layer 2 recommended P-core count */
	unsigned int low_power;		/* 1 if platform_profile == low-power */
	unsigned int pcore_mw[SCX_APPLE_MAX_P_CPUS]; /* Hardware 4 ms ACC per-P-core mW */
	unsigned int high_e;		/* 1 when P-cluster > high_e_high_mw */
	unsigned int p_opp_mw[SCX_APPLE_MAX_OPPS];
	unsigned int nr_p_opps;
	unsigned long long update_ns;	/* CLOCK_MONOTONIC ns of last update */
};

struct scx_apple_stats {
	unsigned long long nr_enq_e;
	unsigned long long nr_enq_p;
	unsigned long long nr_enq_util;
	unsigned long long nr_enq_bg;
	unsigned long long nr_enq_local;
	unsigned long long nr_rot_engages;
	unsigned long long nr_rot_disengages;
	unsigned long long nr_rot_evicts;
	unsigned long long nr_rot_pref_picks;
	unsigned long long nr_rot_xcluster_picks;
	unsigned long long nr_timer_ticks;
	unsigned long long nr_sfi_pauses;
	unsigned long long nr_bg_sfi_pauses;
	unsigned long long nr_lat_boosts;
	unsigned long long nr_kern_pushes;
	unsigned long long nr_turns;	/* guaranteed utility/background turns */
	unsigned long long nr_enq_pin;
	unsigned int kern_push_active;
	unsigned int rot_engaged;
	unsigned long long pref_mask;
	unsigned long long migr_mask;
	unsigned int util_stage;	/* 0 = open, 1 = E-confined, 2 = SFI duty-cycled */
	unsigned int util_effort;	/* 0..1,000,000 CLPC PI utility effort (0x0c02) */
	unsigned int bg_stage;		/* 0 = open, 1 = E-confined, 2 = SFI duty-cycled */
	unsigned int bg_effort;		/* 0..1,000,000 CLPC PI background effort (0x0c03) */
	unsigned int active_p_cap;	/* Effective recommended P-core count */
	unsigned int est_p_mw;
	unsigned int exited;
	int exit_kind;
	unsigned long long p_residency_ns[SCX_APPLE_MAX_P_CPUS];
};

#endif /* _SCX_APPLE_CLPC_COMMON_H */
