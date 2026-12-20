// SPDX-License-Identifier: GPL-2.0
/*
 * Real file_operations callbacks (open/read/write/release/llseek) for the
 * fabricated /proc/<pid>/{uid_map,gid_map,projid_map,setgroups} descriptors.
 *
 * vendor_kernel_procfs.o is compiled with CFI disabled because its
 * newfstatat/stat/lstat hooks call shadow_hook_resolve()d pointers. These
 * callbacks are the opposite case: the kernel VFS calls *into* them indirectly
 * once the fd is opened, so they must keep normal CFI instrumentation to stay
 * valid indirect-call targets. Leaving them in the CFI-disabled object stripped
 * their kCFI type hash and produced
 *   "CFI failure at vfs_write+... (target: vns_proc_setgroups_write+...)"
 * the first time containerd/runc wrote "deny" to a container's
 * /proc/<pid>/setgroups. This file supersedes vendor_kernel_procfs_setgroups.c,
 * which only latched a private flag instead of the real ns->flags.
 *
 * Only vns_idmap_create_fd()'s outgoing resolved-pointer call
 * (anon_inode_getfd_secure() or the anon_inode_create_getfd() fallback) is
 * marked __nocfi.
 */
#include <linux/kernel.h>
#include <linux/errno.h>
#include <linux/uaccess.h>
#include <linux/file.h>
#include <linux/fcntl.h>
#include <linux/sched.h>
#include <linux/pid.h>
#include <linux/cred.h>
#include <linux/seq_file.h>

#include "../vendor/vendor_kernel.h"
#include "shadow_hook.h"
#include "lkm4ctr_compat.h"

/*
 * The fabricated inode is a fresh secure anon-inode, not the target task's
 * real /proc/<pid>; tag (pid, kind) onto inode->i_private as one packed
 * integer: low 2 bits are kind, the rest is pid. A later magic-link reopen
 * (e.g. /proc/thread-self/fd/<n>, which runc/containerd do as an unsafe-procfs
 * check) re-derives both without extra heap state to track or free.
 */
#define DROID_IDMAP_KIND_BITS	2
#define DROID_IDMAP_KIND_MASK	((1UL << DROID_IDMAP_KIND_BITS) - 1)

static inline void *droid_idmap_pack(pid_t pid, enum vns_idmap_kind kind)
{
	return (void *)(((unsigned long)(unsigned int)pid << DROID_IDMAP_KIND_BITS) |
			(unsigned long)kind);
}

static inline pid_t droid_idmap_unpack_pid(void *tag)
{
	return (pid_t)((unsigned long)tag >> DROID_IDMAP_KIND_BITS);
}

static inline enum vns_idmap_kind droid_idmap_unpack_kind(void *tag)
{
	return (enum vns_idmap_kind)((unsigned long)tag & DROID_IDMAP_KIND_MASK);
}

/*
 * Resolve @pid to its current real user_namespace, taking a reference the
 * caller must drop with vns_put_user_ns().
 */
static struct user_namespace *droid_idmap_get_task_userns(pid_t pid)
{
	struct pid *kpid;
	struct task_struct *task;
	struct user_namespace *ns = NULL;

	kpid = find_get_pid(pid);
	if (!kpid)
		return NULL;

	task = get_pid_task(kpid, PIDTYPE_PID);
	put_pid(kpid);
	if (!task)
		return NULL;

	rcu_read_lock();
	ns = vns_get_user_ns(__task_cred(task)->user_ns);
	rcu_read_unlock();

	put_task_struct(task);
	return ns;
}

/*
 * Common open path, used at fd-creation time (alloc_file_pseudo() does not
 * call f_op->open()) and from the real .open callbacks on a magic-link reopen.
 */
static int droid_idmap_do_open(struct inode *inode, struct file *file)
{
	void *tag = inode->i_private;
	pid_t pid = droid_idmap_unpack_pid(tag);
	enum vns_idmap_kind kind = droid_idmap_unpack_kind(tag);
	struct user_namespace *ns;
	struct seq_file *seq;
	int ret;

	ns = droid_idmap_get_task_userns(pid);
	if (!ns)
		return -ENOENT;

	if (kind == VNS_IDMAP_SETGROUPS)
		ret = single_open(file, vns_proc_setgroups_show, ns);
	else
		ret = seq_open(file, kind == VNS_IDMAP_UID ? &vns_proc_uid_seq_operations :
				kind == VNS_IDMAP_GID ? &vns_proc_gid_seq_operations :
							 &vns_proc_projid_seq_operations);
	if (ret) {
		vns_put_user_ns(ns);
		return ret;
	}

	seq = file->private_data;
	seq->private = ns;
	return 0;
}

static int droid_idmap_release(struct inode *inode, struct file *file)
{
	struct seq_file *seq = file->private_data;
	enum vns_idmap_kind kind = droid_idmap_unpack_kind(inode->i_private);

	/* NULL only if droid_idmap_do_open() itself failed. */
	if (!seq)
		return 0;

	vns_put_user_ns(seq->private);
	return kind == VNS_IDMAP_SETGROUPS ? single_release(inode, file) :
					     seq_release(inode, file);
}

/*
 * droid_idmap_do_open() is the only place that can fail with
 * file->private_data unset: anon_inode_getfd_secure() installs the fd
 * atomically, so there is no chance to undo it. Every callback below checks
 * for that (kzalloc-failure-only) case instead of assuming seq_open()/
 * single_open() succeeded.
 */
static ssize_t droid_idmap_read(struct file *file, char __user *ubuf,
			       size_t count, loff_t *ppos)
{
	if (!file->private_data)
		return -EIO;
	return seq_read(file, ubuf, count, ppos);
}

static loff_t droid_idmap_llseek(struct file *file, loff_t offset, int whence)
{
	if (!file->private_data)
		return -EIO;
	return seq_lseek(file, offset, whence);
}

static ssize_t droid_idmap_uid_write(struct file *file, const char __user *buf,
				    size_t size, loff_t *ppos)
{
	if (!file->private_data)
		return -EIO;
	return vns_proc_uid_map_write(file, buf, size, ppos);
}

static ssize_t droid_idmap_gid_write(struct file *file, const char __user *buf,
				    size_t size, loff_t *ppos)
{
	if (!file->private_data)
		return -EIO;
	return vns_proc_gid_map_write(file, buf, size, ppos);
}

static ssize_t droid_idmap_projid_write(struct file *file, const char __user *buf,
				       size_t size, loff_t *ppos)
{
	if (!file->private_data)
		return -EIO;
	return vns_proc_projid_map_write(file, buf, size, ppos);
}

static ssize_t droid_idmap_setgroups_write(struct file *file,
					   const char __user *buf,
					   size_t count, loff_t *ppos)
{
	if (!file->private_data)
		return -EIO;
	return vns_proc_setgroups_write(file, buf, count, ppos);
}

static int droid_idmap_uid_open(struct inode *inode, struct file *file)
{
	return droid_idmap_do_open(inode, file);
}

static int droid_idmap_gid_open(struct inode *inode, struct file *file)
{
	return droid_idmap_do_open(inode, file);
}

static int droid_idmap_projid_open(struct inode *inode, struct file *file)
{
	return droid_idmap_do_open(inode, file);
}

static int droid_idmap_setgroups_open(struct inode *inode, struct file *file)
{
	return droid_idmap_do_open(inode, file);
}

static const struct file_operations droid_idmap_fops[] = {
	[VNS_IDMAP_UID] = {
		.owner		= THIS_MODULE,
		.open		= droid_idmap_uid_open,
		.read		= droid_idmap_read,
		.write		= droid_idmap_uid_write,
		.llseek		= droid_idmap_llseek,
		.release	= droid_idmap_release,
	},
	[VNS_IDMAP_GID] = {
		.owner		= THIS_MODULE,
		.open		= droid_idmap_gid_open,
		.read		= droid_idmap_read,
		.write		= droid_idmap_gid_write,
		.llseek		= droid_idmap_llseek,
		.release	= droid_idmap_release,
	},
	[VNS_IDMAP_PROJID] = {
		.owner		= THIS_MODULE,
		.open		= droid_idmap_projid_open,
		.read		= droid_idmap_read,
		.write		= droid_idmap_projid_write,
		.llseek		= droid_idmap_llseek,
		.release	= droid_idmap_release,
	},
	[VNS_IDMAP_SETGROUPS] = {
		.owner		= THIS_MODULE,
		.open		= droid_idmap_setgroups_open,
		.read		= droid_idmap_read,
		.write		= droid_idmap_setgroups_write,
		.llseek		= droid_idmap_llseek,
		.release	= droid_idmap_release,
	},
};

typedef int (*droid_anon_inode_getfd_secure_fn)(const char *,
						const struct file_operations *,
						void *, int,
						const struct inode *);

/*
 * __nocfi: the only CFI-unsafe indirect call here (through
 * anon_inode_getfd_secure_fn, resolved by name since it can be trimmed from a
 * GKI export table). The callbacks above are real VFS callback targets and
 * keep ordinary CFI instrumentation, which is why this object is not in the
 * CFI-disabled list.
 */
long __nocfi vns_idmap_create_fd(pid_t pid, enum vns_idmap_kind kind)
{
	droid_anon_inode_getfd_secure_fn anon_inode_getfd_secure_fn;
	const struct file_operations *fops = &droid_idmap_fops[kind];
	static const char * const names[] = {
		[VNS_IDMAP_UID]		= "[vns_uid_map]",
		[VNS_IDMAP_GID]		= "[vns_gid_map]",
		[VNS_IDMAP_PROJID]	= "[vns_projid_map]",
		[VNS_IDMAP_SETGROUPS]	= "[vns_setgroups]",
	};
	struct file *file;
	struct inode *inode;
	int fd;

	if ((unsigned int)kind >= ARRAY_SIZE(droid_idmap_fops))
		return -EINVAL;

	/*
	 * anon_inode_getfd_secure() (or anon_inode_create_getfd()) is needed:
	 * plain anon_inode_getfd() shares a singleton inode, while the initial
	 * open and any magic-link reopen need a private inode to tag.
	 */
	anon_inode_getfd_secure_fn = (droid_anon_inode_getfd_secure_fn)
		shadow_hook_resolve("anon_inode_getfd_secure");
	if (!anon_inode_getfd_secure_fn)
		anon_inode_getfd_secure_fn = (droid_anon_inode_getfd_secure_fn)
			shadow_hook_resolve("anon_inode_create_getfd");
	if (!anon_inode_getfd_secure_fn)
		return -ENOENT;

	fd = anon_inode_getfd_secure_fn(names[kind], fops, NULL,
					O_RDWR | O_CLOEXEC, NULL);
	if (fd < 0)
		return fd;

	/*
	 * fget() on an fd this task just installed cannot fail in practice. If
	 * setup fails (-ENOMEM), return the fd anyway: every callback above
	 * checks the private_data-still-NULL case and fails safe with -EIO, so
	 * the fd is inert rather than a use-after-free hazard.
	 */
	file = fget(fd);
	if (!file)
		return fd;

	inode = file_inode(file);
	inode->i_fop = fops;
	inode->i_private = droid_idmap_pack(pid, kind);

	/* alloc_file_pseudo() does not call fops->open(); do the seq setup now. */
	droid_idmap_do_open(inode, file);
	fput(file);
	return fd;
}
