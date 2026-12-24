/* SPDX-License-Identifier: GPL-2.0 */
/*
 * Shared infrastructure of droid_lkm_pids / droid_lkm_cpu.
 *
 * Why this file exists
 * ------------------
 * The two modules each implemented a full "cgroup struct layout check":
 *
 *   pids_mod.c: ctl_read_ptr / ctl_is_kptr / ctl_layout_init
 *   cpu_mod.c : ctl_read_ptr / cpu_layout_init
 *
 * only 15% of the lines in the two files (901 / 902 lines) were identical, because the cpu one was
 * copied from pids (cpu_mod.c still carries a comment "same approach as droid_lkm_pids").
 *
 * The real problem is that **check strength had drifted**: pids did two checks
 *   1. init_css_set.dfl_cgrp must equal &cgrp_dfl_root.cgrp
 *   2. init_task.cgroups     must equal &init_css_set
 * while cpu only did the first. When a third check is needed, fixing one and missing the other is the next panic.
 *
 * So it was factored out: both get the same checks and a change is made once.
 *
 * Note: only the **source** is shared, the .ko files are not merged. common.o is linked into both modules,
 * which remain independent and can be insmod'ed / rmmod'ed separately.
 *
 * How the offset correction works
 * ------------------
 * offsetof is computed at compile time from the headers used for the build; on real devices
 * the arrays sized by CGROUP_SUBSYS_COUNT inside struct css_set / struct task_struct
 * (css_set->subsys[], members before task_struct->cgroups, etc.) grow and shrink with how many
 * cgroup controllers the kernel actually built in. So count at runtime the non-NULL pointers
 * in cgroup_subsys[]; the difference x 8 is the correction.
 *
 * Same class of trap as rhashtable: **do not trust compile-time layout, verify at runtime**.
 */
#ifndef DROID_LKM_CGROUPLIMITS_COMMON_H
#define DROID_LKM_CGROUPLIMITS_COMMON_H

#include <linux/kprobes.h>
#include <linux/types.h>

/*
 * Probe routing (module_param route).
 *
 *   0 = auto     inline first, fall back to kprobe if inline cannot be installed (default)
 *   1 = inline   inline only; give up the probe if it cannot be installed
 *   2 = kprobe   kprobe only (the previous behaviour)
 *
 * Rationale: an inline hit is one b instruction (tens of ns), a kprobe hit takes an exception
 * (about 1-3 us). cgroup_can_fork hits on every fork and is the only hot path.
 * But inline needs the exact original signature, while a kprobe pre_handler only touches regs
 * and is naturally cross-version. So inline is enabled only on versions with a confirmed signature.
 *
 * Why there is no ftrace tier: mali_nsfix once had an ftrace backend (full replacement,
 * `regs->pc = nshf_get_pid`), but the device kernel has `# CONFIG_FUNCTION_TRACER is not
 * set`, with no __fentry__ patch point; it compiled to nothing on all seven KMIs and was removed
 * (see 9c55507 / af07489). That version was also a **full replacement** (own find_get_pid,
 * never running the original); can_fork is the opposite: on success the original must run, only
 * over the limit refuses. ftrace IPMODIFY can only redirect pc and cannot do the kprobe-style
 * `pc = lr` of "skip the body but still return". So only inline or kprobe.
 */
extern unsigned int ctl_route;

/* Engine init: hk_init + KallRecon as the resolve callback. Returns negative on failure.
 * Implemented and called by the pids module (cpu does not link the engine). */
int ctl_hk_init(void);
void ctl_hk_exit(void);

/* layout anchor symbols, resolved at runtime */
struct ctl_anchors {
	unsigned long subsys;		/* cgroup_subsys[] */
	unsigned long init_css;		/* init_css_set */
	unsigned long dfl_root;		/* cgrp_dfl_root */
	unsigned long init_task;	/* init_task */
};

/* verification results; both modules decide from them whether to install hooks */
struct ctl_layout {
	int controllers;		/* actual number of controllers in cgroup_subsys[] */
	int built_against;		/* CGROUP_SUBSYS_COUNT at build time */
	long delta_bytes;		/* (controllers - built_against) * 8 */
	unsigned long css_dfl_cgrp_off;	/* corrected offset of css_set.dfl_cgrp */
	unsigned long task_cgroups_off;	/* offset of task_struct.cgroups */
	unsigned long kn_priv_off;	/* offset of kernfs_node.priv */
	bool css_verified;		/* check 1 passed */
	bool task_verified;		/* check 2 passed */
};

/* Safely read a kernel pointer. Returns false on failure and never crashes on unreadable memory. */
bool __nocfi ctl_read_ptr(unsigned long addr, unsigned long *out);

/* Whether a value looks like a kernel pointer (0xffff.... range and non-zero) */
bool ctl_is_kptr(unsigned long v);

/*
 * Optional kprobe.
 *
 * register_kprobe / unregister_kprobe / register_kretprobe /
 * unregister_kretprobe used to be **statically linked**: if a vendor kernel did not export any of them
 * (or had no CONFIG_KPROBES), insmod failed with Unknown symbol and all of
 * droid_lkm_pids / droid_lkm_cpu failed to load, taking the file and display layers with them.
 *
 * The four are now function pointers resolved at runtime through the hk engine:
 *   - if unresolved, ctl_probe_register returns -ENOSYS and callers skip that probe on the existing
 *     best-effort basis; the module still loads, only limit/display features degrade;
 *   - no static dependency on kernel kprobe symbols, so the module loads on kernels without kprobes.
 *
 * Resolved lazily on first use (same pattern as ZR_SYM / ctl_anchors_resolve).
 */
int ctl_probe_register(struct kprobe *p);
void ctl_probe_unregister(struct kprobe *p);
int ctl_kretprobe_register(struct kretprobe *rp);
void ctl_kretprobe_unregister(struct kretprobe *rp);

/*
 * Resolve the four anchor symbols. Returns -EOPNOTSUPP if any is missing: callers then skip all
 * hooks and keep only the file layer (fewer features rather than writing memory at wrong offsets).
 */
int __nocfi ctl_anchors_resolve(struct ctl_anchors *a);

/*
 * Count the non-NULL pointers in cgroup_subsys[], i.e. the controllers actually built into the kernel.
 * Returns -1 on failure.
 */
int __nocfi ctl_subsys_count(unsigned long subsys);

/*
 * Full layout probe: resolve anchors -> count controllers -> correct offsets -> two checks.
 *
 * Both checks are required:
 *   1. init_css_set.dfl_cgrp == &cgrp_dfl_root.cgrp
 *   2. init_task.cgroups    == &init_css_set
 * With only the first, a wrong offset on the task_struct side would corrupt memory on the fork path,
 * far from the scene of the cause.
 *
 * Returns 0 when out is usable and both checks passed; otherwise negative and callers must not hook.
 */
int __nocfi ctl_layout_probe(struct ctl_layout *out,
			     const char *warn_tag);

/*
 * Call cb for every thread in cgrp and its descendants (process context only).
 * Returns the number of threads, -ENOSYS if the iterator symbols are missing,
 * or -E2BIG if the subtree was larger than CTL_WALK_MAX and only partly walked.
 */
#define CTL_WALK_MAX 64
int __nocfi ctl_walk_tasks(struct cgroup *cgrp,
			   void (*cb)(struct task_struct *tsk, void *arg),
			   void *arg);

#endif /* DROID_LKM_CGROUPLIMITS_COMMON_H */