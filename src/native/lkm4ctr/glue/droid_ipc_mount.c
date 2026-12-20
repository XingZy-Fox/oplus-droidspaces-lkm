// SPDX-License-Identifier: GPL-2.0
/*
 * Proactive /dev/mqueue mount at module load time.
 *
 * vns_mqueue_fs_init() (ipc/mqueue.c) registers a real POSIX mqueue filesystem
 * under the "mqueue" name, so a container's own
 * mount("mqueue", "/dev/mqueue", "mqueue", ...) succeeds through the normal
 * get_fs_type("mqueue") lookup - no mount(2) hook needed for that path.
 *
 * That only helps the container's mount. This module is usually insmod'd late,
 * after init.rc's one-shot "mount mqueue mqueue /dev/mqueue" already failed
 * with -ENODEV (init never retries), leaving /dev/mqueue missing or empty for
 * the rest of boot in the host namespace. So create it if needed and mount it
 * directly instead of waiting for a mount(2) that may never come.
 *
 * None of the VFS helpers are called by name: several are unexported or
 * EXPORT_SYMBOL_NS()'d under an allow-list namespace on GKI branches, so they
 * are resolved at runtime through shadow_hook_resolve(), which walks kallsyms
 * and does not care about export state. Best effort: a failed lookup or mount
 * is logged and userspace's reactive mount(2) remains the fallback.
 */
#include <linux/kernel.h>
#include <linux/errno.h>
#include <linux/fs.h>
#include <linux/namei.h>
#include <linux/module.h>
#include <linux/mount.h>
#include <linux/mutex.h>
#include <linux/workqueue.h>
#include <uapi/linux/mount.h>
#include <linux/version.h>

#include "../vendor/vendor_kernel.h"
#include "shadow_hook.h"
#include "lkm4ctr_log.h"

#define DROID_MQ_PATH "/dev/mqueue"
#define DROID_MQ_MODE 0755

/* vfs_mkdir() gained a user_namespace * in 5.12 and a mnt_idmap * in 6.3. */
#if LINUX_VERSION_CODE >= KERNEL_VERSION(6, 3, 0)
typedef int (*droid_mq_vfs_mkdir_fn)(struct mnt_idmap *, struct inode *,
				     struct dentry *, umode_t);
#define DROID_MQ_VFS_MKDIR(fn, dir, dentry, mode) \
	(fn)(&nop_mnt_idmap, (dir), (dentry), (mode))
#elif LINUX_VERSION_CODE >= KERNEL_VERSION(5, 12, 0)
typedef int (*droid_mq_vfs_mkdir_fn)(struct user_namespace *, struct inode *,
				     struct dentry *, umode_t);
#define DROID_MQ_VFS_MKDIR(fn, dir, dentry, mode) \
	(fn)(&init_user_ns, (dir), (dentry), (mode))
#else
typedef int (*droid_mq_vfs_mkdir_fn)(struct inode *, struct dentry *, umode_t);
#define DROID_MQ_VFS_MKDIR(fn, dir, dentry, mode) \
	(fn)((dir), (dentry), (mode))
#endif

typedef int (*droid_mq_kern_path_fn)(const char *, unsigned int, struct path *);
typedef struct dentry *(*droid_mq_kern_path_create_fn)(int, const char *,
						       struct path *,
						       unsigned int);
typedef void (*droid_mq_done_path_create_fn)(struct path *, struct dentry *);
typedef int (*droid_mq_path_mount_fn)(const char *, struct path *,
				     const char *, unsigned long, void *);
typedef void (*droid_mq_path_put_fn)(const struct path *);

static void droid_mqueue_dev_mount_workfn(struct work_struct *work);
static DECLARE_DELAYED_WORK(droid_mqueue_dev_mount_work,
			   droid_mqueue_dev_mount_workfn);
static DEFINE_MUTEX(droid_mqueue_dev_lock);
static bool droid_mqueue_dev_stopping;

/*
 * Mount at an already-resolved path. Try the registered mqueue type first
 * (path_mount() resolves the public type), fall back to tmpfs only if that
 * mount fails.
 *
 * __nocfi: path_mount_fn is resolved at runtime, so CFI cannot check it.
 */
static __nocfi int droid_mqueue_do_mount(droid_mq_path_mount_fn path_mount_fn,
					struct path *path)
{
	int ret;

	ret = path_mount_fn("mqueue", path, "mqueue",
			    MS_NOSUID | MS_NODEV | MS_NOEXEC, NULL);
	if (ret)
		ret = path_mount_fn("mqueue", path, "tmpfs",
				    MS_NOSUID | MS_NODEV | MS_NOEXEC, NULL);
	return ret;
}

/* __nocfi: every VFS pointer below is resolved at runtime. */
static __nocfi void droid_mqueue_dev_mount(void)
{
	droid_mq_kern_path_fn kern_path_fn;
	droid_mq_kern_path_create_fn kern_path_create_fn;
	droid_mq_done_path_create_fn done_path_create_fn;
	droid_mq_vfs_mkdir_fn vfs_mkdir_fn;
	droid_mq_path_mount_fn path_mount_fn;
	droid_mq_path_put_fn path_put_fn;
	struct path path;
	struct path create_path;
	struct dentry *dentry;
	int ret;

	kern_path_fn = (droid_mq_kern_path_fn)shadow_hook_resolve("kern_path");
	kern_path_create_fn = (droid_mq_kern_path_create_fn)
		shadow_hook_resolve("kern_path_create");
	done_path_create_fn = (droid_mq_done_path_create_fn)
		shadow_hook_resolve("done_path_create");
	vfs_mkdir_fn = (droid_mq_vfs_mkdir_fn)shadow_hook_resolve("vfs_mkdir");
	path_mount_fn = (droid_mq_path_mount_fn)shadow_hook_resolve("path_mount");
	path_put_fn = (droid_mq_path_put_fn)shadow_hook_resolve("path_put");
	if (!kern_path_fn || !kern_path_create_fn || !done_path_create_fn ||
	    !vfs_mkdir_fn || !path_mount_fn || !path_put_fn) {
		LKM4CTR_INFO("vendor_kernel",
			     "mqueue: could not resolve VFS helpers for proactive %s mount; relying on userspace's own reactive mount(2) instead",
			     DROID_MQ_PATH);
		return;
	}

	ret = kern_path_fn(DROID_MQ_PATH, LOOKUP_DIRECTORY, &path);
	if (!ret) {
		/* Already a mountpoint (real mqueue or an earlier load). */
		if (path.dentry == path.dentry->d_sb->s_root) {
			LKM4CTR_INFO("vendor_kernel",
				     "mqueue: %s is already a mountpoint; leaving it as-is",
				     DROID_MQ_PATH);
			path_put_fn(&path);
			return;
		}

		ret = droid_mqueue_do_mount(path_mount_fn, &path);
		path_put_fn(&path);
		if (ret)
			LKM4CTR_INFO("vendor_kernel",
				     "mqueue: proactive mount on existing %s failed: %d",
				     DROID_MQ_PATH, ret);
		else
			LKM4CTR_INFO("vendor_kernel", "mqueue: mounted %s",
				     DROID_MQ_PATH);
		return;
	}

	if (ret != -ENOENT) {
		LKM4CTR_INFO("vendor_kernel", "mqueue: kern_path(%s) failed: %d",
			     DROID_MQ_PATH, ret);
		return;
	}

	/* Missing: create the directory, then mount on it. */
	dentry = kern_path_create_fn(AT_FDCWD, DROID_MQ_PATH,
				     &create_path, LOOKUP_DIRECTORY);
	if (IS_ERR(dentry)) {
		LKM4CTR_INFO("vendor_kernel", "mqueue: kern_path_create(%s) failed: %ld",
			     DROID_MQ_PATH, PTR_ERR(dentry));
		return;
	}

	ret = DROID_MQ_VFS_MKDIR(vfs_mkdir_fn, d_inode(create_path.dentry), dentry,
				 DROID_MQ_MODE);
	done_path_create_fn(&create_path, dentry);
	if (ret) {
		LKM4CTR_INFO("vendor_kernel", "mqueue: mkdir(%s) failed: %d",
			     DROID_MQ_PATH, ret);
		return;
	}

	ret = kern_path_fn(DROID_MQ_PATH, LOOKUP_DIRECTORY, &path);
	if (ret) {
		LKM4CTR_INFO("vendor_kernel", "mqueue: kern_path(%s) failed after mkdir: %d",
			     DROID_MQ_PATH, ret);
		return;
	}

	ret = droid_mqueue_do_mount(path_mount_fn, &path);
	path_put_fn(&path);
	if (ret)
		LKM4CTR_INFO("vendor_kernel", "mqueue: created %s but mount failed: %d",
			     DROID_MQ_PATH, ret);
	else
		LKM4CTR_INFO("vendor_kernel", "mqueue: created and mounted %s", DROID_MQ_PATH);
}

static void droid_mqueue_dev_mount_workfn(struct work_struct *work)
{
	/*
	 * path_mount() resolves the type through get_fs_type(), which cannot
	 * take an owner reference while this module is still COMING. Hold our
	 * own reference and retry after the loader made the module LIVE. Once
	 * cancellation closes the gate, a failed get cannot requeue the work.
	 */
	if (!try_module_get(THIS_MODULE)) {
		mutex_lock(&droid_mqueue_dev_lock);
		if (!droid_mqueue_dev_stopping)
			schedule_delayed_work(&droid_mqueue_dev_mount_work, 1);
		mutex_unlock(&droid_mqueue_dev_lock);
		return;
	}

	droid_mqueue_dev_mount();
	module_put(THIS_MODULE);
}

void droid_mqueue_dev_ensure(void)
{
	mutex_lock(&droid_mqueue_dev_lock);
	droid_mqueue_dev_stopping = false;
	schedule_delayed_work(&droid_mqueue_dev_mount_work, 1);
	mutex_unlock(&droid_mqueue_dev_lock);
}

void droid_mqueue_dev_cancel(void)
{
	mutex_lock(&droid_mqueue_dev_lock);
	droid_mqueue_dev_stopping = true;
	mutex_unlock(&droid_mqueue_dev_lock);
	cancel_delayed_work_sync(&droid_mqueue_dev_mount_work);
}
