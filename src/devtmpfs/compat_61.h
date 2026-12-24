/* SPDX-License-Identifier: GPL-2.0-only */
/*
 * compat_61.h - map the 6.12 VFS calling convention onto 6.1.
 *
 * 6.3 introduced struct mnt_idmap, and the VFS mnt_idmap argument changed from
 *   int vfs_mkdir(struct user_namespace *, struct inode *, ...)
 * to
 *   int vfs_mkdir(struct mnt_idmap *, struct inode *, ...)
 * and a global nop_mnt_idmap constant was added.
 *
 * This device is 6.1: it only has struct user_namespace *, no nop_mnt_idmap.
 * Therefore:
 *   - replace &nop_mnt_idmap in devtmpfs.c with &init_user_ns
 *     (on 6.1, "no id mapping" is init_user_ns)
 *   - declare the struct members as void * and cast, so the two signatures do not clash
 *
 * Force-included with -include ahead of every include in devtmpfs.c.
 */
#ifndef DEVTMPFS_COMPAT_61_H
#define DEVTMPFS_COMPAT_61_H

#include <linux/version.h>
#include <linux/user_namespace.h>

#if LINUX_VERSION_CODE < KERNEL_VERSION(6, 3, 0)

/* 6.1: no mnt_idmap; the VFS uses a user_namespace to mean "no mapping" */
#define nop_mnt_idmap init_user_ns

#endif /* < 6.3 */

#endif /* DEVTMPFS_COMPAT_61_H */
