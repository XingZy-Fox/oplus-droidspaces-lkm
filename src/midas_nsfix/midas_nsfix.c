// SPDX-License-Identifier: GPL-2.0
/*
 * midas_nsfix - keep the OnePlus oplus_bsp_midas cpufreq accounting hook from
 * dereferencing a NULL task inside a PID namespace
 *
 * Problem
 * -------
 * The OnePlus vendor module oplus_bsp_midas registers its
 * midas_record_task_times() callback on the android_vh_cpufreq_acct_update_power
 * vendor hook. The hook runs from the scheduler/cpufreq accounting path, i.e.
 * from the timer tick, and when a process is not yet in its table the v1_gki
 * and v2 sources do, roughly:
 *
 *     midas_...entrys[i].id[ID_PID]  = task_pid_nr(p);
 *     midas_...entrys[i].id[ID_TGID] = task_tgid_nr(p);
 *     rcu_read_lock();
 *     task = find_task_by_vpid(midas_...entrys[i].id[ID_TGID]);
 *     rcu_read_unlock();
 *     strncpy(midas_...entrys[i].tgid_name, task->comm, TASK_COMM_LEN);
 *
 * task_tgid_nr(p) is always the value in the initial PID namespace, while
 * find_task_by_vpid() resolves the number through task_active_pid_ns(current).
 * When the tick accounts a Droidspaces container process, current lives in a
 * non-initial PID namespace and the two disagree: the lookup returns NULL and
 * the vendor code dereferences it, panicking the kernel. Android's own
 * processes are unaffected because for them both values name the same task.
 *
 * Fix
 * ---
 * A kprobe on find_task_by_vpid(). When the return address lies inside a module
 * whose name starts with oplus_bsp_midas, the call is redirected to a
 * replacement that returns current->group_leader.
 *
 * The cpufreq accounting hook runs for the task being accounted by the tick,
 * which is current, and the vendor passes task_tgid_nr(p). That value denotes
 * the group leader of current; current->group_leader is the same task the
 * vendor obtains on the host. Redirecting unconditionally for midas callers is
 * therefore a no-op for Android and the fix for containers - no namespace test
 * or pid lookup is needed, and the returned pointer is always valid (it is
 * referenced by the running task, not by an RCU lookup).
 *
 * No symbol from the vendor module is referenced: only its module name, so an
 * OTA that rebuilds or renames the internal functions does not break the fix.
 *
 * Why a kprobe and not a rebuilt oplus_bsp_midas.ko
 * ------------------------------------------------
 * Rebuilding the vendor module needs its source, matching symbol CRCs against
 * the running kernel and replacing the module in vendor_dlkm. A kprobe needs
 * none of that and survives an OTA. The source-level fix (OnePlusOSS
 * android_kernel_modules_and_devicetree_oneplus_sm8750 PR #11: guard task and
 * read ->comm under the same rcu_read_lock()) is the right long-term fix; this
 * module brings the same null-deref protection to a stock, already-built
 * module.
 *
 * Read the README before trusting it on a new device
 * --------------------------------------------------
 * within_module() is a static inline that reads struct module's layout fields.
 * The module is built against the DDK headers while the device runs the
 * vendor's kernel build; vendor patches can shift those offsets. A false
 * positive is dangerous: an unrelated module's find_task_by_vpid(nr) would be
 * handed current's group leader instead of the task it asked for. mnsf_layout_ok()
 * therefore validates the layout against two of our own addresses and a
 * plausible text size before arming anything, and refuses to load on failure.
 *
 * Dry run
 * -------
 * insmod midas_nsfix.ko mnsf_activate=0 keeps the module resident but unarmed:
 * it validates struct module, register/unregister-probes find_task_by_vpid to
 * prove the hook point exists, resolves oplus_bsp_midas if present, and exports
 * the outcome through mnsf_active / mnsf_probe_ok / mnsf_layout_valid /
 * mnsf_driver. Nothing is redirected, so this is the safe way to check a new
 * device before committing to the hook.
 */

#include <linux/module.h>
#include <linux/kprobes.h>
#include <linux/sched.h>
#include <linux/sched/task.h>
#include <linux/rculist.h>
#include <linux/string.h>
#include <linux/kernel.h>
#include <linux/version.h>
#include <linux/errno.h>

#ifndef __nocfi
#define __nocfi
#endif

#define MNSF_NAME_MAX 64

/* Prefix matched against the name of the module that called find_task_by_vpid(). */
static char midas_prefix[MNSF_NAME_MAX] = "oplus_bsp_midas";
module_param_string(midas_prefix, midas_prefix, sizeof(midas_prefix), 0444);
MODULE_PARM_DESC(midas_prefix,
		 "Module name prefix whose find_task_by_vpid() calls are redirected (default oplus_bsp_midas)");

/*
 * Calls actually redirected, readable without unloading:
 *   cat /sys/module/midas_nsfix/parameters/mnsf_hits
 *
 * Only compatible callers are counted, so the common path of the probe does
 * not bounce a shared cache line between CPUs on every kernel find_task_by_vpid().
 * The variable is still a plain unsigned long written from several CPUs; treat
 * the value as a lower bound, not as exact accounting.
 */
static unsigned long mnsf_hits;
module_param(mnsf_hits, ulong, 0444);
MODULE_PARM_DESC(mnsf_hits,
		 "find_task_by_vpid() calls redirected to current's group leader (approximate)");

/* Set once the layout self-check has passed. Never cleared. */
static bool mnsf_layout_valid;
module_param(mnsf_layout_valid, bool, 0444);
MODULE_PARM_DESC(mnsf_layout_valid, "struct module layout self-check result");

/*
 * Dry-run control.
 *
 * 1 (default): validate the layout, arm the kprobe, stay resident.
 * 0:          validate the layout, prove the probe point exists by
 *             register/unregister-ing it, resolve the driver, export all
 *             diagnostics -- and change nothing about kernel behaviour.
 *             The module stays loaded and removable, so a first install can
 *             answer "would this work here?" before committing to a hook.
 *
 * Read-only on purpose: flipping it after load would not disarm anything.
 */
static int mnsf_activate = 1;
module_param(mnsf_activate, int, 0444);
MODULE_PARM_DESC(mnsf_activate,
		 "1 = arm the kprobe (default), 0 = validate only, stay unarmed");

/* 1 once the kprobe is actually installed; 0 in dry-run or after failure. */
static int mnsf_active;
module_param(mnsf_active, int, 0444);
MODULE_PARM_DESC(mnsf_active, "1 = kprobe armed, 0 = not armed");

/* Result of the register/unregister probe; meaningful in both modes. */
static bool mnsf_probe_ok;
module_param(mnsf_probe_ok, bool, 0444);
MODULE_PARM_DESC(mnsf_probe_ok, "kprobe registration on find_task_by_vpid succeeded");

/*
 * Which module the redirect is bound to, for the doctor output. "(none)"
 * means oplus_bsp_midas was not present at load time (the handler still
 * resolves lazily on an armed module).
 */
static char mnsf_driver[64] = "(none)";
module_param_string(mnsf_driver, mnsf_driver, sizeof(mnsf_driver), 0444);
MODULE_PARM_DESC(mnsf_driver, "module whose find_task_by_vpid() calls are redirected");

/*
 * Replacement reached only through the redirect, so it never has to call the
 * original.
 *
 * The caller passes task_tgid_nr(p) from the cpufreq accounting hook, where p
 * is the task being accounted by the current CPU's tick, i.e. current. That
 * tgid denotes current->group_leader, which is also what the original lookup
 * returns on the host. The pointer is referenced by the running task and stays
 * valid for as long as current exists, so it cannot be NULL and does not
 * depend on the rcu_read_unlock() the vendor performs before reading ->comm.
 *
 * Return type and ABI match find_task_by_vpid() exactly, so the caller cannot
 * tell the difference and KCFI stays happy.
 *
 * nr is deliberately ignored: the only caller we redirect is oplus_bsp_midas,
 * whose two known implementations (v1_gki/midas_ioctl.c and v2/midas_cpu.c)
 * pass the tgid of the task the hook accounted. A redirected call looking up a
 * different pid would get the wrong task - which is why the layout check
 * refuses to arm the probe when classification cannot be trusted.
 */
static struct task_struct *__nocfi mnsf_task_by_vpid(pid_t nr)
{
	(void)nr;
	return current->group_leader;
}

/*
 * The module that owns the probed call sites, resolved once.
 *
 * Walking the whole module list and running a strncmp per entry on every
 * find_task_by_vpid() call would be expensive on a function Android calls from
 * many paths; resolving once turns the steady-state test into a couple of
 * address comparisons.
 *
 * try_module_get() pins the module so the pointer cannot go stale; the
 * reference is dropped in mnsf_exit(). oplus_bsp_midas is normally already
 * loaded when this module is, so the lazy path is only a fallback. The lazy
 * path can run concurrently on several CPUs and each may take its own
 * try_module_get() reference, leaking all but the winner's. That is at most a
 * handful of references on a module that never unloads in practice, so it is
 * accepted rather than serialised - the handler runs with interrupts off and
 * must not spin on a lock.
 */
static struct module *mnsf_midas_mod;

/*
 * Lazy resolution attempts left. service.sh loads this module only when
 * oplus_bsp_midas is already present, so the lazy path normally never runs.
 * It only matters when someone insmods this module first. The cap keeps a
 * device that never loads midas from paying a module-list walk on every
 * find_task_by_vpid() call forever.
 */
#define MNSF_RESOLVE_TRIES	4096
static int mnsf_resolve_left = MNSF_RESOLVE_TRIES;
module_param(mnsf_resolve_left, int, 0444);
MODULE_PARM_DESC(mnsf_resolve_left,
		 "remaining lazy lookups for the midas module (0 = gave up)");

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

static bool mnsf_caller_is_midas(unsigned long addr)
{
	if (unlikely(!mnsf_midas_mod)) {
		if (!mnsf_resolve_left)
			return false;   /* gave up; see MNSF_RESOLVE_TRIES */
		if (--mnsf_resolve_left == 0)
			pr_info("midas_nsfix: gave up looking for '%s*' after %d tries\n",
				midas_prefix, MNSF_RESOLVE_TRIES);
		mnsf_midas_mod = mnsf_resolve_midas();
		if (!mnsf_midas_mod)
			return false;   /* not loaded (yet); nothing to redirect */
		scnprintf(mnsf_driver, sizeof(mnsf_driver), "%s",
			  mnsf_midas_mod->name);
		pr_info("midas_nsfix: bound to %s at %px\n",
			mnsf_midas_mod->name, mnsf_midas_mod);
	}

	return within_module(addr, mnsf_midas_mod);
}

/*
 * Is within_module() actually reading struct module correctly?
 *
 * The positive case is self-evident and needs no external symbol: our own
 * function lives in this module's text, so within_module() must report true
 * for it. A wrong core_layout offset makes that come back false.
 *
 * The second check uses a second address that is also ours - a static data
 * object. It must land in the same module, which distinguishes "read the right
 * struct" from "read a struct that happens to look plausible".
 *
 * Deliberately no kernel-symbol address is used here: resolving one would pull
 * in kallsyms machinery and reintroduce exactly the portability problem this
 * check exists to guard against.
 */
static bool mnsf_layout_ok(void)
{
	unsigned long size;

	if (!within_module((unsigned long)&mnsf_layout_ok, THIS_MODULE))
		return false;
	if (!within_module((unsigned long)&mnsf_layout_valid, THIS_MODULE))
		return false;

	/*
	 * Third check: the core text size must be a plausible allocation. Both
	 * symbols above living "inside" a module whose recorded size is 0 or
	 * 4 GB means the offset is pointing at something that merely happens to
	 * bracket our addresses by luck.
	 *
	 * The field moved in 6.4: struct module_layout { core_layout,
	 * init_layout, ... } became struct module_memory mem[] indexed by
	 * enum mod_mem_type (commit "module: replace module_layout with
	 * module_memory"). MOD_TEXT is the core text slot in the new layout.
	 */
#if LINUX_VERSION_CODE >= KERNEL_VERSION(6, 4, 0)
	size = THIS_MODULE->mem[MOD_TEXT].size;
#else
	size = THIS_MODULE->core_layout.size;
#endif
	if (size < 4096 || size > (64UL << 20))
		return false;

	return true;
}

/*
 * arm64 passes the caller's return address in x30 (regs->regs[30]) at the very
 * first instruction of a function, which is where the probe sits.
 *
 * On x86_64 the probed instruction is the call target itself, so the return
 * address is the word at the top of the kernel stack (the call instruction
 * pushed it; the target's prologue has not run yet). The x86 path is not an
 * Android target for this module and has not been run on hardware.
 */
#if defined(CONFIG_ARM64)
#define MNSF_CALLER_PC(regs) ((regs)->regs[30])
#elif defined(CONFIG_X86_64)
#define MNSF_CALLER_PC(regs) (*(unsigned long *)(regs)->sp)
#else
#error "midas_nsfix: unsupported architecture"
#endif

static struct kprobe mnsf_kp;

static int mnsf_pre_handler(struct kprobe *p, struct pt_regs *regs)
{
	unsigned long caller = MNSF_CALLER_PC(regs);

	(void)p;

	if (!mnsf_caller_is_midas(caller))
		return 0;                /* execute the original instruction */

	mnsf_hits++;

	/* Return 1: we have taken over, do not single-step the original. */
	regs->pc = (unsigned long)mnsf_task_by_vpid;
	return 1;
}

static int mnsf_arm_kprobe(void)
{
	int ret;

	mnsf_kp.symbol_name = "find_task_by_vpid";
	mnsf_kp.pre_handler = mnsf_pre_handler;

	ret = register_kprobe(&mnsf_kp);
	if (ret)
		pr_err("midas_nsfix: register_kprobe(find_task_by_vpid) = %d\n", ret);
	return ret;
}

static void mnsf_disarm_kprobe(void)
{
	unregister_kprobe(&mnsf_kp);
}

static int __init mnsf_init(void)
{
	int ret;

	if (!strlen(midas_prefix))
		return -EINVAL;

	/*
	 * Validate struct module before arming anything. Without this, a
	 * mismatched layout turns into misattributed callers, and a redirected
	 * unrelated call acts on the wrong task.
	 */
	if (!mnsf_layout_ok()) {
		pr_err("midas_nsfix: struct module layout check failed; "
		       "refusing to arm (within_module() cannot be trusted)\n");
		return -EINVAL;
	}
	mnsf_layout_valid = true;

	if (mnsf_activate) {
		ret = mnsf_arm_kprobe();
		if (ret)
			return ret;
		mnsf_active = 1;
		mnsf_probe_ok = true;
	} else {
		/*
		 * Dry run. Registering proves the probe point exists on this
		 * kernel; unregistering immediately leaves no trace. Nothing
		 * is redirected.
		 */
		ret = mnsf_arm_kprobe();
		if (ret) {
			pr_warn("midas_nsfix: dry-run: register_kprobe"
				"(find_task_by_vpid) = %d\n", ret);
		} else {
			mnsf_disarm_kprobe();
			mnsf_probe_ok = true;
			pr_info("midas_nsfix: dry-run: find_task_by_vpid probe "
				"registered and released\n");
		}
	}

	/* Resolve eagerly when the vendor module is already loaded (the usual
	 * case on a booted device); an armed handler falls back to lazy
	 * resolution. */
	mnsf_midas_mod = mnsf_resolve_midas();
	if (mnsf_midas_mod)
		scnprintf(mnsf_driver, sizeof(mnsf_driver), "%s",
			  mnsf_midas_mod->name);

	pr_info("midas_nsfix: %s; redirecting callers in '%s*', layout verified%s\n",
		mnsf_active ? "kprobe armed" : "dry-run (not armed)",
		midas_prefix,
		mnsf_midas_mod ? " (driver already loaded)" : " (driver not loaded yet)");
	return 0;
}

static void __exit mnsf_exit(void)
{
	if (mnsf_active)
		mnsf_disarm_kprobe();

	if (mnsf_midas_mod) {
		module_put(mnsf_midas_mod);
		mnsf_midas_mod = NULL;
	}

	pr_info("midas_nsfix: removed (redirected %lu time(s))\n", mnsf_hits);
}

module_init(mnsf_init);
module_exit(mnsf_exit);

MODULE_LICENSE("GPL");
MODULE_AUTHOR("XingZy-Fox");
MODULE_DESCRIPTION("Redirect oplus_bsp_midas's find_task_by_vpid() calls to the accounting task's group leader so the cpufreq hook does not NULL-deref inside a PID namespace");
MODULE_VERSION("0.1.0");
