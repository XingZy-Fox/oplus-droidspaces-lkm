// SPDX-License-Identifier: GPL-2.0
/*
 * Lifecycle and registration glue for the vendored fs/overlayfs.
 *
 * fs/overlayfs is upstream's own out-of-tree-buildable filesystem, so the only
 * changes are: kmem_cache setup/teardown split out of module_init/exit into
 * vns_ovl_init()/vns_ovl_exit(), and no register_filesystem() at all (see
 * fs/overlayfs/super.c).
 *
 * Why hook get_fs_type() instead of register_filesystem(): the running kernel
 * may already have an "overlay" file_system_type (built-in or overlay.ko), so
 * register_filesystem(&vns_ovl_fs_type) would fail with -EBUSY, and
 * unregistering at unload could tear down whichever one won the race.
 *
 * Instead we hook get_fs_type(), the exported lookup mount(2) uses. For the
 * name "overlay" the hook hands out vns_ovl_fs_type unconditionally (no module
 * reference is taken against a real overlay.ko); every other name passes
 * through.
 *
 * vendor/fs/overlayfs/ is one copy of the upstream sources (from
 * android16-6.12) built across every KMI through the compatibility tiers in
 * glue/vendor_kernel_ovl_vfs_compat.{h,c} (OLD [5.10, 5.12), MID [5.12, 6.3),
 * NEW [6.3, 6.19)). Outside [5.10, 6.19) the vendored sources compile to
 * nothing and the hook must not be installed; that is not fatal.
 *
 * VNS_NO_OVERLAYFS builds the lite variant without the vendored overlayfs (some
 * vendor kernels trim the VFS exports it needs). vns_ovl_* then do not exist,
 * which takes the same stub branch as an unsupported kernel version.
 */
#include <linux/kernel.h>
#include <linux/fs.h>
#include <linux/module.h>
#include <linux/string.h>
#include <linux/version.h>

#include "../vendor/vendor_kernel.h"
#include "shadow_hook.h"
#include "lkm4ctr_log.h"

#if LINUX_VERSION_CODE >= KERNEL_VERSION(5, 10, 0) && \
    LINUX_VERSION_CODE < KERNEL_VERSION(6, 19, 0) && \
    !defined(VNS_NO_OVERLAYFS)

/*
 * Off by default. Taking over the global get_fs_type("overlay") is unnecessary
 * when the kernel already has overlayfs, and it competes with other VFS-level
 * modules (e.g. NoMount hijacking s_d_op / d_op / d_revalidate), producing
 * dentries whose d_op and d_fsdata disagree and a NULL deref in
 * ovl_dentry_revalidate_common. Enable it only when the running kernel has no
 * overlayfs:
 *
 *     insmod droidspaces_core.ko overlay_override=Y
 */
static bool droid_ovl_override_enabled;
module_param_named(overlay_override, droid_ovl_override_enabled, bool, 0644);
MODULE_PARM_DESC(overlay_override,
	"Take over get_fs_type(\"overlay\") with the vendored overlayfs (default: N). "
	"Enable only when the running kernel has no overlayfs of its own.");

static bool droid_ovl_ready;

/* Defined in vendor_kernel_ovl_vfs_compat.c: any VFS compat symbol failed. */
bool vns_ovl_vfs_compat_resolve_failed(void);

static struct file_system_type *(*droid_real_get_fs_type)(const char *name);

static struct file_system_type *droid_hook_get_fs_type(const char *name)
{
	if (!strcmp(name, "overlay")) {
		if (!try_module_get(vns_ovl_fs_type.owner))
			return NULL;
		return &vns_ovl_fs_type;
	}
	return droid_real_get_fs_type(name);
}

static const char * const droid_get_fs_type_names[] = {
	"get_fs_type",
	NULL,
};

static struct shadow_hook droid_get_fs_type_hook =
	SHADOW_HOOK(droid_get_fs_type_names, droid_hook_get_fs_type,
		    &droid_real_get_fs_type);

struct shadow_hook *vendor_kernel_overlay_hooks[] = {
	&droid_get_fs_type_hook,
	NULL,
};

int vns_overlay_init(void)
{
	int err;

	if (!droid_ovl_override_enabled) {
		LKM4CTR_INFO("vendor_kernel",
			     "vendored overlayfs override disabled (overlay_override=N); "
			     "get_fs_type(\"overlay\") resolves to the running kernel's own overlayfs");
		return 0;
	}

	/*
	 * If any compat VFS symbol failed to resolve, taking over is unsafe: the
	 * macro-form pointers would call NULL (oops), and same-name forwarders
	 * would silently no-op the VFS permission/attribute checks. Resolution
	 * failure itself stays non-fatal (the lite variant relies on that); only
	 * the takeover is refused.
	 */
	if (vns_ovl_vfs_compat_resolve_failed()) {
		LKM4CTR_INFO("vendor_kernel",
			     "overlayfs takeover refused: VFS compat symbols did not all resolve; "
			     "get_fs_type(\"overlay\") stays on the running kernel's overlayfs");
		return 0;
	}

	err = vns_ovl_init();
	if (err) {
		LKM4CTR_ERR("vendor_kernel", "failed to init vendored overlayfs (%d)", err);
		return err;
	}
	droid_ovl_ready = true;

	err = shadow_hook_install_all(vendor_kernel_overlay_hooks, "vendor_kernel_overlay");
	if (err < 0) {
		LKM4CTR_ERR("vendor_kernel", "failed to install get_fs_type() overlay override hook (%d)", err);
		vns_ovl_exit();
		droid_ovl_ready = false;
		return err;
	}
	LKM4CTR_INFO("vendor_kernel", "vendored overlayfs now handles every get_fs_type(\"overlay\") lookup");
	return 0;
}

void vns_overlay_exit(void)
{
	if (!droid_ovl_ready)
		return;

	shadow_hook_remove_all(vendor_kernel_overlay_hooks);
	vns_ovl_exit();
	droid_ovl_ready = false;
	LKM4CTR_INFO("vendor_kernel", "vendored overlayfs override removed");
}

size_t vns_overlay_diag_snprintf(char *buf, size_t buflen)
{
	if (!droid_ovl_ready)
		return scnprintf(buf, buflen,
				 "overlay_override: off (running kernel's overlayfs in use)\n");
	return scnprintf(buf, buflen, "overlay_override: on, overlay_mounts: %d\n",
			 atomic_read(&vns_ovl_mount_count));
}

#else /* no vendored overlayfs era */

int vns_overlay_init(void)
{
	LKM4CTR_INFO("vendor_kernel",
		     "vendored overlayfs is not supported on this kernel version; running kernel's own overlay implementation is used for \"mount -t overlay ...\"");
	return 0;
}

void vns_overlay_exit(void)
{
}

size_t vns_overlay_diag_snprintf(char *buf, size_t buflen)
{
	return scnprintf(buf, buflen, "overlay_mounts: unsupported\n");
}

#endif /* LINUX_VERSION_CODE in any vendored overlayfs era */
