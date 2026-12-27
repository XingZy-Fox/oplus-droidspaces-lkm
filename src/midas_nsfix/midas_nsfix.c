// SPDX-License-Identifier: GPL-2.0
/*
 * midas_nsfix - keep the OnePlus oplus_bsp_midas cpufreq accounting hook from
 * dereferencing a NULL task inside a PID namespace
 *
 * Why a tracepoint wrapper and not a kprobe on find_task_by_vpid()
 * ---------------------------------------------------------------
 * The first version of this module put a kprobe on find_task_by_vpid(). It
 * works in normal process context, but not in the failure window we actually
 * hit on OnePlus Ace 6:
 *
 *   - lkm4ctr's shadow hooks install a kretprobe on every replacement
 *     function. The kretprobe trampoline calls kprobe_busy_begin(), which sets
 *     the per-CPU current_kprobe marker for the whole return handler (and
 *     again sets it to the kretprobe around the user handler);
 *   - the timer tick can interrupt that trampoline. The cpufreq accounting
 *     path then calls android_vh_cpufreq_acct_update_power() ->
 *     oplus_bsp_midas -> find_task_by_vpid();
 *   - because current_kprobe is already non-NULL, the kprobe core takes the
 *     reentrant path in kprobe_breakpoint_handler()/reenter_kprobe() and
 *     single-steps the original instruction WITHOUT calling the pre_handler.
 *     The original find_task_by_vpid() runs in the container's fake PID
 *     namespace, returns NULL, and the vendor code dereferences it.
 *
 * The crash is therefore kprobe-independent in practice: a kprobe-based guard
 * is silently skipped exactly when it is needed. This module instead wraps the
 * vendor hook tracepoint itself, using only the exported tracepoint API. The
 * tracepoint iterator calls our wrapper directly, even while a kretprobe
 * trampoline is active.
 *
 * What it does
 * ------------
 * oplus_bsp_midas registers midas_record_task_times() on the normal vendor
 * hook tracepoint android_vh_cpufreq_acct_update_power. At load time we locate
 * that callback in the tracepoint's probe list (the entry whose function lies
 * inside the module named by midas_prefix), unregister it, and register this
 * module's wrapper in its place. The wrapper:
 *
 *   - skips the vendor callback when current or the accounted task p is in a
 *     non-initial PID namespace (the case that used to crash);
 *   - otherwise invokes the original callback with its original data pointer.
 *
 * Host-Android accounting remains unchanged. Container tasks lose the vendor
 * cpufreq statistics until the vendor source fix (guard the returned task and
 * keep the ->comm copy under the same rcu_read_lock()) is present; safety
 * takes precedence over stats here.
 *
 * On module exit the wrapper is removed, the original callbacks are restored,
 * and one tracepoint grace period is observed before the module disappears.
 */

#include <linux/module.h>
#include <linux/kernel.h>
#include <linux/errno.h>
#include <linux/string.h>
#include <linux/version.h>
#include <linux/sched.h>
#include <linux/sched/task.h>
#include <linux/pid.h>
#include <linux/pid_namespace.h>
#include <linux/rculist.h>
#include <linux/rcupdate.h>
#include <linux/tracepoint.h>

#ifndef __nocfi
#define __nocfi
#endif

#define MNSF_NAME_MAX 64
#define MNSF_MAX_ORIG 4

/* Prefix matched against the name of the module that owns the tracepoint callback. */
static char midas_prefix[MNSF_NAME_MAX] = "oplus_bsp_midas";
module_param_string(midas_prefix, midas_prefix, sizeof(midas_prefix), 0444);
MODULE_PARM_DESC(midas_prefix,
		 "Module name prefix whose android_vh_cpufreq_acct_update_power callback is wrapped");

/*
 * Calls skipped because current/p is outside the initial PID namespace.
 * Plain unsigned long written without serialisation; diagnostics only.
 */
static unsigned long mnsf_hits;
module_param(mnsf_hits, ulong, 0444);
MODULE_PARM_DESC(mnsf_hits,
		 "cpufreq callbacks skipped because current/p is in a non-initial PID namespace (approximate)");

/* Set once the layout self-check has passed. Never cleared. */
static bool mnsf_layout_valid;
module_param(mnsf_layout_valid, bool, 0444);
MODULE_PARM_DESC(mnsf_layout_valid, "struct module layout self-check result");

/* 1 = replace the vendor callback (default), 0 = validate only. */
static int mnsf_activate = 1;
module_param(mnsf_activate, int, 0444);
MODULE_PARM_DESC(mnsf_activate,
		 "1 = install the tracepoint wrapper (default), 0 = validate only");

/* 1 once the tracepoint wrapper is installed; 0 in dry-run or after failure. */
static int mnsf_active;
module_param(mnsf_active, int, 0444);
MODULE_PARM_DESC(mnsf_active, "1 = wrapper installed, 0 = not active");

/* Whether a matching callback was found in the tracepoint probe list. */
static bool mnsf_probe_ok;
module_param(mnsf_probe_ok, bool, 0444);
MODULE_PARM_DESC(mnsf_probe_ok, "oplus_bsp_midas callback found on the cpufreq vendor hook");

/* Bound module name, for diagnostics. */
static char mnsf_driver[64] = "(none)";
module_param_string(mnsf_driver, mnsf_driver, sizeof(mnsf_driver), 0444);
MODULE_PARM_DESC(mnsf_driver, "module whose tracepoint callback is wrapped");

/* Kept for compatibility with the old kprobe implementation's parameter set. */
static int mnsf_resolve_left;
module_param(mnsf_resolve_left, int, 0444);
MODULE_PARM_DESC(mnsf_resolve_left, "unused compatibility parameter (always 0)");

extern struct tracepoint __tracepoint_android_vh_cpufreq_acct_update_power;

typedef void (*mnsf_cpufreq_cb_t)(void *__data, u64 cputime,
				  struct task_struct *p, unsigned int state);

struct mnsf_wrap_ctx {
	int count;
	void *orig_func[MNSF_MAX_ORIG];
	void *orig_data[MNSF_MAX_ORIG];
};

static struct mnsf_wrap_ctx mnsf_ctx;
static struct module *mnsf_midas_mod;

static bool mnsf_task_in_container_ns(struct task_struct *tsk)
{
	struct pid_namespace *ns;

	if (!tsk)
		return true;
	ns = task_active_pid_ns(tsk);
	return !ns || ns->level != 0;
}

static __nocfi noinline void mnsf_call_orig(mnsf_cpufreq_cb_t fn, void *data,
					    u64 cputime, struct task_struct *p,
					    unsigned int state)
{
	if (fn)
		fn(data, cputime, p, state);
}

/*
 * Installed on android_vh_cpufreq_acct_update_power. This is a normal
 * tracepoint callback with the exact __data-first prototype expected by the
 * vendor hook, so KCFI stays happy. Do not mark it __nocfi.
 */
static void mnsf_cpufreq_wrapper(void *__data, u64 cputime,
				 struct task_struct *p, unsigned int state)
{
	struct mnsf_wrap_ctx *ctx = __data;
	int count, i;

	if (!ctx || !p)
		return;

	/*
	 * find_task_by_vpid() searches current's active namespace while the
	 * vendor callback passes task_tgid_nr(p), an initial-namespace value.
	 * If either side is in a non-init PID namespace, the lookup cannot be
	 * trusted and may return NULL; skip the vendor callback entirely.
	 */
	if (mnsf_task_in_container_ns(current) ||
	    mnsf_task_in_container_ns(p)) {
		mnsf_hits++;
		return;
	}

	count = READ_ONCE(ctx->count);
	if (count > MNSF_MAX_ORIG)
		count = MNSF_MAX_ORIG;
	for (i = 0; i < count; i++) {
		mnsf_cpufreq_cb_t fn =
			(mnsf_cpufreq_cb_t)READ_ONCE(ctx->orig_func[i]);
		void *data = READ_ONCE(ctx->orig_data[i]);

		mnsf_call_orig(fn, data, cputime, p, state);
	}
}

/*
 * Is within_module() actually reading struct module correctly?
 *
 * The module is built against DDK headers while the device runs the vendor's
 * kernel build; a shifted struct module would make caller classification
 * wrong. Validate against two addresses that belong to this module and a
 * plausible text size before trusting it.
 */
static bool mnsf_layout_ok(void)
{
	unsigned long size;

	if (!within_module((unsigned long)&mnsf_layout_ok, THIS_MODULE))
		return false;
	if (!within_module((unsigned long)&mnsf_layout_valid, THIS_MODULE))
		return false;

#if LINUX_VERSION_CODE >= KERNEL_VERSION(6, 4, 0)
	size = THIS_MODULE->mem[MOD_TEXT].size;
#else
	size = THIS_MODULE->core_layout.size;
#endif
	if (size < 4096 || size > (64UL << 20))
		return false;

	return true;
}

static struct module *mnsf_resolve_midas(void)
{
	struct module *mod, *found = NULL;
	size_t plen = strlen(midas_prefix);

	rcu_read_lock();
	list_for_each_entry_rcu(mod, &THIS_MODULE->list, list) {
		if (strncmp(mod->name, midas_prefix, plen))
			continue;
		if (try_module_get(mod))
			found = mod;
		break;
	}
	rcu_read_unlock();

	return found;
}

/*
 * Find the vendor callback(s) registered on the cpufreq vendor hook. The
 * tracepoint probe list is RCU-protected; copy the matching entries while
 * holding rcu_read_lock() and return the count.
 */
static int mnsf_collect_midas(void)
{
	struct tracepoint_func *pos;
	struct tracepoint_func __rcu *funcs;
	int n = 0;

	memset(&mnsf_ctx, 0, sizeof(mnsf_ctx));

	rcu_read_lock();
	funcs = rcu_dereference_raw(__tracepoint_android_vh_cpufreq_acct_update_power.funcs);
	for (pos = rcu_dereference_raw(funcs); pos && pos->func; pos++) {
		if (!mnsf_midas_mod ||
		    !within_module((unsigned long)pos->func, mnsf_midas_mod))
			continue;
		if (n >= MNSF_MAX_ORIG) {
			rcu_read_unlock();
			return -E2BIG;
		}
		mnsf_ctx.orig_func[n] = pos->func;
		mnsf_ctx.orig_data[n] = pos->data;
		n++;
	}
	rcu_read_unlock();

	mnsf_ctx.count = n;
	return n;
}

static void mnsf_restore_originals(int count)
{
	int i;

	for (i = 0; i < count; i++)
		tracepoint_probe_register(&__tracepoint_android_vh_cpufreq_acct_update_power,
					  mnsf_ctx.orig_func[i],
					  mnsf_ctx.orig_data[i]);
}

static int mnsf_install_wrapper(int count)
{
	int i, ret;

	for (i = 0; i < count; i++) {
		ret = tracepoint_probe_unregister(
			&__tracepoint_android_vh_cpufreq_acct_update_power,
			mnsf_ctx.orig_func[i], mnsf_ctx.orig_data[i]);
		if (ret) {
			pr_err("midas_nsfix: unregister vendor callback %d failed: %d\n",
			       i, ret);
			mnsf_restore_originals(i);
			return ret;
		}
	}

	/*
	 * Make sure no in-flight invocation still runs the vendor callback
	 * while we switch over to the wrapper.
	 */
	tracepoint_synchronize_unregister();

	ret = tracepoint_probe_register(
		&__tracepoint_android_vh_cpufreq_acct_update_power,
		(void *)mnsf_cpufreq_wrapper, &mnsf_ctx);
	if (ret) {
		pr_err("midas_nsfix: register wrapper failed: %d\n", ret);
		mnsf_restore_originals(count);
		tracepoint_synchronize_unregister();
		return ret;
	}

	mnsf_active = 1;
	return 0;
}

static int __init mnsf_init(void)
{
	int count, ret;

	if (!strlen(midas_prefix))
		return -EINVAL;

	if (!mnsf_layout_ok()) {
		pr_err("midas_nsfix: struct module layout check failed; refusing to arm\n");
		return -EINVAL;
	}
	mnsf_layout_valid = true;

	mnsf_midas_mod = mnsf_resolve_midas();
	if (!mnsf_midas_mod) {
		pr_warn("midas_nsfix: '%s*' not loaded, staying inactive\n",
			midas_prefix);
		return 0;
	}
	scnprintf(mnsf_driver, sizeof(mnsf_driver), "%s", mnsf_midas_mod->name);

	count = mnsf_collect_midas();
	if (count < 0) {
		pr_err("midas_nsfix: too many vendor callbacks on the cpufreq hook (%d)\n",
		       count);
		module_put(mnsf_midas_mod);
		mnsf_midas_mod = NULL;
		return count;
	}
	if (!count) {
		pr_warn("midas_nsfix: no callback from %s found on android_vh_cpufreq_acct_update_power; staying inactive\n",
			mnsf_midas_mod->name);
		return 0;
	}
	mnsf_probe_ok = true;

	if (!mnsf_activate) {
		pr_info("midas_nsfix: dry-run: found %d callback(s) from %s, not installed\n",
			count, mnsf_midas_mod->name);
		return 0;
	}

	ret = mnsf_install_wrapper(count);
	if (ret) {
		module_put(mnsf_midas_mod);
		mnsf_midas_mod = NULL;
		return ret;
	}

	pr_info("midas_nsfix: wrapper installed: skipping %s cpufreq callback inside non-initial PID namespaces\n",
		mnsf_midas_mod->name);
	return 0;
}

static void __exit mnsf_exit(void)
{
	if (mnsf_active) {
		tracepoint_probe_unregister(
			&__tracepoint_android_vh_cpufreq_acct_update_power,
			(void *)mnsf_cpufreq_wrapper, &mnsf_ctx);
		tracepoint_synchronize_unregister();
		mnsf_restore_originals(mnsf_ctx.count);
		mnsf_active = 0;
	}

	if (mnsf_midas_mod) {
		module_put(mnsf_midas_mod);
		mnsf_midas_mod = NULL;
	}

	pr_info("midas_nsfix: removed (skipped %lu callback(s))\n", mnsf_hits);
}

module_init(mnsf_init);
module_exit(mnsf_exit);

MODULE_LICENSE("GPL");
MODULE_AUTHOR("XingZy-Fox");
MODULE_DESCRIPTION("Wrap oplus_bsp_midas's cpufreq vendor hook callback and skip it for tasks in non-initial PID namespaces");
MODULE_VERSION("0.2.0");
