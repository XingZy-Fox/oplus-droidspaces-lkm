// SPDX-License-Identifier: GPL-2.0
/*
 * droid_idmap_unlock.c - opt-in FS_ALLOW_IDMAP for filesystems that already
 * have idmapped-mount plumbing but do not advertise the flag in this kernel.
 *
 * On kernels < 6.3 without CONFIG_USER_NS, Droidspaces runs the vendored
 * user namespace core and mount_setattr(2) with MOUNT_ATTR_IDMAP reaches
 * can_idmap_mount(), which returns -EINVAL when fs_flags lacks FS_ALLOW_IDMAP.
 * Some Android 6.1 kernels (e.g. OPPO sm8650) ship f2fs without that flag,
 * so ":owner" bind mounts fail even though the generic VFS idmap path exists.
 *
 * The fix is an opt-in, reversible flag write on the named filesystems:
 *   - only active on kernels < 6.3 without a native userns core;
 *   - only touches filesystems listed in idmap_unlock_fs (default f2fs,ext4);
 *   - skips filesystems that already set FS_ALLOW_IDMAP;
 *   - restores the original fs_flags on vendor_kernel exit / unload.
 *
 * struct file_system_type is never const and normally lives in .data, so a
 * plain WRITE_ONCE is enough; set_memory_rw() is resolved by name and applied
 * first in case the object was placed in a read-only mapping. The page is
 * deliberately not re-protected afterwards: register_filesystem() writes
 * fs->next of an existing entry whenever another filesystem registers later.
 */
#include <linux/kernel.h>
#include <linux/module.h>
#include <linux/fs.h>
#include <linux/errno.h>
#include <linux/mutex.h>
#include <linux/slab.h>
#include <linux/string.h>
#include <linux/version.h>

#include "../vendor/vendor_kernel.h"
#include "shadow_hook.h"
#include "lkm4ctr_log.h"

#define DROID_IDMAP_UNLOCK_TAG		"vendor_kernel"
#define DROID_IDMAP_UNLOCK_MAX_FS	8
#define DROID_IDMAP_FSNAME_LEN		24

#ifndef FS_ALLOW_IDMAP
#define FS_ALLOW_IDMAP			32
#endif

#if LINUX_VERSION_CODE >= KERNEL_VERSION(5, 12, 0) && \
    LINUX_VERSION_CODE < KERNEL_VERSION(6, 3, 0)
#define DROID_IDMAP_UNLOCK_BUILT		1
#else
#define DROID_IDMAP_UNLOCK_BUILT		0
#endif

typedef int (*droid_set_memory_rw_fn)(unsigned long addr, int numpages);
typedef struct file_system_type *(*droid_get_fs_type_fn)(const char *name);

struct droid_idmap_fs_entry {
	struct file_system_type	*fs;
	char			name[DROID_IDMAP_FSNAME_LEN];
	int			old_flags;
	int			new_flags;
	bool			found;
	bool			native;
	bool			patched;
};

static char *idmap_unlock_fs = "f2fs,ext4";
module_param(idmap_unlock_fs, charp, 0444);
MODULE_PARM_DESC(idmap_unlock_fs,
		 "Comma-separated filesystems granted FS_ALLOW_IDMAP on kernels < 6.3 without native userns");

#if DROID_IDMAP_UNLOCK_BUILT
static DEFINE_MUTEX(droid_idmap_unlock_lock);
static struct droid_idmap_fs_entry droid_idmap_entries[DROID_IDMAP_UNLOCK_MAX_FS];
static int droid_idmap_entry_count;
static bool droid_idmap_active;
static bool droid_idmap_attempted;
static bool droid_idmap_set_rw_resolved;
static droid_set_memory_rw_fn droid_idmap_set_rw;
static droid_get_fs_type_fn droid_get_fs_type;

static void droid_idmap_clear_entries(void)
{
	int i;

	for (i = 0; i < droid_idmap_entry_count; i++) {
		if (droid_idmap_entries[i].fs && droid_idmap_entries[i].fs->owner)
			module_put(droid_idmap_entries[i].fs->owner);
		droid_idmap_entries[i].fs = NULL;
	}
	droid_idmap_entry_count = 0;
}

/*
 * __nocfi: the only CFI-unsafe indirect call here is into set_memory_rw(),
 * resolved by name because it is not exported on all GKI kernels.
 */
static void __nocfi droid_idmap_write_flags(struct file_system_type *fs, int flags)
{
	unsigned long addr = (unsigned long)&fs->fs_flags;
	unsigned long start = addr & PAGE_MASK;
	unsigned long end = (addr + sizeof(fs->fs_flags) - 1) & PAGE_MASK;
	unsigned int pages = (end - start) / PAGE_SIZE + 1;

	if (droid_idmap_set_rw)
		droid_idmap_set_rw(start, pages);
	WRITE_ONCE(fs->fs_flags, flags);
}

/* __nocfi: droid_get_fs_type is resolved by name and called indirectly. */
static struct file_system_type *__nocfi
droid_idmap_get_fs_type(const char *name)
{
	return droid_get_fs_type ? droid_get_fs_type(name) : NULL;
}
#endif /* DROID_IDMAP_UNLOCK_BUILT */

int vns_idmap_unlock_init(void)
{
#if !DROID_IDMAP_UNLOCK_BUILT
	return 0;
#else
	char *list, *tok, *cursor;
	int added = 0;

	mutex_lock(&droid_idmap_unlock_lock);
	if (droid_idmap_attempted) {
		mutex_unlock(&droid_idmap_unlock_lock);
		return 0;
	}
	droid_idmap_attempted = true;

	if (vns_native_userns_core_available()) {
		LKM4CTR_INFO(DROID_IDMAP_UNLOCK_TAG,
			     "idmap unlock skipped: native user namespace core present");
		mutex_unlock(&droid_idmap_unlock_lock);
		return 0;
	}
	if (!idmap_unlock_fs || !idmap_unlock_fs[0])
		idmap_unlock_fs = "f2fs,ext4";

	droid_idmap_set_rw = (droid_set_memory_rw_fn)
		shadow_hook_resolve("set_memory_rw");
	droid_idmap_set_rw_resolved = droid_idmap_set_rw != NULL;
	droid_get_fs_type = (droid_get_fs_type_fn)
		shadow_hook_resolve("get_fs_type");
	if (!droid_get_fs_type) {
		LKM4CTR_WARN(DROID_IDMAP_UNLOCK_TAG,
			     "idmap unlock skipped: get_fs_type not resolved");
		droid_idmap_attempted = false;
		mutex_unlock(&droid_idmap_unlock_lock);
		return 0;
	}

	list = kstrdup(idmap_unlock_fs, GFP_KERNEL);
	if (!list) {
		LKM4CTR_WARN(DROID_IDMAP_UNLOCK_TAG,
			     "idmap unlock failed: out of memory");
		droid_idmap_attempted = false;
		mutex_unlock(&droid_idmap_unlock_lock);
		return -ENOMEM;
	}
	for (cursor = list; cursor; ) {
		struct file_system_type *fs;
		struct droid_idmap_fs_entry *entry;
		char *comma = strchr(cursor, ',');
		int flags, new_flags;

		if (comma)
			*comma = '\0';
		tok = strim(cursor);
		cursor = comma ? comma + 1 : NULL;
		if (!tok[0])
			continue;
		if (droid_idmap_entry_count >= DROID_IDMAP_UNLOCK_MAX_FS) {
			LKM4CTR_WARN(DROID_IDMAP_UNLOCK_TAG,
				     "idmap unlock: too many filesystems, ignoring '%s'",
				     tok);
			continue;
		}

		fs = droid_idmap_get_fs_type(tok);
		entry = &droid_idmap_entries[droid_idmap_entry_count];
		memset(entry, 0, sizeof(*entry));
		strscpy(entry->name, tok, sizeof(entry->name));
		if (!fs) {
			entry->found = false;
			LKM4CTR_WARN(DROID_IDMAP_UNLOCK_TAG,
				     "idmap unlock: filesystem '%s' not registered",
				     entry->name);
			droid_idmap_entry_count++;
			continue;
		}

		flags = READ_ONCE(fs->fs_flags);
		entry->found = true;
		entry->old_flags = flags;
		if (flags & FS_ALLOW_IDMAP) {
			entry->native = true;
			entry->new_flags = flags;
			if (fs->owner)
				module_put(fs->owner);
			LKM4CTR_INFO(DROID_IDMAP_UNLOCK_TAG,
				     "idmap unlock: %s already sets FS_ALLOW_IDMAP (fs_flags=0x%x)",
				     entry->name, flags);
			droid_idmap_entry_count++;
			continue;
		}

		new_flags = flags | FS_ALLOW_IDMAP;
		droid_idmap_write_flags(fs, new_flags);
		entry->new_flags = READ_ONCE(fs->fs_flags);
		entry->fs = fs;
		entry->patched = true;
		added++;
		LKM4CTR_INFO(DROID_IDMAP_UNLOCK_TAG,
			     "idmap unlock: %s fs_flags 0x%x -> 0x%x (FS_ALLOW_IDMAP), set_memory_rw=%s",
			     entry->name, flags, entry->new_flags,
			     droid_idmap_set_rw_resolved ? "yes" : "no");
		droid_idmap_entry_count++;
	}
	kfree(list);

	droid_idmap_active = true;
	LKM4CTR_INFO(DROID_IDMAP_UNLOCK_TAG,
		     "idmap unlock active: %d filesystem(s) patched", added);
	mutex_unlock(&droid_idmap_unlock_lock);
	return 0;
#endif
}

void vns_idmap_unlock_exit(void)
{
#if !DROID_IDMAP_UNLOCK_BUILT
	return;
#else
	int i;

	mutex_lock(&droid_idmap_unlock_lock);
	if (!droid_idmap_attempted) {
		mutex_unlock(&droid_idmap_unlock_lock);
		return;
	}
	for (i = 0; i < droid_idmap_entry_count; i++) {
		struct droid_idmap_fs_entry *entry = &droid_idmap_entries[i];

		if (!entry->patched || !entry->fs)
			continue;
		droid_idmap_write_flags(entry->fs, entry->old_flags);
		LKM4CTR_INFO(DROID_IDMAP_UNLOCK_TAG,
			     "idmap unlock: restored %s fs_flags 0x%x -> 0x%x",
			     entry->name, entry->new_flags,
			     READ_ONCE(entry->fs->fs_flags));
	}
	droid_idmap_clear_entries();
	droid_idmap_active = false;
	droid_idmap_attempted = false;
	droid_get_fs_type = NULL;
	mutex_unlock(&droid_idmap_unlock_lock);
#endif
}

size_t vns_idmap_unlock_diag_snprintf(char *buf, size_t buflen)
{
#if !DROID_IDMAP_UNLOCK_BUILT
	return scnprintf(buf, buflen,
			 "active: no\nsupported: no (kernel outside [5.12, 6.3) at build time)\n");
#else
	size_t pos = 0;
	int i, patched = 0;

	mutex_lock(&droid_idmap_unlock_lock);
	for (i = 0; i < droid_idmap_entry_count; i++)
		if (droid_idmap_entries[i].patched)
			patched++;
	pos += scnprintf(buf + pos, pos < buflen ? buflen - pos : 0,
			 "active: %s\nconfigured: %s\nset_memory_rw: %s\npatched: %d\n",
			 droid_idmap_active ? "yes" : "no",
			 idmap_unlock_fs ? idmap_unlock_fs : "(null)",
			 droid_idmap_set_rw_resolved ? "resolved" : "unresolved",
			 patched);
	for (i = 0; i < droid_idmap_entry_count; i++) {
		struct droid_idmap_fs_entry *entry = &droid_idmap_entries[i];

		pos += scnprintf(buf + pos, pos < buflen ? buflen - pos : 0,
				 "%s: found=%s native=%s patched=%s old=0x%x now=0x%x\n",
				 entry->name,
				 entry->found ? "yes" : "no",
				 entry->native ? "yes" : "no",
				 entry->patched ? "yes" : "no",
				 entry->old_flags, entry->new_flags);
	}
	mutex_unlock(&droid_idmap_unlock_lock);
	return pos;
#endif
}
