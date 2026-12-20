// SPDX-License-Identifier: GPL-2.0
/*
 * Weak definitions for Android vendor hooks called by the vendored sources.
 *
 * Android measures percpu-rwsem contention through a vendor hook:
 *
 *     call_android_vh_record_pcpu_rwsem_starttime(tsk, settime);
 *
 * which expands to _trace_android_vh_record_pcpu_rwsem_starttime(...). Most GKI
 * kernels export it, some trimmed builds do not, and then insmod fails with
 * "Unknown symbol _trace_android_vh_record_pcpu_rwsem_starttime".
 *
 * A __weak definition fixes that: the kernel's own symbol wins when exported,
 * this empty one is used otherwise. These hooks only feed contention timing, so
 * an empty body changes no locking semantics.
 *
 * The signature and even existence of each hook change per kernel version, so
 * one hard-coded prototype would fail with "conflicting types" on another:
 *
 *   kernel   starttime                   time_early              rdheld_starttime
 *   <=6.1    (task_struct *, ulong)       (ulong, percpu_rwsem *) -
 *   6.6      (percpu_rwsem *, ulong)      removed                 added
 *   6.12     (percpu_rwsem *, ulong)      removed                 removed
 *
 * Signatures are taken from AOSP kernel/common include/trace/hooks/dtask.h.
 */
#include <linux/kernel.h>
#include <linux/module.h>
#include <linux/sched.h>
#include <linux/percpu-rwsem.h>
#include <linux/types.h>
#include <linux/version.h>

/* 6.6 changed the first argument from task_struct * to percpu_rw_semaphore *. */
#if LINUX_VERSION_CODE >= KERNEL_VERSION(6, 6, 0)
__weak void _trace_android_vh_record_pcpu_rwsem_starttime(
		struct percpu_rw_semaphore *sem, unsigned long settime_jiffies)
{
	/* timing only; no lock semantics depend on this */
}
#else
__weak void _trace_android_vh_record_pcpu_rwsem_starttime(
		struct task_struct *tsk, unsigned long settime_jiffies)
{
}
#endif

/* time_early was removed in 6.6; defining it on newer kernels is pointless. */
#if LINUX_VERSION_CODE < KERNEL_VERSION(6, 6, 0)
__weak void _trace_android_vh_record_pcpu_rwsem_time_early(
		unsigned long settime_jiffies, struct percpu_rw_semaphore *sem)
{
}
#endif

/* rdheld_starttime exists only in the 6.6 generation (gone again in 6.12). */
#if LINUX_VERSION_CODE >= KERNEL_VERSION(6, 6, 0) &&     LINUX_VERSION_CODE < KERNEL_VERSION(6, 12, 0)
__weak void _trace_android_vh_record_pcpu_rwsem_rdheld_starttime(
		struct percpu_rw_semaphore *sem, unsigned long settime_jiffies)
{
}
#endif

#ifndef DROID_COMPONENT_BUILD
MODULE_LICENSE("GPL");
MODULE_DESCRIPTION("weak definitions for Android vendor hooks the vendored rwsem code calls");
#endif
