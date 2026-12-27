/* SPDX-License-Identifier: GPL-2.0-only */
/*
 * Minimal CO-RE kernel type declarations for scx_t8132 on Linux 7.3+ (aarch64).
 * Uses preserve_access_index so libbpf relocates all field offsets against
 * /sys/kernel/btf/vmlinux at load time without needing a 3 MiB vmlinux.h.
 */
#ifndef _SCX_T8132_VMLINUX_H
#define _SCX_T8132_VMLINUX_H

typedef signed char __s8;
typedef unsigned char __u8;
typedef short int __s16;
typedef short unsigned int __u16;
typedef int __s32;
typedef unsigned int __u32;
typedef long long int __s64;
typedef long long unsigned int __u64;

typedef __s8 s8;
typedef __u8 u8;
typedef __s16 s16;
typedef __u16 u16;
typedef __s32 s32;
typedef __u32 u32;
typedef __s64 s64;
typedef __u64 u64;
typedef __u64 size_t;
typedef __s32 pid_t;
typedef __u16 __be16;
typedef __u32 __be32;
typedef __u32 __wsum;
typedef _Bool bool;

enum {
	false = 0,
	true = 1,
};

#ifndef __ksym
#define __ksym __attribute__((section(".ksyms")))
#endif
#ifndef __weak
#define __weak __attribute__((weak))
#endif

#pragma clang attribute push (__attribute__((preserve_access_index)), apply_to = record)

struct cpumask {
	unsigned long bits[1];
};
typedef struct cpumask cpumask_t;

struct kernfs_node {
	u64 id;
};

struct cgroup {
	struct kernfs_node *kn;
};

struct sched_ext_entity {
	u32 weight;
	u64 slice;
	u64 dsq_vtime;
};

#define PF_KTHREAD	0x00200000

struct task_struct {
	unsigned int flags;
	int static_prio;
	struct sched_ext_entity scx;
	unsigned int policy;
	int nr_cpus_allowed;
	const cpumask_t *cpus_ptr;
	unsigned short migration_disabled;
	pid_t pid;
};

struct scx_init_task_args {
	bool fork;
	struct cgroup *cgroup;
};

struct scx_exit_task_args {
	bool cancelled;
};

struct scx_exit_info {
	int kind;
	s32 exit_cpu;
	s64 exit_code;
	u64 flags;
	const char *reason;
	unsigned long *bt;
	u32 bt_len;
	char *msg;
	char *dump;
};

struct bpf_timer {
	__u64 __opaque[2];
};

struct sched_ext_ops {
	s32 (*select_cpu)(struct task_struct *, s32, u64);
	void (*enqueue)(struct task_struct *, u64);
	void (*dequeue)(struct task_struct *, u64);
	void (*dispatch)(s32, struct task_struct *);
	void (*tick)(struct task_struct *);
	void (*runnable)(struct task_struct *, u64);
	void (*running)(struct task_struct *);
	void (*stopping)(struct task_struct *, bool);
	void (*quiescent)(struct task_struct *, u64);
	bool (*yield)(struct task_struct *, struct task_struct *);
	void (*set_weight)(struct task_struct *, u32);
	void (*set_cpumask)(struct task_struct *, const struct cpumask *);
	void (*update_idle)(s32, bool);
	s32 (*init_task)(struct task_struct *, struct scx_init_task_args *);
	void (*exit_task)(struct task_struct *, struct scx_exit_task_args *);
	void (*enable)(struct task_struct *);
	void (*disable)(struct task_struct *);
	void (*cgroup_move)(struct task_struct *, struct cgroup *, struct cgroup *);
	void (*cpu_online)(s32);
	void (*cpu_offline)(s32);
	s32 (*init)(void);
	void (*exit)(struct scx_exit_info *);
	u32 dispatch_max_batch;
	u64 flags;
	u32 timeout_ms;
	u32 exit_dump_len;
	u64 hotplug_seq;
	char name[128];
};

#pragma clang attribute pop

/* Linux scheduling policies */
#define SCHED_NORMAL		0
#define SCHED_BATCH		3
#define SCHED_IDLE		5

/* Linux clock IDs */
#define CLOCK_MONOTONIC		1

/* BPF map types & flags */
enum bpf_map_type {
	BPF_MAP_TYPE_HASH = 1,
	BPF_MAP_TYPE_ARRAY = 2,
	BPF_MAP_TYPE_TASK_STORAGE = 29,
};

enum {
	BPF_ANY = 0,
	BPF_NOEXIST = 1,
	BPF_EXIST = 2,
	BPF_F_NO_PREALLOC = 1U << 0,
	BPF_LOCAL_STORAGE_GET_F_CREATE = 1U << 0,
};

/* Linux 7.3 sched_ext enums (verified against /sys/kernel/btf/vmlinux) */
enum scx_consts {
	SCX_CPUPERF_ONE = 1024,
};

enum scx_dsq_id_flags {
	SCX_DSQ_FLAG_BUILTIN	= 1ULL << 63,
	SCX_DSQ_FLAG_LOCAL_ON	= 1ULL << 62,
	SCX_DSQ_GLOBAL		= SCX_DSQ_FLAG_BUILTIN | 1,
	SCX_DSQ_LOCAL		= SCX_DSQ_FLAG_BUILTIN | 2,
	SCX_DSQ_LOCAL_ON	= SCX_DSQ_FLAG_BUILTIN | SCX_DSQ_FLAG_LOCAL_ON,
	SCX_DSQ_LOCAL_CPU_MASK	= 0xffffffffULL,
};

enum scx_enq_flags {
	SCX_ENQ_WAKEUP		= 1ULL << 0,
	SCX_ENQ_HEAD		= 1ULL << 16,
	SCX_ENQ_PREEMPT		= 1ULL << 32,
	SCX_ENQ_LAST		= 1ULL << 41,
};

enum scx_kick_flags {
	SCX_KICK_IDLE		= 1ULL << 0,
	SCX_KICK_PREEMPT	= 1ULL << 1,
};

enum scx_ops_flags {
	SCX_OPS_KEEP_BUILTIN_IDLE	= 1ULL << 0,
	SCX_OPS_ENQ_LAST		= 1ULL << 1,
};

enum scx_wake_flags {
	SCX_WAKE_FORK		= 1 << 2,
	SCX_WAKE_TTWU		= 1 << 3,
	SCX_WAKE_SYNC		= 1 << 4,
};

/*
 * The argument of apple_pmp_thermal's apple_pmp_sched_telem_tp tracepoint. Only
 * the names and types matter: libbpf takes each offset from the module's BTF.
 */
struct apple_pmp_sched_telem {
	u32 nr_pcores;
	u32 p_mw;
	u32 e_mw;
	u32 gpu_mw;
	u32 pkg_mw;
	u32 util_mw;
	u32 bg_mw;
	u32 skin_mc;
	u32 rec_p_cores;
	u32 low_power;
	u32 high_e;
	u32 pcore_mw[32];
} __attribute__((preserve_access_index));

/* sched_ext & cpumask kfuncs */
extern s32 scx_bpf_create_dsq(u64 dsq_id, s32 node) __weak __ksym;
extern void scx_bpf_dsq_insert(struct task_struct *p, u64 dsq_id, u64 slice, u64 enq_flags) __weak __ksym;
extern void scx_bpf_dsq_insert_vtime(struct task_struct *p, u64 dsq_id, u64 slice, u64 vtime, u64 enq_flags) __weak __ksym;
extern bool scx_bpf_dsq_move_to_local(u64 dsq_id) __weak __ksym;
extern s32 scx_bpf_dsq_nr_queued(u64 dsq_id) __weak __ksym;
extern struct task_struct *scx_bpf_dsq_peek(u64 dsq_id) __weak __ksym;
extern s32 scx_bpf_task_cpu(const struct task_struct *p) __weak __ksym;
extern void scx_bpf_kick_cpu(s32 cpu, u64 flags) __weak __ksym;
extern bool scx_bpf_test_and_clear_cpu_idle(s32 cpu) __weak __ksym;
extern const struct cpumask *scx_bpf_get_idle_cpumask(void) __weak __ksym;
extern void scx_bpf_put_idle_cpumask(const struct cpumask *idle_mask) __weak __ksym;
extern u32 scx_bpf_cpuperf_cur(s32 cpu) __weak __ksym;
extern void scx_bpf_cpuperf_set(s32 cpu, u32 perf) __weak __ksym;
extern struct cgroup *scx_bpf_task_cgroup(struct task_struct *p) __weak __ksym;
extern void bpf_cgroup_release(struct cgroup *cgrp) __weak __ksym;
extern bool bpf_cpumask_test_cpu(u32 cpu, const struct cpumask *cpumask) __weak __ksym;
extern u64 scx_bpf_now(void) __weak __ksym;

#endif /* _SCX_T8132_VMLINUX_H */
