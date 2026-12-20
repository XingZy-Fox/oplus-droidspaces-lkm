// SPDX-License-Identifier: GPL-2.0
/*
 * Callbacks that the kernel (or our own CFI-instrumented IPC code) calls
 * indirectly: simple_lookup and the security_*_associate wrappers.
 *
 * Why this is its own translation unit: vendor_kernel_ipc_compat.o is compiled
 * with CFI disabled because nearly every function there calls a
 * shadow_hook_resolve()d pointer, which can never satisfy kCFI. But these
 * functions are themselves reached indirectly:
 *
 *   - simple_lookup() is installed as mq_dir_inode_operations.lookup, so the
 *     kernel's __lookup_slow() calls into it:
 *       "CFI failure at __lookup_slow+... (target: simple_lookup+...)"
 *   - security_{msg_queue,sem,shm}_associate() are installed as
 *     {msg,sem,shm}_ops.associate and called from ipcget()/ipcget_public():
 *       "CFI failure at ipcget+... (target: security_msg_queue_associate+...)"
 *
 * Disabling CFI for that whole object also strips these functions' kCFI
 * type-hash prefix, breaking the indirect call *into* them. So they live here
 * with normal CFI instrumentation, and only their own outgoing resolved-pointer
 * call is marked __nocfi. Same pattern as vns_kill_litter_super().
 */
#include <linux/kernel.h>
#include <linux/compiler_types.h>
#include <linux/err.h>
#include <linux/fs.h>
#include <linux/dcache.h>
#include <linux/ipc.h>

#include "shadow_hook.h"
#include "lkm4ctr_log.h"

typedef struct dentry *(*droid_simple_lookup_fn)(struct inode *,
						 struct dentry *, unsigned int);
typedef int (*droid_ipc_associate_fn)(struct kern_ipc_perm *, int);

static droid_simple_lookup_fn droid_simple_lookup;
static droid_ipc_associate_fn droid_sec_msg_queue_associate;
static droid_ipc_associate_fn droid_sec_sem_associate;
static droid_ipc_associate_fn droid_sec_shm_associate;

int __nocfi security_msg_queue_associate(struct kern_ipc_perm *msq, int msqflg);
int __nocfi security_sem_associate(struct kern_ipc_perm *sma, int semflg);
int __nocfi security_shm_associate(struct kern_ipc_perm *shp, int shmflg);

/*
 * Resolve at init time, from vendor_kernel_init() before any mqueue lookup or
 * msgget/semget/shmget can run. A missing symbol leaves the stub in place.
 */
void droid_ipc_callbacks_resolve(void)
{
#define DROID_RESOLVE(var, sym)						\
	do {								\
		(var) = (typeof(var))(uintptr_t)shadow_hook_resolve(#sym);	\
		if (!(var))						\
			LKM4CTR_WARN("vendor_kernel",			\
				"ipc compat: " #sym " not resolved (stub active)"); \
	} while (0)

	DROID_RESOLVE(droid_simple_lookup, simple_lookup);
	DROID_RESOLVE(droid_sec_msg_queue_associate, security_msg_queue_associate);
	DROID_RESOLVE(droid_sec_sem_associate, security_sem_associate);
	DROID_RESOLVE(droid_sec_shm_associate, security_shm_associate);

#undef DROID_RESOLVE
}

/* fs/libfs.c, not exported. Reached indirectly through the VFS lookup path. */
struct dentry *__nocfi simple_lookup(struct inode *dir, struct dentry *dentry,
				     unsigned int flags)
{
	if (droid_simple_lookup)
		return droid_simple_lookup(dir, dentry, flags);
	d_add(dentry, NULL);
	return NULL;
}

/* LSM IPC associate wrappers, reached indirectly through ipc_ops.associate. */
int __nocfi security_msg_queue_associate(struct kern_ipc_perm *msq, int msqflg)
{
	if (droid_sec_msg_queue_associate)
		return droid_sec_msg_queue_associate(msq, msqflg);
	return 0;
}

int __nocfi security_sem_associate(struct kern_ipc_perm *sma, int semflg)
{
	if (droid_sec_sem_associate)
		return droid_sec_sem_associate(sma, semflg);
	return 0;
}

int __nocfi security_shm_associate(struct kern_ipc_perm *shp, int shmflg)
{
	if (droid_sec_shm_associate)
		return droid_sec_shm_associate(shp, shmflg);
	return 0;
}
