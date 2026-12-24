#!/usr/bin/env python3
"""Remove vkms's dependency on DEBUG_FS-only drm symbols.

Why it is needed
----------
In `drivers/gpu/drm/Makefile`:

    drm-$(CONFIG_DEBUG_FS) += drm_debugfs.o drm_debugfs_crc.o

So `drm_debugfs_create_files()` and `drm_crtc_add_crc_entry()` **exist only
in kernels with CONFIG_DEBUG_FS=y**. GKI's gki_defconfig does not enable DEBUG_FS explicitly
(it has no default), so many devices have n: on those kernels the two symbols do not exist
and vkms fails with "Unknown symbol". GKI's CONFIG_DRM=y is built in, so
this has nothing to do with drm load order.

vkms uses them in different places across kernel versions:

    5.10     one CRC report in vkms_composer.c; no debugfs config display
    5.15+    CRC report in vkms_composer.c + debugfs config display in vkms_drv.c

So each patch point is judged by "**does this version use the symbol**":
  - the file does not contain the symbol   -> nothing to do, success
  - symbol present, call shape matches     -> replace
  - symbol present, shape does not match   -> fail (non-zero, the build script does not ship it)
    This matters: better not to ship than to ship a vkms that "builds but cannot load".

Both are debug-only: CRC is for tools like igt, debugfs prints the vkms config
to debugfs. Containers need the render node /dev/dri/renderD128, unrelated to both.

The third place (drmm_crtc_init_with_planes)
-----------------------------------
6.12 Xiaomi kernels (issue #3 K90PM / #4 OnePlus 15) do not export this symbol and vkms fails to load.
replaced with `drm_crtc_init_with_planes`:

  * **identical** signatures (both variadic: ... funcs, const char *name, ...),
    both EXPORT_SYMBOL in drm_crtc.c of upstream 6.12, a drop-in replacement;
  * the only semantic difference is cleanup: the drmm_ variant registers devres cleanup, the other relies
    on the caller. The vkms CRTC is on drm_mode_config's crtc_list and
    drm_mode_config_cleanup() calls drm_crtc_cleanup() for all of them, so nothing leaks;
  * vendors usually trim the newer drmm_ one; the old variant is mostly still exported.
"""

import sys as _sys
from pathlib import Path as _Path
_sys.path.insert(0, str(_Path(__file__).resolve().parent))
from i18n import t  # noqa: E402

import re
import sys
import pathlib

COMPOSER = "vkms_composer.c"
DRV = "vkms_drv.c"

CRC_SYM = "drm_crtc_add_crc_entry"
DBG_SYM = "drm_debugfs_create_files"


def patch_composer(root: pathlib.Path) -> bool:
    p = root / COMPOSER
    if not p.exists():
        print(t("file_missing", name=COMPOSER))
        return True

    s = p.read_text(encoding="utf-8", errors="replace")
    if "VKMS_CRC_DISABLED" in s:
        print(t("already_patched", name=COMPOSER))
        return True
    if CRC_SYM not in s:
        print(t("sym_unused", name=COMPOSER, sym=CRC_SYM))
        return True

    old = ("\twhile (frame_start <= frame_end)\n"
           f"\t\t{CRC_SYM}(crtc, true, frame_start++, &crc32);")
    new = """	/*
	 * [VKMS_CRC_DISABLED] drm_crtc_add_crc_entry() is provided by drm_debugfs_crc.o,
	 * which is built only with CONFIG_DEBUG_FS=y. Real devices often have it off, and the missing
	 * symbol would stop all of vkms from loading. CRC is only for debug tools, so drop the report
	 * and keep the count so the variable is still used.
	 */
	while (frame_start <= frame_end)
		frame_start++;"""

    if old not in s:
        # Fallback: replace the whole line containing the symbol with a counter increment, keeping the indentation
        pat = re.compile(r"^(\s*)" + re.escape(CRC_SYM) + r"\(.*$", re.M)
        m = pat.search(s)
        if not m:
            print(t("crc_no_callsite", name=COMPOSER, sym=CRC_SYM))
            return False
        s = pat.sub(
            lambda mm: (mm.group(1) + "/* [VKMS_CRC_DISABLED] 见 patch_vkms_debugfs.py */\n"
                        + mm.group(1) + "frame_start++;"), s, count=1)
    else:
        s = s.replace(old, new, 1)

    p.write_text(s, encoding="utf-8", newline="\n")
    print(t("crc_removed", name=COMPOSER))
    return True


def patch_drv(root: pathlib.Path) -> bool:
    p = root / DRV
    if not p.exists():
        print(t("file_missing", name=DRV))
        return True

    s = p.read_text(encoding="utf-8", errors="replace")
    if "VKMS_DEBUGFS_DISABLED" in s:
        print(t("already_patched", name=DRV))
        return True
    if DBG_SYM not in s:
        print(t("sym_unused", name=DRV, sym=DBG_SYM))
        return True

    old = (f"\tdrm_debugfs_create_files(vkms_config_debugfs_list, ARRAY_SIZE(vkms_config_debugfs_list),\n"
           "\t\t\t\t minor->debugfs_root, minor);")
    new = """	/*
	 * [VKMS_DEBUGFS_DISABLED] drm_debugfs_create_files() is likewise provided by
	 * drm_debugfs.o, built only with CONFIG_DEBUG_FS=y. Drop the call but
	 * keep the function (the debugfs callback pointer of drm_minor still references it).
	 *
	 * Keep one reference to the list itself, or vkms_config_debugfs_list becomes an unused
	 * static const and -Wunused-const-variable warns.
	 */
	(void)minor;
	(void)vkms_config_debugfs_list;"""

    if old not in s:
        print(t("dbg_shape_mismatch", name=DRV, sym=DBG_SYM))
        return False

    s = s.replace(old, new, 1)
    p.write_text(s, encoding="utf-8", newline="\n")
    print(t("dbg_removed", name=DRV))
    return True


CRTC_SYM_DRMM = "drmm_crtc_init_with_planes"
CRTC_SYM_PLAIN = "drm_crtc_init_with_planes"
CRTC_FILE = "vkms_crtc.c"


def patch_crtc(root: pathlib.Path) -> bool:
    """Replace drmm_crtc_init_with_planes with drm_crtc_init_with_planes.

    Same signature (both variadic), both EXPORT_SYMBOL upstream, so purely a rename.
    Vendor kernels often trim only the newer drmm_ variant.
    """
    p = root / CRTC_FILE
    if not p.exists():
        print(t("file_missing", name=CRTC_FILE))
        return True

    s = p.read_text(encoding="utf-8", errors="replace")
    if "VKMS_CRTC_NODRMM" in s:
        print(t("already_patched", name=CRTC_FILE))
        return True
    if CRTC_SYM_DRMM not in s:
        print(t("sym_unused", name=CRTC_FILE, sym=CRTC_SYM_DRMM))
        return True

    n = s.count(CRTC_SYM_DRMM + "(")
    if n == 0:
        print(t("sym_unused", name=CRTC_FILE, sym=CRTC_SYM_DRMM))
        return True

    # Put the comment on its own line before the call statement (not between "ret = " and the function name;
    # that is legal but splits the assignment over two lines and reads badly).
    out = []
    for line in s.split("\n"):
        if CRTC_SYM_DRMM + "(" in line:
            indent = line[:len(line) - len(line.lstrip())]
            out.append(indent + "/* [VKMS_CRTC_NODRMM] 厂商内核可能未导出 drmm_ 版；")
            out.append(indent + " * 两者签名相同（都 variadic），改用非 drmm 版。 */")
            out.append(line.replace(CRTC_SYM_DRMM + "(", CRTC_SYM_PLAIN + "("))
        else:
            out.append(line)
    s = "\n".join(out)

    p.write_text(s, encoding="utf-8", newline="\n")
    print(f"    {CRTC_FILE}: {CRTC_SYM_DRMM} -> {CRTC_SYM_PLAIN} ({n} 处)")
    return True


def main() -> int:
    root = pathlib.Path(sys.argv[1] if len(sys.argv) > 1 else ".")
    if not root.is_dir():
        print(t("dir_missing", path=root))
        return 1
    ok1 = patch_composer(root)
    ok2 = patch_drv(root)
    ok3 = patch_crtc(root)
    return 0 if (ok1 and ok2 and ok3) else 1


if __name__ == "__main__":
    sys.exit(main())