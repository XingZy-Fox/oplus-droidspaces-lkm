/* SPDX-License-Identifier: GPL-2.0-only */
/*
 * misc.h - minimal replacement header used when extracting devtmpfs from droid_lkm_misc.
 *
 * The original misc.h pulls in core.h / misc_proc.h and a long chain of headers,
 * while devtmpfs.c only uses four logging macros and one symbol lookup function.
 * Only those are provided here, to avoid dragging in the whole droid_lkm dependency tree.
 */
#ifndef DROID_LKM_MISC_H
#define DROID_LKM_MISC_H

#include <linux/types.h>
#include <linux/kernel.h>
#include <linux/printk.h>
#include <linux/uaccess.h>

#include "hk.h"

#define DROID_LKM_MISC_TAG "devtmpfs_lkm"

#define droid_lkm_misc_info(fmt, ...) \
	pr_info("[" DROID_LKM_MISC_TAG "] " fmt, ##__VA_ARGS__)
#define droid_lkm_misc_warn(fmt, ...) \
	pr_warn("[" DROID_LKM_MISC_TAG "] " fmt, ##__VA_ARGS__)
#define droid_lkm_misc_err(fmt, ...) \
	pr_err("[" DROID_LKM_MISC_TAG "] " fmt, ##__VA_ARGS__)

extern bool droid_lkm_misc_verbose;
#define droid_lkm_misc_dbg(fmt, ...)                                          \
	do {                                                                  \
		if (droid_lkm_misc_verbose)                                   \
			pr_info("[" DROID_LKM_MISC_TAG "/dbg] " fmt,          \
				##__VA_ARGS__);                               \
	} while (0)

/*
 * Resolve unexported kernel symbols by name.
 *
 * Goes through the hk layer instead of calling KallRecon: hk_resolve asks the consumer's resolver, then
 * walks kallsyms, and finally places a one-shot kprobe. devtmpfs therefore no longer
 * depends on KallRecon's klp pointer.
 *
 * Resolved through the hk layer instead of KallRecon's klp pointer: hk asks the
 * consumer's resolver, then walks kallsyms, then falls back to a one-shot
 * kprobe on the symbol.
 */
static inline unsigned long __nocfi droid_lkm_misc_sym(const char *name)
{
	return hk_resolve(name);
}

/*
 * Read a kernel address: the original used KallRecon's safe_read, only a wrapper around
 * copy_from_kernel_nofault. Call it directly; devtmpfs no longer depends on KallRecon.
 *
 * Fault-tolerant kernel read: KallRecon's safe_read was only a wrapper around
 * copy_from_kernel_nofault, so devtmpfs no longer needs KallRecon at all.
 */
static inline int droid_lkm_misc_read(void *dst, const void *src, size_t sz)
{
	return copy_from_kernel_nofault(dst, src, sz);
}

/*
 * droid_lkm_misc_report - the original used it to report feature status to procfs for the app.
 * A standalone module has no procfs reporting, so an empty implementation is enough:
 * what makes Droidspaces accept hardware access is "devtmpfs" in /proc/filesystems,
 * which register_filesystem() provides, independent of this report.
 */
static inline void droid_lkm_misc_report(const char *feature, const char *state,
					 const char *detail)
{
	pr_info("[" DROID_LKM_MISC_TAG "] %s: %s%s%s\n", feature, state,
		detail ? " - " : "", detail ? detail : "");
}

#endif /* DROID_LKM_MISC_H */
