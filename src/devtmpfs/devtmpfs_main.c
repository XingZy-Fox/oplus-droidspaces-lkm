// SPDX-License-Identifier: GPL-2.0-only
/*
 * main.c - entry point of the devtmpfs component.
 *
 * devtmpfs.c is the implementation extracted from droid_lkm_misc. It only provides
 * droid_lkm_misc_devtmpfs_init()/_release()/_exit() and contains no
 * module_init()/module_exit(). A standalone build adds the entry point here; when merged
 * into droidspaces_core it registers as a component (DROID_COMPONENT_BUILD).
 *
 * Important: the hk layer must already be initialised. The merged module does it once in core_main.c,
 * so hk_init here returns -EALREADY, which counts as success; a standalone build initialises it here.
 *
 * devtmpfs needs several symbols the kernel does not export (vfs_kern_mount / register_filesystem /
 * lookup_one_len ...), all resolved by name with hk_resolve(). The hk layer has three paths:
 * a resolver installed by the consumer, a kallsyms walk, then a one-shot kprobe on the symbol.
 * Without hk_init, the text patching path for inline hooks is not initialised.
 *
 * Module parameters (names kept from the original misc_main.c, defined in devtmpfs.c):
 *   devtmpfs_probe = 0  normal: register the filesystem, start the kthread, hook devices
 *                  = 1  only mount/print/unmount, for probing
 *                  = 2  only register the filesystem, no thread or hooks (safest)
 *   devtmpfs_hook  = 0/1  enable the device_add/device_del inline hooks
 *
 * Droidspaces only needs "devtmpfs" to appear in /proc/filesystems,
 * which register_filesystem() does directly. If you worry that the hooks may misbehave on a
 * mismatched kernel, use insmod devtmpfs_lkm.ko devtmpfs_probe=2
 */
#include <linux/errno.h>
#include <linux/module.h>
#include <linux/kernel.h>
#include <linux/init.h>

#include "devtmpfs.h"
#include "hk.h"


#ifdef DROID_COMPONENT_BUILD
int droid_devtmpfs_component_init(void)
#else
static int __init devtmpfs_lkm_init(void)
#endif
{
	int ret;

	pr_info("[devtmpfs_lkm] init\n");

	/*
	 * Initialise the hk layer (without a resolver): symbol lookup uses its own three paths
	 * (consumer callback, kallsyms walk, one-shot kprobe). The later
	 * device_add/device_del inline hooks also need this step.
	 * In the merged module core_main.c has already done it; -EALREADY means ready.
	 *
	 * Initialise the hk layer with no resolver: it resolves through its own
	 * three paths, and the inline hooks below need the init as well.
	 */
	ret = hk_init(&(struct hk_cfg){ .resolve = NULL, .write = NULL });
	if (ret && ret != -EALREADY) {
		pr_err("[devtmpfs_lkm] hk init failed, refusing to continue\n");
		return -ENODATA;
	}
	pr_info("[devtmpfs_lkm] hk ready\n");

	ret = droid_lkm_misc_devtmpfs_init();
	if (ret) {
		pr_err("[devtmpfs_lkm] init failed: %d\n", ret);
		return ret;
	}

	pr_info("[devtmpfs_lkm] ready, check /proc/filesystems\n");
	return 0;
}

#ifdef DROID_COMPONENT_BUILD
void droid_devtmpfs_component_exit(void)
#else
static void __exit devtmpfs_lkm_exit(void)
#endif
{
	pr_info("[devtmpfs_lkm] exit\n");
	droid_lkm_misc_devtmpfs_release();
	droid_lkm_misc_devtmpfs_exit();
}

#ifndef DROID_COMPONENT_BUILD
module_init(devtmpfs_lkm_init);
module_exit(devtmpfs_lkm_exit);

MODULE_LICENSE("GPL");
MODULE_DESCRIPTION("devtmpfs for kernels built with CONFIG_DEVTMPFS=n");
MODULE_AUTHOR("dere3046 (original droid_lkm_misc), ported for 6.1");
#endif
