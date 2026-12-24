// SPDX-License-Identifier: GPL-2.0-only
/*
 * droid_lkm_cpu: cpu.max emulation (own 6.1 implementation)
 *
 * Goal: make Droidspaces --cpus (CPU quota) actually work on kernels with
 * CONFIG_CFS_BANDWIDTH=n.
 *
 * Consequences of CFS_BANDWIDTH=n:
 *   - the cpu_cfs_quota_us / cpu.max write path does not exist (all of cpu_max_write
 *     is removed by #ifdef)
 *   - throttle_cfs_rq / tg_set_cfs_bandwidth have no body
 *
 * This module replaces CFS's smooth throttling with time-slice throttling:
 *   1. the cpu.max file hangs off the memory subsystem (only memory is available at the v2 root,
 *      same as droid_lkm_pids)
 *   2. write parses "<quota_us> <period_us>" into a per-cgroup xarray
 *   3. a delayed_work samples the cgroup's cpu.stat usage_usec every 100ms
 *   4. usage above quota within the window -> freeze the cgroup's processes (v1 freezer FROZEN)
 *   5. window ends -> reset used and thaw
 *
 * Freezing is "hard" rather than "soft" throttling: frozen processes do not run at all, then resume.
 * Harsher than CFS throttle, but the upper bound is real, not faked.
 *
 * Accounting source: usage_usec in /sys/fs/cgroup/<path>/cpu.stat.
 * The file exists on this device (provided by the vendor kernel's cpu subsystem),
 * read with filp_open + kernel_read (every 100ms, negligible cost).
 *
 * Loading: insmod, no autostart at boot. All probes are best-effort.
 */

#include <linux/module.h>
#include <linux/kernel.h>
#include <linux/kprobes.h>
#include <linux/slab.h>
#include <linux/string.h>
#include <linux/xarray.h>
#include <linux/cgroup.h>
#include <linux/cgroup-defs.h>
#include <linux/kernfs.h>
#include <linux/sched.h>
#include <linux/sched/task.h>
#include <linux/atomic.h>
#include <linux/seq_file.h>
#include <linux/version.h>
#include <linux/workqueue.h>
#include <linux/jiffies.h>
#include <linux/sysctl.h>
#include <linux/namei.h>
#include <linux/fs.h>
#include <linux/file.h>
#include <linux/vmalloc.h>

#include "common.h"
#include "hk.h"

#define TAG "droid_lkm_cpu"
#define cpu_info(fmt, ...)  pr_info("[" TAG "] " fmt, ##__VA_ARGS__)
#define cpu_warn(fmt, ...)  pr_warn("[" TAG "] " fmt, ##__VA_ARGS__)
#define cpu_err(fmt, ...)   pr_err("[" TAG "] " fmt, ##__VA_ARGS__)

/* Sampling period: 10ms. Must be far below the default period (100ms), or the "set baseline" and
 * "reset window" branches would take every tick and the quota check would never run. */
#define CPU_TICK_MS 10

/* per-cgroup state */
struct cpu_priv {
	atomic64_t quota_us;	/* 0=disabled; S64_MAX="max" unlimited */
	atomic64_t period_us;
	atomic64_t used_us;	/* accumulated in this window */
	atomic64_t window_start;/* ktime_to_us */
	atomic64_t window_usage_base; /* accumulated usage at window start (us) */
	atomic64_t frozen;	/* 0/1: currently frozen */
	atomic_t dead;		/* 1=cgroup rmdir'ed, waiting for the tick to reclaim */
};

static DEFINE_XARRAY(cpu_xa);

/*
 * [Safety] entry lifetime.
 *
 * The old code stored bare struct cgroup * in the xarray and destroyed entries with xa_erase + kfree
 * directly in the cgroup_rmdir kprobe. That had three real defects:
 *
 *   1. the pointer dangles after the cgroup is freed; copy_from_kernel_nofault only stops unmapped memory,
 *      not "slab reused the memory, reads garbage but non-NULL", so the wild pointer was still used as a
 *      struct cgroup: the source of the earlier css_task_iter_advance_css_set NULL pointer
 *      panic.
 *   2. xa_erase/kfree in kprobe context raced with the tick traversal -> use after free.
 *   3. cpu_find() returned p with no reference count, so kfree in tick raced readers and writers.
 *
 * Now:
 *   - creating an entry pins the cgroup with percpu_ref_get(&cgrp->self.refcnt)
 *     (equivalent to the kernel's cgroup_get()), so the cgroup memory stays valid for the entry's
 *     whole life and the wild pointer problem is gone at the root.
 *   - readers use rcu_read_lock(); the freer does xa_erase, then synchronize_rcu(),
 *     then kfree, so no reader still holds p.
 *   - the kprobe only sets the dead flag (no sleeping, no freeing); reclaim happens in the tick workqueue.
 *   - every add/remove of cpu_priv holds cpu_lock.
 */
static DEFINE_MUTEX(cpu_lock);

/* Equivalent to the kernel's cgroup_get(): it is static inline, so modules cannot get the symbol */
static void ctl_cgroup_get(struct cgroup *cgrp)
{
	if (!(READ_ONCE(cgrp->self.flags) & CSS_NO_REF))
		percpu_ref_get(&cgrp->self.refcnt);
}

static void ctl_cgroup_put(struct cgroup *cgrp)
{
	if (!(READ_ONCE(cgrp->self.flags) & CSS_NO_REF))
		percpu_ref_put(&cgrp->self.refcnt);
}

/* The index is already removed; must be called in sleepable context (synchronize_rcu sleeps) */
static void __nocfi cpu_sig_cgroup(struct cgroup *cgrp, int sig);

static void cpu_free_entry(unsigned long idx, struct cpu_priv *p)
{
	struct cgroup *cgrp = (struct cgroup *)idx;

	/*
	 * Throttled (stopped) processes must be resumed before the entry disappears: after the tick removes it or the
	 * module unloads nobody sends them SIGCONT, and they would stay in T state forever.
	 */
	if (atomic64_read(&p->frozen)) {
		atomic64_set(&p->frozen, 0);
		cpu_sig_cgroup(cgrp, SIGCONT);
	}
	ctl_cgroup_put(cgrp);
	synchronize_rcu();
	kfree(p);
}

/* For readers: the returned p may only be dereferenced inside an RCU critical section */
static struct cpu_priv *cpu_find(struct cgroup *cgrp)
{
	return xa_load(&cpu_xa, (unsigned long)cgrp);
}

/* ---------------------------------------------------------- cpu.max --- */

static u64 cpu_max_read_u64(struct cgroup_subsys_state *css,
			    struct cftype *cft)
{
	struct cgroup *cgrp = css->cgroup;
	struct cpu_priv *p;
	u64 v = 0;

	rcu_read_lock();
	p = cpu_find(cgrp);
	if (p)
		v = (u64)atomic64_read(&p->quota_us);
	rcu_read_unlock();
	return v;
}

static ssize_t cpu_max_write(struct kernfs_open_file *of, char *buf,
			     size_t nbytes, loff_t off)
{
	struct cgroup *cgrp = of->kn->parent->priv;
	char tmp[64];
	size_t i = 0, j = 0;
	s64 quota, period = 100000;
	struct cpu_priv *p;
	char *end;

	/* copy the (not null terminated) write buffer */
	while (i < nbytes && j < sizeof(tmp) - 1 && buf[i] != '\n')
		tmp[j++] = buf[i++];
	tmp[j] = '\0';
	while (j > 0 && (tmp[j - 1] == ' ' || tmp[j - 1] == '\t'))
		tmp[--j] = '\0';

	if (strcmp(tmp, "max") == 0) {
		quota = S64_MAX;
	} else {
		long q = simple_strtol(tmp, &end, 10);

		if (end == tmp)
			return -EINVAL;
		quota = (s64)q;
		/* optional " <period>" */
		while (*end == ' ' || *end == '\t')
			end++;
		if (*end != '\0') {
			long pr = simple_strtol(end, &end, 10);

			if (*end != '\0')
				return -EINVAL;
			if (pr > 0)
				period = (s64)pr;
		}
		if (quota < 0)
			quota = 0;
	}

	/*
	 * Holds cpu_lock throughout: creating an entry takes a cgroup reference, and create/update must be serialised
	 * with the tick's reclaim. Writing cpu.max is rare, so contention is negligible.
	 */
	mutex_lock(&cpu_lock);
	p = cpu_find(cgrp);
	if (!p) {
		p = kzalloc(sizeof(*p), GFP_KERNEL);
		if (!p) {
			mutex_unlock(&cpu_lock);
			return -ENOMEM;
		}
		atomic64_set(&p->quota_us, 0);
		atomic64_set(&p->period_us, 100000);
		atomic64_set(&p->used_us, 0);
		atomic64_set(&p->window_start, 0);
		atomic64_set(&p->window_usage_base, 0);
		atomic64_set(&p->frozen, 0);
		atomic_set(&p->dead, 0);
		/*
		 * Pin the cgroup first: it is not freed while the entry lives, so the struct cgroup *
		 * seen by tick is always valid. While writing a cftype the caller holds a live reference to
		 * that cgroup, so taking a reference now is safe.
		 */
		ctl_cgroup_get(cgrp);
		{
			struct cpu_priv *old =
				xa_store(&cpu_xa, (unsigned long)cgrp, p,
					 GFP_KERNEL);
			if (xa_is_err(old)) {
				int err = xa_err(old);

				ctl_cgroup_put(cgrp);
				kfree(p);
				mutex_unlock(&cpu_lock);
				return err;
			}
			if (old) {
				/* someone else created it first: drop our extra reference */
				ctl_cgroup_put(cgrp);
				kfree(p);
				p = old;
			}
		}
	}
	atomic64_set(&p->quota_us, quota);
	atomic64_set(&p->period_us, period > 0 ? period : 100000);
	atomic64_set(&p->used_us, 0);
	atomic64_set(&p->window_start, ktime_to_us(ktime_get()));
	atomic64_set(&p->window_usage_base, 0);
	atomic64_set(&p->frozen, 0);
	atomic_set(&p->dead, 0);
	mutex_unlock(&cpu_lock);
	cpu_info("cpu.max=%lld/%lld on cgroup %px\n",
		 (long long)quota, (long long)period, cgrp);
	return (ssize_t)nbytes;
}

static int cpu_max_show(struct seq_file *sf, void *v)
{
	struct cgroup_subsys_state *css = seq_css(sf);
	struct cpu_priv *p;
	u64 quota = 0, period = 100000;

	rcu_read_lock();
	p = cpu_find(css->cgroup);
	if (p) {
		quota = atomic64_read(&p->quota_us);
		period = atomic64_read(&p->period_us);
	}
	rcu_read_unlock();

	if (quota == S64_MAX)
		seq_puts(sf, "max\n");
	else
		seq_printf(sf, "%llu %llu\n", quota, period);
	return 0;
}

static struct cftype cpu_max_files[] = {
	{
		.name = "cpu.max",
		.flags = CFTYPE_NO_PREFIX | CFTYPE_NOT_ON_ROOT,
		.read_u64 = cpu_max_read_u64,
		.write = cpu_max_write,
	},
	{
		.name = "cpu.limit.stats",
		.flags = CFTYPE_NO_PREFIX | CFTYPE_NOT_ON_ROOT,
		.seq_show = cpu_max_show,
	},
	{},
};

/* ---------------------------------------------------------- freeze action ---
 *
 * SIGSTOP/SIGCONT rather than the v1 freezer:
 *   - no need to move processes into another cgroup hierarchy (v1 freezer is separate)
 *   - a SIGSTOPped process is in T state and cpu.stat usage stops growing, which is the throttling effect
 *   - SIGCONT resumes it
 * css_task_iter / send_sig_info are resolved through kallsyms (neither is exported).
 */

static void (*p_css_task_iter_start)(struct cgroup_subsys_state *css,
				     unsigned int flags,
				     struct css_task_iter *it);
static struct task_struct *(*p_css_task_iter_next)(struct css_task_iter *it);
static void (*p_css_task_iter_end)(struct css_task_iter *it);
static int (*p_send_sig_info)(int sig, struct kernel_siginfo *info,
			      struct task_struct *p);
/*
 * [5.10] cgroup_rm_cftypes exists in 5.10 but is **not exported** (EXPORT_SYMBOL_GPL
 * came in 6.1). Linking directly makes insmod report
 *   Unknown symbol cgroup_rm_cftypes
 * and the whole module fails to load. Resolve at runtime; if unresolved **do not install** the CFTYPE, or it cannot be
 * removed on unload and the cgroup subsystem keeps a dangling pointer into the unloaded module (UAF).
 */
static int (*p_cgroup_rm_cftypes)(struct cftype *cfts);
/* [TRIM] not exported by some vendor kernels such as 6.12; no cftype if unresolved */
static int (*p_cgroup_add_dfl_cftypes)(struct cgroup_subsys *ss,
					struct cftype *cfts);

static void (*p_rstat_flush_hold)(struct cgroup *cgrp);
static unsigned long long (*p_task_sched_runtime)(struct task_struct *p);
static void (*p_rstat_flush_release)(void);

/*
 * [TRIM] kern_path / path_put
 *
 * Vendor kernels often enable CONFIG_TRIM_UNUSED_KSYMS, keeping only exports used by in-tree modules.
 * These two names look "available everywhere" but can be missing from the export table on trimmed kernels,
 * and linking directly makes all of droid_lkm_cpu fail to load:
 *
 *   droid_lkm_cpu: Unknown symbol path_put (err -2)
 *   droid_lkm_cpu: Unknown symbol kern_path (err -2)
 *
 * Measured: Meizu 21 Pro / Flyme 12.7.0.0A / 6.1.25-android14-11 (issue #2).
 *
 * Their only use is checking whether the sched_cfs_bandwidth_slice_us sysctl already exists,
 * so resolve at runtime: if unresolved, skip the existence check and register directly.
 */
static int (*p_kern_path)(const char *name, unsigned int flags,
			  struct path *path);
static void (*p_path_put)(const struct path *path);

/*
 * Resolve a kernel symbol, with two protections:
 *
 *   1. hk_resolve takes the function path (consumer callback -> kallsyms walk -> kprobe),
 *      hk_resolve_data the data path (no trampoline following; a data object's first word may look like a branch).
 *
 *   2. If the result lies inside this module, we got our own same-name shim,
 *      not the kernel function. Calling it would call ourselves, so treat it as "unresolved".
 *      When the kernel lacks a symbol, the kallsyms lookup walks the module list and finds the shim,
 *      so this is a path that really happens, not defensive code.
 */
static void *cpu_ksym(const char *name)
{
	unsigned long addr;

	addr = hk_resolve(name);
	if (!addr)
		addr = hk_resolve_data(name);
	if (addr && within_module(addr, THIS_MODULE))
		return NULL;
	return (void *)addr;
}
static unsigned long ctl_bstat_off;
static unsigned long ctl_kn_priv_off;


/*
 * cgroup pointer validity check.
 *
 * Without it: panic (measured: NULL dereference at `css_task_iter_advance_css_set+0x28`,
 * address 0x318). The xarray held a bare cgroup pointer; after a container restart
 * the old cgroup was rmdir'ed and freed while the entry remained; tick then used the freed memory as a
 * struct cgroup.
 *
 * Two lines of defence:
 *   1. the cgroup_rmdir kprobe removes the matching entry on deletion (active reclaim)
 *   2. before traversal, probe the cgroup's kn field with copy_from_kernel_nofault;
 *      skip and clean up if unreadable (against leftovers and races)
 */
static bool ctl_cgrp_alive(struct cgroup *cgrp)
{
	unsigned long kn = 0;

	if (!cgrp)
		return false;
	/* cgrp->kn is a commonly used field after the first pointer; read it nofault to avoid
	 * crashing here again on freed memory */
	if (!ctl_read_ptr((unsigned long)cgrp + offsetof(struct cgroup, kn),
			  &kn))
		return false;
	/* a live cgroup always has a kernfs node */
	return kn != 0;
}

static void cpu_resolve_syms(void)
{
	p_css_task_iter_start =
		cpu_ksym("css_task_iter_start");
	p_css_task_iter_next =
		cpu_ksym("css_task_iter_next");
	p_css_task_iter_end =
		cpu_ksym("css_task_iter_end");
	p_send_sig_info =
		cpu_ksym("send_sig_info");
	p_rstat_flush_hold =
		cpu_ksym("cgroup_rstat_flush_hold");
	p_rstat_flush_release =
		cpu_ksym("cgroup_rstat_flush_release");
	p_task_sched_runtime =
		cpu_ksym("task_sched_runtime");
	/* not exported on 5.10; no cftype if unresolved (see the comment at the declaration) */
	p_cgroup_rm_cftypes =
		cpu_ksym("cgroup_rm_cftypes");
	p_cgroup_add_dfl_cftypes =
		cpu_ksym("cgroup_add_dfl_cftypes");
	/* [TRIM] may be absent on trimmed kernels; skip the sysctl existence check if unresolved */
	p_kern_path = cpu_ksym("kern_path");
	p_path_put  = cpu_ksym("path_put");
}

/*
 * Offset of struct cgroup.bstat: the compile-time offsetof follows the module's own headers,
 * and is wrong if the running kernel differs in CONFIG_SCHED_CORE / CGROUP_SUBSYS_COUNT.
 * Check the layout with init_css_set (as droid_lkm_pids does):
 *   css_set starts with subsys[CGROUP_SUBSYS_COUNT]; count the real length of cgroup_subsys[],
 *   correct the dfl_cgrp offset and check init_css_set.dfl_cgrp.
 * bstat is in the tail of cgroup; e_csets[CGROUP_SUBSYS_COUNT] and the
 * rstat fields before it depend on SUBSYS_COUNT too, so correct it the same way.
 */
static void __nocfi cpu_layout_init(void)
{
	struct ctl_layout lay;
	int ret;

	/*
	 * Use the shared layer. There used to be only one check here (css_set.dfl_cgrp), without the
	 * task_struct.cgroups one; the shared layer does both, so the cpu side
	 * gets the stronger checking too.
	 */
	ret = ctl_layout_probe(&lay, "droid_lkm_cpu");
	if (ret) {
		cpu_warn("layout probe failed (%d)\n", ret);
		return;
	}

	/*
	 * bstat correction: cgroup's e_csets[CGROUP_SUBSYS_COUNT] precedes bstat,
	 * so correct by the SUBSYS_COUNT difference * 8 (pointer array).
	 */
	ctl_bstat_off = offsetof(struct cgroup, bstat) +
			(unsigned long)lay.delta_bytes;
	ctl_kn_priv_off = lay.kn_priv_off;

	cpu_info("layout ok: controllers=%d bstat_off=%lu\n",
		 lay.controllers, ctl_bstat_off);
	cpu_info("syms: flush_hold=%px flush_release=%px\n",
		 p_rstat_flush_hold, p_rstat_flush_release);
}

static void __nocfi cpu_sig_cgroup(struct cgroup *cgrp, int sig)
{
	struct cgroup_subsys_state *css = NULL;
	struct css_task_iter it;
	struct task_struct *tsk;
	struct kernel_siginfo info;

	if (!p_css_task_iter_start || !p_css_task_iter_next ||
	    !p_css_task_iter_end || !p_send_sig_info)
		return;

	/* iterate using the cgroup's own css (root css) */
	css = &cgrp->self;
	memset(&it, 0, sizeof(it));
	p_css_task_iter_start(css, 0, &it);
	while ((tsk = p_css_task_iter_next(&it))) {
		memset(&info, 0, sizeof(info));
		info.si_signo = sig;
		info.si_code = SI_KERNEL;
		p_send_sig_info(sig, &info, tsk);
	}
	p_css_task_iter_end(&it);
}

/*
 * Read the cgroup's cpu.stat usage_usec.
 * Path: /sys/fs/cgroup/<kn path>/cpu.stat
 * Built from the kernfs path: kernfs_path gives the full path of of->kn.
 */
static bool cpu_debug;

module_param_named(debug, cpu_debug, bool, 0444);
MODULE_PARM_DESC(debug, "log sampling state once per second");

/*
 * Read the cgroup's accumulated CPU time (ns -> us).
 * Not through vfs (two lessons: SELinux EACCES and a panic in hrtimer context);
 * read the kernel's internal aggregate field directly:
 *   cgroup_rstat_flush_hold(cgrp) flushes the aggregate
 *   then read cgrp->bstat.cputime.sum_exec_runtime
 *   cgroup_rstat_flush_release(cgrp)
 */
static u64 __nocfi cpu_read_usage(struct cgroup *cgrp)
{
	struct cgroup_subsys_state *css;
	struct css_task_iter it;
	struct task_struct *tsk;
	unsigned long long total = 0;
	int n = 0;

	if (!p_css_task_iter_start || !p_css_task_iter_next ||
	    !p_css_task_iter_end || !p_task_sched_runtime)
		return 0;

	/* Processes actually live in child cgroups such as ds-enter; css_task_iter only walks this
	 * cgroup's css_set, so recurse over children and sum the whole subtree */
	{
		struct cgroup *kids[64];
		int nkids = 0, ki = 0;
		struct cgroup_subsys_state *csss[64];
		struct cgroup *cur = cgrp;

		csss[0] = &cur->self;
		kids[0] = cur;
		nkids = 1;

		while (ki < nkids && ki < 64) {
			struct cgroup *c = kids[ki++];
			struct cgroup_subsys_state *csc = &c->self;

			p_css_task_iter_start(csc, CSS_TASK_ITER_PROCS, &it);
			while ((tsk = p_css_task_iter_next(&it))) {
				unsigned long long rt = p_task_sched_runtime(tsk);

				total += rt;
				n++;
				if (cpu_debug && n <= 2) {
					static unsigned long last_rt;
					if (time_after(jiffies, last_rt + 3 * HZ)) {
						last_rt = jiffies;
						pr_info("[droid_lkm_cpu] task %s pid=%d rt=%llu\n",
							tsk->comm, tsk->pid, rt);
					}
				}
				if (n > 4096)
					break;
			}
			p_css_task_iter_end(&it);

			/* collect child cgroups (BFS, avoiding excessive depth) */
			{
				struct cgroup *child;
				struct cgroup_subsys_state *cc;

				rcu_read_lock();
				list_for_each_entry(cc, &c->self.children,
						    sibling) {
					if (nkids >= 64)
						break;
					child = cc->cgroup;
					/* dereferenced after leaving the RCU read section, so take a reference first */
					ctl_cgroup_get(child);
					kids[nkids++] = child;
				}
				rcu_read_unlock();
			}
			if (n > 4096) {
				/* early exit: child cgroups not yet processed must be put too */
				while (ki < nkids)
					ctl_cgroup_put(kids[ki++]);
				break;
			}
			if (c != cur)
				ctl_cgroup_put(c);
		}
		(void)csss;
		if (cpu_debug) {
			static unsigned long last_nk;
			if (time_after(jiffies, last_nk + 3 * HZ)) {
				last_nk = jiffies;
				pr_info("[droid_lkm_cpu] cgrp=%px subtree: kids=%d tasks=%d total=%llu\n",
					cgrp, nkids, n, total);
			}
		}
	}

	if (cpu_debug && n == 0) {
		static unsigned long last_empty;
		if (time_after(jiffies, last_empty + 3 * HZ)) {
			last_empty = jiffies;
			pr_info("[droid_lkm_cpu] cgrp=%px has no tasks\n",
				cgrp);
		}
	}
	return (u64)(total / 1000);
}

/* ---------------------------------------------------------- sampling loop ---
 *
 * Note: sampling must not run in hrtimer interrupt context. filp_open/kernel_read go through the full
 * vfs path (path_openat -> locks, sleeping, user address access); calling them in interrupt context
 * causes do_mem_abort and a kernel panic (measured here: cpu_tick+0x238 filp_open
 * -> die_kernel_fault). delayed_work runs the sampling in process context.
 */

static struct delayed_work cpu_tick_work;
static bool cpu_tick_running;

static void __nocfi cpu_tick(struct work_struct *w)
{
	struct cpu_priv *p;
	unsigned long idx;
	u64 now = ktime_to_us(ktime_get());

	if (cpu_debug) {
		static unsigned long last_count;
		int cnt = 0;

		xa_for_each(&cpu_xa, idx, p) {
			cnt++;
			if (time_after(jiffies, last_count + 5 * HZ)) {
				pr_info("[droid_lkm_cpu] entry[%d] cgrp=%px quota=%lld\n",
					cnt, (void *)idx,
					(long long)atomic64_read(&p->quota_us));
			}
		}
		if (time_after(jiffies, last_count + 5 * HZ)) {
			last_count = jiffies;
			pr_info("[droid_lkm_cpu] xarray entries=%d\n", cnt);
		}
	}

	xa_for_each(&cpu_xa, idx, p) {
		u64 quota = atomic64_read(&p->quota_us);
		u64 period = atomic64_read(&p->period_us);
		u64 wstart;
		struct cgroup *cgrp = (struct cgroup *)idx;

		if (quota <= 0 || quota == S64_MAX)
			continue;

		/* rmdir'ed (set by kprobe) or no longer usable: remove the entry and reclaim.
		 * This is workqueue context, so synchronize_rcu() is allowed. */
		if (atomic_read(&p->dead) || !ctl_cgrp_alive(cgrp)) {
			bool removed = false;

			mutex_lock(&cpu_lock);
			/*
			 * The condition outside the lock is only a filter. Between reading "remove" and taking the lock,
			 * a writer of cpu.max (cpu_max_write holds cpu_lock throughout)
			 * may re-activate the same entry, reusing the same pointer
			 * (on a cpu_find hit creation is skipped and only dead is reset), so
			 * xa_load==p does not catch the reuse. Re-check the condition under the lock
			 * before acting, or a live entry with a fresh quota is removed.
			 */
			if (xa_load(&cpu_xa, idx) == p &&
			    (atomic_read(&p->dead) ||
			     !ctl_cgrp_alive(cgrp))) {
				xa_erase(&cpu_xa, idx);
				removed = true;
			}
			mutex_unlock(&cpu_lock);
			if (cpu_debug)
				pr_info("[droid_lkm_cpu] drop cgrp=%px removed=%d\n",
					cgrp, (int)removed);
			/* if someone else removed the index, the remover releases that reference */
			if (removed)
				cpu_free_entry(idx, p);
			continue;
		}

		{
			u64 total = cpu_read_usage(cgrp);
			u64 wbase = atomic64_read(&p->window_usage_base);
			u64 wused;

			if (cpu_debug && !total) {
				static unsigned long last_zero;
				if (time_after(jiffies, last_zero + 3 * HZ)) {
					last_zero = jiffies;
					pr_info("[droid_lkm_cpu] cgrp=%px total=0 (read fail?)\n",
						cgrp);
				}
			}

			if (!wbase) {
				/* first sample: use the current total as the baseline */
				atomic64_set(&p->window_usage_base, total);
				atomic64_set(&p->window_start, now);
				continue;
			}

			wstart = atomic64_read(&p->window_start);
			if (wstart && now - wstart >= period) {
				/* window ended: reset the baseline and thaw */
				atomic64_set(&p->window_usage_base, total);
				atomic64_set(&p->window_start, now);
				atomic64_set(&p->used_us, 0);
				if (atomic64_read(&p->frozen)) {
					atomic64_set(&p->frozen, 0);
					cpu_info("cgroup %px window reset, "
						 "SIGCONT\n", cgrp);
					cpu_sig_cgroup(cgrp, SIGCONT);
				}
				continue;
			}

			wused = total >= wbase ? total - wbase : 0;
			atomic64_set(&p->used_us, wused);

			if (cpu_debug) {
				/* rate-limited printing per cgroup */
				static unsigned long last_dbg[8];
				static unsigned long dbg_cg[8];
				unsigned long cgv = (unsigned long)cgrp;
				int slot = -1, k;

				for (k = 0; k < 8; k++) {
					if (dbg_cg[k] == cgv) {
						slot = k;
						break;
					}
					if (dbg_cg[k] == 0 && slot < 0)
						slot = k;
				}
				if (slot >= 0) {
					dbg_cg[slot] = cgv;
					if (time_after(jiffies, last_dbg[slot] + HZ)) {
						last_dbg[slot] = jiffies;
						pr_info("[droid_lkm_cpu] dbg cgrp=%px window_used=%llu quota=%llu frozen=%lld\n",
							cgrp, (unsigned long long)wused,
							(unsigned long long)quota,
							(long long)atomic64_read(&p->frozen));
					}
				}
			}
			if (wused >= quota && !atomic64_read(&p->frozen)) {
				atomic64_set(&p->frozen, 1);
				cpu_warn("cgroup %px over quota (%llu >= %llu), "
					 "SIGSTOP\n", cgrp, wused, quota);
				cpu_sig_cgroup(cgrp, SIGSTOP);
			}
		}
	}

	schedule_delayed_work(&cpu_tick_work,
			      msecs_to_jiffies(CPU_TICK_MS));
}

/* ------------------------------------------------- cgroup_rmdir cleanup --- */

static struct kprobe ctl_rmdir_probe;
static bool ctl_rmdir_live;

/*
 * A container restart rmdirs the old cgroup while the xarray holds a bare pointer. Removing the entry
 * at deletion time is the first line of defence against the panic (the second is the
 * ctl_cgrp_alive check in tick).
 */
static int __nocfi ctl_rmdir_pre(struct kprobe *p, struct pt_regs *regs)
{
	struct kernfs_node *kn = (struct kernfs_node *)regs->regs[0];
	unsigned long v;
	struct cpu_priv *cp;

	if (!kn)
		return 0;
	if (!ctl_read_ptr((unsigned long)kn + ctl_kn_priv_off, &v))
		return 0;

	/*
	 * [Safety] no xa_erase/kfree in kprobe context:
	 *   - it would race with the tick traversal, causing use after free;
	 *   - after kfree the pointer held by tick is wild.
	 * Only set the dead flag here (atomic, no sleeping); real reclaim is left to the tick
	 * workqueue, where removing the entry, dropping the reference and synchronize_rcu are safe.
	 */
	rcu_read_lock();
	cp = xa_load(&cpu_xa, v);
	if (cp) {
		atomic_set(&cp->dead, 1);
		if (cpu_debug)
			pr_info("[droid_lkm_cpu] rmdir cgrp=%lx marked dead\n", v);
	}
	rcu_read_unlock();
	return 0;
}

static void cpu_install_rmdir_probe(void)
{
	int ret;

	ctl_kn_priv_off = offsetof(struct kernfs_node, priv);
	ctl_rmdir_probe.symbol_name = "cgroup_rmdir";
	ctl_rmdir_probe.pre_handler = ctl_rmdir_pre;
	ret = ctl_probe_register(&ctl_rmdir_probe);
	if (ret) {
		cpu_warn("cgroup_rmdir probe failed: %d "
			 "(dead-entry check stays as the only guard)\n", ret);
		return;
	}
	ctl_rmdir_live = true;
	cpu_info("probed cgroup_rmdir\n");
}

/* ---------------------------------------------------------- init/exit -- */

static struct cgroup_subsys *memory_ss;
static bool cpu_files_live;

/* --------------------------------------------------- sched sysctl stand-in ---
 *
 * Droidspaces considers CPU limit available when:
 *
 *   access("/proc/sys/kernel/sched_cfs_bandwidth_slice_us", F_OK) == 0 &&
 *       ds_cgroup_has_controller("cpu")
 *
 * The display layer satisfies the second (adds "cpu" to cgroup.controllers), but not the first:
 * this sysctl is registered under CONFIG_CFS_BANDWIDTH; with config=n the kernel
 * never creates the file, so access() returns ENOENT and --cpus is skipped.
 *
 * The kernel defines it in the sched_fair_sysctl table in kernel/sched/fair.c:
 *
 *     .procname     = "sched_cfs_bandwidth_slice_us",
 *     .data         = &sysctl_sched_cfs_bandwidth_slice,   // default 5000
 *     .maxlen       = sizeof(unsigned int),
 *     .mode         = 0644,
 *     .proc_handler = proc_dointvec_minmax,
 *     .extra1       = SYSCTL_ONE,
 *
 * register_sysctl() is EXPORT_SYMBOL, so the module can register a real table of the same name:
 * the path then really exists, readable and writable, instead of faking stat to fool access().
 *
 * The device has CONFIG_RANDSTRUCT_NONE=y, so the struct ctl_table layout is reliable
 * and can be statically initialised. Under RANDSTRUCT_FULL misplaced fields would be
 * read, so register only after verifying the layout at runtime (see cpu_sysctl_register).
 */
static unsigned int cpu_cfs_slice_us = 5000;

static struct ctl_table cpu_sched_sysctls[] = {
	{
		.procname	= "sched_cfs_bandwidth_slice_us",
		.data		= &cpu_cfs_slice_us,
		.maxlen		= sizeof(unsigned int),
		.mode		= 0644,
		.proc_handler	= proc_dointvec_minmax,
		.extra1		= SYSCTL_ONE,
	},
	{}
};

static struct ctl_table_header *cpu_sysctl_hdr;

/*
 * __nocfi is required, not a precaution: this function calls indirectly through p_kern_path/p_path_put,
 * and a CONFIG_CFI_CLANG=y kernel checks every indirect call site and panics if the target's
 * type signature does not match. Resolved kernel function pointers have no kCFI type registration,
 * so every function that "calls a resolved pointer" must be __nocfi; in this file
 * cpu_sig_cgroup / cpu_read_usage / cpu_layout_init / cpu_tick are marked,
 * and these two had been missed.
 *
 * Reference: issue #12 of Dere3046/_patchHarmony, where exactly this kind of indirect call
 * panicked an MT6989 + CFI_CLANG kernel.
 */
static void __nocfi cpu_sysctl_register(void)
{
	struct path p;

	if (cpu_sysctl_hdr)
		return;
	/* Add only the missing item; do not duplicate one the kernel registered itself.
	 * [TRIM] kern_path/path_put may be unresolvable on trimmed kernels: skip the existence check
	 * and register. Worst case the kernel already had it and there is a duplicate entry, harmless;
	 * linking directly would cost the whole module, so skipping clearly wins. */
	if (p_kern_path && p_path_put) {
		if (p_kern_path("/proc/sys/kernel/sched_cfs_bandwidth_slice_us",
				LOOKUP_FOLLOW, &p) == 0) {
			p_path_put(&p);
			cpu_info("sched_cfs_bandwidth_slice_us already present\n");
			return;
		}
	} else {
		cpu_warn("kern_path/path_put 未解析到，跳过 sysctl 存在性检查\n");
	}
	cpu_sysctl_hdr = register_sysctl("kernel", cpu_sched_sysctls);
	if (IS_ERR_OR_NULL(cpu_sysctl_hdr)) {
		cpu_warn("register_sysctl failed: %ld\n",
			 cpu_sysctl_hdr ? PTR_ERR(cpu_sysctl_hdr) : -ENOMEM);
		cpu_sysctl_hdr = NULL;
		return;
	}
	cpu_info("registered sched_cfs_bandwidth_slice_us\n");
}

#ifdef DROID_COMPONENT_BUILD
int __nocfi droid_cpu_component_init(void)
#else
static int __init __nocfi droid_lkm_cpu_init(void)
#endif
{
	unsigned long mem_ss_addr;
	int ret;

	mem_ss_addr = hk_resolve_data("memory_cgrp_subsys");
	if (!mem_ss_addr) {
		cpu_err("memory_cgrp_subsys not found\n");
		return -ENODEV;
	}
	memory_ss = (struct cgroup_subsys *)mem_ss_addr;

	cpu_resolve_syms();
	cpu_layout_init();

	if (!p_cgroup_rm_cftypes || !p_cgroup_add_dfl_cftypes) {
		cpu_warn("cgroup_rm_cftypes/cgroup_add_dfl_cftypes unresolved; skipping cftypes\n"
			 "  (installing them without a working rm would leave a dangling cftype on unload)\n");
	} else {
		ret = p_cgroup_add_dfl_cftypes(memory_ss, cpu_max_files);
		if (ret)
			cpu_err("cgroup_add_dfl_cftypes failed: %d\n", ret);
		else
			cpu_files_live = true;
	}

	cpu_install_rmdir_probe();
	cpu_sysctl_register();

	INIT_DELAYED_WORK(&cpu_tick_work, cpu_tick);
	schedule_delayed_work(&cpu_tick_work, msecs_to_jiffies(CPU_TICK_MS));
	cpu_tick_running = true;

	cpu_info("cpu.max emulation active (files=%d)\n", cpu_files_live);
	return 0;
}

/* As in cpu_sysctl_register: p_cgroup_rm_cftypes is a resolved pointer,
 * the indirect call must bypass the CFI check or unloading panics. */
#ifdef DROID_COMPONENT_BUILD
void __nocfi droid_cpu_component_exit(void)
#else
static void __exit __nocfi droid_lkm_cpu_exit(void)
#endif
{
	struct cpu_priv *p;
	unsigned long idx;

	if (cpu_tick_running) {
		cancel_delayed_work_sync(&cpu_tick_work);
		cpu_tick_running = false;
	}
	if (ctl_rmdir_live)
		ctl_probe_unregister(&ctl_rmdir_probe);
	if (cpu_sysctl_hdr) {
		unregister_sysctl_table(cpu_sysctl_hdr);
		cpu_sysctl_hdr = NULL;
	}
	if (cpu_files_live)
		p_cgroup_rm_cftypes(cpu_max_files);

	/* Remove and free one by one: drop the cgroup reference we hold first,
	 * or the cgroup is never reclaimed (memory leak). */
	{
		struct cpu_priv *victim;

		xa_for_each(&cpu_xa, idx, p) {
			mutex_lock(&cpu_lock);
			victim = xa_erase(&cpu_xa, idx);
			mutex_unlock(&cpu_lock);
			if (victim)
				cpu_free_entry(idx, victim);
		}
	}
	xa_destroy(&cpu_xa);
	cpu_info("unloaded\n");
}

#ifndef DROID_COMPONENT_BUILD
module_init(droid_lkm_cpu_init);
module_exit(droid_lkm_cpu_exit);

MODULE_LICENSE("GPL");
MODULE_DESCRIPTION("emulated cpu.max for a kernel built without CONFIG_CFS_BANDWIDTH");
MODULE_AUTHOR("misaka5202");
#endif
