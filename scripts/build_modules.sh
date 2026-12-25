#!/bin/bash
# Build all modules for this KMI inside the DDK container.
#
# Core rule: every KMI uses driver sources from **its own kernel tree**.
#
#     vkms is an ordinary in-tree driver and macvlan is copied from the tree into core; APIs change between versions
#     (net_device fields, drm_gem_shmem interfaces, when the drmm_ family appeared...).
#     Building 5.10 against a 6.1 copy is bound to miss fields. The DDK kdir is a full kernel source tree,
#     so using its drivers/ sources naturally matches the version.
#
#     The droidspaces_core / ip6nat / devtmpfs / cgroup components are our own
#     implementations (no matching standalone driver in the kernel); cross-version failures are acceptable: warn and continue.
#
# Usage: build_modules.sh <KMI> <KDIR> <WORKSPACE> <OUT>
set -uo pipefail

KMI="${1:?KMI}"
KDIR="${2:?KDIR}"
WS="${3:?WORKSPACE}"
OUT="${4:?OUT}"
NPROC="$(nproc 2>/dev/null || echo 4)"

mkdir -p "$OUT"
FAILED=()

# Build-time message directory. After i18n.sh all output follows LKM4CTR_LANG / LANG,
# English by default. The sentences are printf format strings; variables are substituted at the call site.
# $WS was assigned from $3 above, use it directly; deriving the path from $0 is wrong under symlinks.
[ -f "$WS/scripts/i18n.sh" ] && . "$WS/scripts/i18n.sh"

log() { echo ">>> $*"; }
warn() { echo "::warning::$*"; FAILED+=("$*"); }

# The hk engine is shared source (the repository keeps only src/hk/), but a kbuild M= build
# only accepts objects inside the module directory and cannot reference ../*.o. So the sources are copied into the module
# directory before building and removed with the .o cleanup afterwards (see .gitignore).
stage_common() {
    local src="$1"
    rm -rf "$src/hk"
    cp -r "$WS/src/hk" "$src/hk"
}


# ---------------------------------------------------------------------------
# Symbol type self-check: a symbol defined as OBJECT (data) in the module must not be referenced by CALL26 (function call)
#
# This is the signature of the v0.1.15 panic: kallrecon_klp is really a function pointer variable,
# but common.c declared it as a function. Same name, so linking succeeds, but at runtime execution jumps to
# the address of that data variable, corrupts kernel memory and crashes tens of ms later on an unrelated path.
#
# Static type checks cannot see this across translation units; only the relocation types of the final artifact reveal it.
# ---------------------------------------------------------------------------
reloc_audit() {
    local ko="$1" objf callf bad
    command -v readelf >/dev/null 2>&1 || return 0
    objf=$(mktemp); callf=$(mktemp)
    readelf -sW "$ko" 2>/dev/null | awk '$4=="OBJECT"{print $8}' | sort -u > "$objf"
    readelf -rW "$ko" 2>/dev/null | awk '$3=="R_AARCH64_CALL26"{print $5}' | sort -u > "$callf"
    bad=$(comm -12 "$objf" "$callf" 2>/dev/null)
    rm -f "$objf" "$callf"
    if [ -n "$bad" ]; then
        warn "$(printf "$B_RELOC_C" "$(basename "$ko")")"
        printf '%s
' "$bad" | while read -r x; do warn "        $x"; done
        return 1
    fi
    return 0
}


# The DDK kdir may hold only vmlinux/symvers with sources elsewhere; try both places
KSRC=""
for c in "$KDIR" "$KDIR/../src" "/opt/ddk/src/$KMI" "/opt/ddk/kernel/$KMI"; do
    if [ -d "$c/drivers/gpu/drm" ] || [ -d "$c/drivers/net" ]; then
        KSRC="$c"; break
    fi
done

log "KMI=$KMI"
log "KDIR=$KDIR"

# ---------------------------------------------------------------------------
# Stack protector guard mode: must match the target kernel, or the module will not load at all
#
# arm64 has two modes:
#     CONFIG_STACKPROTECTOR_PER_TASK=y  the canary lives in task_struct, addressed
#                                                                           relative to sp_el0+offset, and **needs no**
#                                                                           global symbol.
#     otherwise                          the module references the global __stack_chk_guard.
#
# arch/arm64/kernel/process.c of 5.10 GKI says it clearly:
#   #if defined(CONFIG_STACKPROTECTOR) && !defined(CONFIG_STACKPROTECTOR_PER_TASK)
#   EXPORT_SYMBOL(__stack_chk_guard);
#   #endif
# That is, on real devices (PER_TASK=y) **the exported symbols do not include __stack_chk_guard**.
#
# If the DDK's 5.10 tree cannot detect sysreg support (old clang lacking
# -mstack-protector-guard=sysreg), it falls back to global mode and the .ko carries
# this symbol, so on devices every insmod reports "Unknown symbol __stack_chk_guard".
#
# When the tree is not in PER_TASK mode, disable the stack protector for this module: no canary, but it loads.
# In PER_TASK mode leave it as is (kbuild adds the sysreg options itself).
# ---------------------------------------------------------------------------
GUARD_CFLAGS=""
GUARD_MODE="per-task"
CFG=""
for c in "$KDIR/.config" "$KDIR/out/.config"; do
    [ -f "$c" ] && { CFG="$c"; break; }
done
if [ -n "$CFG" ]; then
    if ! grep -qx 'CONFIG_STACKPROTECTOR_PER_TASK=y' "$CFG"; then
        GUARD_CFLAGS="-fno-stack-protector"
        GUARD_MODE="global->disabled"
    fi
    log "$(printf "$B_STACK_PROBE" "$GUARD_MODE" "${GUARD_CFLAGS:-$B_NONE}")"
else
    warn "$(printf "$B_NO_CONFIG" "$KDIR")"
fi

if [ -n "$KSRC" ]; then
    log "$B_SRC_TREE=$KSRC"
    log "  vkms:    $([ -d "$KSRC/drivers/gpu/drm/vkms" ] && echo "$B_HAVE" || echo "$B_ABSENT")"
    log "  macvlan: $([ -f "$KSRC/drivers/net/macvlan.c" ] && echo "$B_HAVE" || echo "$B_ABSENT")"
else
    warn "$B_NO_KSRC"
fi

# Turn a set of .c files into a Makefile of the form obj-m := <mod>.o
gen_makefile() {
    local dir="$1" mod="$2" extra_cflags="${3:-}"
    local objs count single
    objs="$(cd "$dir" && ls ./*.c 2>/dev/null | sed 's#^\./##; s#\.c$#.o#' | tr '\n' ' ')"
    count="$(cd "$dir" && ls ./*.c 2>/dev/null | wc -l)"
    single="$(echo "$objs" | awk '{print $1}')"
    {
        echo "obj-m := $mod.o"
        # For a single source file named like the module (macvlan.c -> macvlan.o) you **must not** write
        # "<mod>-y := <mod>.o": kbuild reports
        #   Circular <mod>.o <- <mod>.o dependency dropped
        # and then ld cannot find the object. Let kbuild derive it from <mod>.c.
        if [ "$count" -gt 1 ]; then
            echo "$mod-y := $objs"
        elif [ "$single" != "$mod.o" ]; then
            # Multiple sources, or file name differs from module name (vkms_drv.c -> vkms.o): list explicitly
            echo "$mod-y := $objs"
        fi
        [ -n "$extra_cflags" ] && echo "ccflags-y += $extra_cflags"
    } > "$dir/Makefile"
}

# ---------------------------------------------------------------------------
# 2) vkms: in-tree sources + DRIVER_RENDER patch
#
# Upstream vkms has no DRIVER_RENDER in driver_features, so drm_dev_register() does not
# allocate a render minor: there is a card but no /dev/dri/renderD*. Wayland
# compositors (gbm_create_device + drmOpenRender) need exactly the render node.
# ---------------------------------------------------------------------------
log "=== vkms @ $KMI ==="
SKIP_VKMS=0
DST=/tmp/mod-vkms
rm -rf "$DST"; mkdir -p "$DST"
if [ -n "$KSRC" ] && [ -d "$KSRC/drivers/gpu/drm/vkms" ]; then
    cp -a "$KSRC/drivers/gpu/drm/vkms/". "$DST/" 2>/dev/null || true
    # We generate the Makefile; the in-tree one has the obj-$(CONFIG_DRM_VKMS) form
    rm -f "$DST/Makefile" "$DST/Kconfig"

    # The DRIVER_RENDER patch lives in a separate script. A regex in an inline heredoc is easily
    # eaten by shell escaping: the [^,newline] class was once written with a real newline,
    # the regex broke, the patch silently did not apply and vkms had a card but no render node.
    if ! grep -q 'DRIVER_RENDER' "$DST/vkms_drv.c" 2>/dev/null; then
        if ! python3 "$WS/scripts/patch_vkms_driver_features.py" "$DST/vkms_drv.c"; then
            warn "$(printf "$B_VKMS_DR_PATCH" "$KMI")"
        fi
    fi
    # Double check: do not ship if unpatched. vkms without DRIVER_RENDER only creates a card
    # with no render node and is useless to a Wayland compositor
    if ! grep -q 'DRIVER_RENDER' "$DST/vkms_drv.c" 2>/dev/null; then
        warn "$(printf "$B_VKMS_NO_DR" "$KMI")"
        SKIP_VKMS=1
    fi

    # drm_debugfs_create_files / drm_crtc_add_crc_entry come from
    # drm-$(CONFIG_DEBUG_FS). The GKI gdefconfig does not enable DEBUG_FS and
    # many devices have it off; on those kernels the two symbols do not exist and vkms fails with
    # "Unknown symbol" (seen on 5.10.269-gki).
    # Both are debug-only features; removing them does not affect the render node.
    if ! python3 "$WS/scripts/patch_vkms_debugfs.py" "$DST"; then
        warn "$(printf "$B_VKMS_DEBUGFS" "$KMI")"
        SKIP_VKMS=1
    fi

    log "  driver_features: $(grep -h 'driver_features' "$DST/vkms_drv.c" 2>/dev/null | head -1 | tr -s ' ')"

    if [ "${SKIP_VKMS:-0}" = "1" ]; then
        warn "$(printf "$B_VKMS_PATCH_NOEFF" "$KMI")"
    else
        gen_makefile "$DST" vkms "-DCONFIG_DRM_VKMS=1"
        if make -C "$KDIR" M="$DST" KCFLAGS="$GUARD_CFLAGS" modules -j"$NPROC"; then
            cp "$DST/vkms.ko" "$OUT/vkms-$KMI.ko" && log "  [OK]"
        else
            warn "vkms @ $KMI"
        fi
    fi
else
    warn "$(printf "$B_VKMS_NO_SRC" "$KMI")"
fi

# ---------------------------------------------------------------------------
# 4) droidspaces_core: in-repo components merged into one module
#
# One load, one hk engine, one vermagic. Component table:
#   lkm4ctr / pids / cpu / uart_guard / devtmpfs / ip6nat / macvlan
# Each component initialises independently and only degrades on failure; component_blacklist=pids,cpu
# skips components at load time. Sources are flattened into the stage directory: kbuild M= only takes objects
# inside the module directory, and -include also relies on the headers sitting next to the .c files.
# ---------------------------------------------------------------------------
log "=== droidspaces_core @ $KMI ==="
DST=/tmp/mod-core
rm -rf "$DST"; mkdir -p "$DST"
for d in core cgroup_limits devtmpfs ip6nat; do
    for f in "$WS/src/$d"/*.c "$WS/src/$d"/*.h; do
        [ -f "$f" ] && cp "$f" "$DST/"
    done
done
cp "$WS/src/core/Makefile" "$DST/Makefile"
cp -r "$WS/src/hk" "$DST/hk"
# lkm4ctr's vendor/ and glue/ are merged in as a whole; its own hk objects are not built,
# glue/hk uses this repository's hk headers (the only engine is src/hk).
mkdir -p "$DST/lkm4ctr"
cp -a "$WS/src/native/lkm4ctr/vendor" "$DST/lkm4ctr/"
cp -a "$WS/src/native/lkm4ctr/glue" "$DST/lkm4ctr/"
rm -rf "$DST/lkm4ctr/glue/hk"
cp -r "$WS/src/hk" "$DST/lkm4ctr/glue/hk"
# macvlan is taken from the matching kernel tree, rewritten for vendor
# kernels and built as a component of droidspaces_core.
if [ -n "$KSRC" ] && [ -f "$KSRC/drivers/net/macvlan.c" ]; then
    cp "$KSRC/drivers/net/macvlan.c" "$DST/"
    if [ -f "$WS/scripts/patch_macvlan.py" ]; then
        python3 "$WS/scripts/patch_macvlan.py" "$DST/macvlan.c" || \
            warn "$(printf "$B_MACVLAN_REWRITE" "$KMI")"
    fi
else
    warn "$(printf "$B_MACVLAN_NO_SRC" "$KMI")"
fi
if make -C "$KDIR" M="$DST" KCFLAGS="$GUARD_CFLAGS" modules -j"$NPROC"; then
    if [ -f "$DST/droidspaces_core.ko" ]; then
        cp "$DST/droidspaces_core.ko" "$OUT/droidspaces_core-$KMI.ko"
        # Symbol type self-check: stops problems such as "function pointer variable declared as a function",
        # where the name matches but the runtime meaning is completely wrong
        if ! reloc_audit "$OUT/droidspaces_core-$KMI.ko"; then
            warn "$(printf "$B_DLM_AUDIT" "droidspaces_core" "$KMI")"
            rm -f "$OUT/droidspaces_core-$KMI.ko"
        else
            log "  [OK]"
        fi
    else
        warn "$(printf "$B_DLM_NOPROD" "droidspaces_core" "$KMI")"
    fi
else
    warn "droidspaces_core @ $KMI"
fi
rm -rf "$DST"

# ---------------------------------------------------------------------------
# mali_nsfix: make the Mali kbase driver usable inside a PID namespace
#
# kbase_create_context() calls find_get_pid() with task_struct->tgid (the init ns value),
# but find_get_pid -> find_vpid looks it up in the caller's ns; inside a container they differ, lookup fails
# and GPU context creation is refused (-ESRCH, "Failed to get pid pointer").
# This module kprobes find_get_pid and, when the caller is inside a mali_kbase* module, returns the caller's own
# group_leader, which is what host processes get anyway, so it is a no-op for Android.
#
# Experimental: build only, not part of the completeness assertion; a failure warns without blocking the release.
# ---------------------------------------------------------------------------
log "=== mali_nsfix @ $KMI ==="
# Whether the ftrace backend compiles depends on the build tree's config. The DDK is the build tree while the device kernel
# is built by the vendor; configs may differ, so print the actual values here.
# CONFIG_DYNAMIC_FTRACE_WITH_REGS decides whether struct ftrace_regs / ftrace_get_regs
# exist; without it the whole ftrace path is #if'd out and only kprobe remains.
if [ -f "$KDIR/.config" ]; then
    _ft=$(grep -E '^#? ?CONFIG_(DYNAMIC_FTRACE|DYNAMIC_FTRACE_WITH_REGS|FUNCTION_TRACER|HAVE_DYNAMIC_FTRACE_WITH_REGS)' "$KDIR/.config" 2>/dev/null | tr '\n' ' ')
    log "  ftrace config: ${_ft:-未找到相关项}"
else
    log "  ftrace config: 无 $KDIR/.config"
fi

MN="$WS/src/mali_nsfix"
if [ -d "$MN" ]; then
    find "$MN" -name '*.o' -delete 2>/dev/null || true
    find "$MN" -name '.*.cmd' -delete 2>/dev/null || true
    find "$MN" -name '*.ko' -delete 2>/dev/null || true
    rm -f "$MN"/modules.order "$MN"/Module.symvers 2>/dev/null || true
    if make -C "$KDIR" M="$MN" KCFLAGS="$GUARD_CFLAGS" modules -j"$NPROC"; then
        if [ -f "$MN/mali_nsfix.ko" ]; then
            cp "$MN/mali_nsfix.ko" "$OUT/mali_nsfix-$KMI.ko" && log "  [OK]"
        else
            warn "$(printf "$B_MALI_NOPROD" "$KMI")"
        fi
    else
        warn "$(printf "$B_MALI_FAIL" "$KMI")"
    fi
    find "$MN" -name '*.o' -delete 2>/dev/null || true
    find "$MN" -name '.*.cmd' -delete 2>/dev/null || true
    find "$MN" -name '*.ko' -delete 2>/dev/null || true
    rm -f "$MN"/modules.order "$MN"/Module.symvers 2>/dev/null || true
else
    warn "$(printf "$B_MALI_NOSRC" "$KMI")"
fi



# ---------------------------------------------------------------------------
# midas_nsfix: keep the OnePlus oplus_bsp_midas cpufreq accounting hook from
# dereferencing a NULL task inside a PID namespace
#
# oplus_bsp_midas registers midas_record_task_times() on the
# android_vh_cpufreq_acct_update_power vendor hook (called from the timer-tick
# accounting path). For a new table entry it calls
# find_task_by_vpid(task_tgid_nr(p)): the number is an init-ns tgid, but the
# lookup runs in current's active namespace. When a container process is being
# accounted, the lookup returns NULL and the vendor code dereferences it.
# This module kprobes find_task_by_vpid() and, for oplus_bsp_midas callers,
# returns the accounting task's group leader instead - the same task the host
# lookup gets.
#
# Experimental: build only, not part of the completeness assertion; a failure
# warns without blocking the release.
# ---------------------------------------------------------------------------
log "=== midas_nsfix @ $KMI ==="
MDIR="$WS/src/midas_nsfix"
if [ -d "$MDIR" ]; then
    find "$MDIR" -name '*.o' -delete 2>/dev/null || true
    find "$MDIR" -name '.*.cmd' -delete 2>/dev/null || true
    find "$MDIR" -name '*.ko' -delete 2>/dev/null || true
    rm -f "$MDIR"/modules.order "$MDIR"/Module.symvers 2>/dev/null || true
    if make -C "$KDIR" M="$MDIR" KCFLAGS="$GUARD_CFLAGS" modules -j"$NPROC"; then
        if [ -f "$MDIR/midas_nsfix.ko" ]; then
            cp "$MDIR/midas_nsfix.ko" "$OUT/midas_nsfix-$KMI.ko" && log "  [OK]"
        else
            warn "$(printf "$B_MIDAS_NOPROD" "$KMI")"
        fi
    else
        warn "$(printf "$B_MIDAS_FAIL" "$KMI")"
    fi
    find "$MDIR" -name '*.o' -delete 2>/dev/null || true
    find "$MDIR" -name '.*.cmd' -delete 2>/dev/null || true
    find "$MDIR" -name '*.ko' -delete 2>/dev/null || true
    rm -f "$MDIR"/modules.order "$MDIR"/Module.symvers 2>/dev/null || true
else
    warn "$(printf "$B_MIDAS_NOSRC" "$KMI")"
fi

# ---------------------------------------------------------------------------
# Slim the artifacts: only drop debug info with -g
#
# Most of a .ko is debug_info: devtmpfs_lkm.ko measured 1,294,032 B -> 186,536 B
# (-85.6%). Loading does not need it, yet it made per-KMI packages 8-10 MB and the combined one 64.8 MB.
#
# Use -g rather than --strip-unneeded: keep .symtab, still needed by the symbol self-check (nm -u),
# the relocation audit (readelf -r) and the symcheck lists; the difference is about 3%.
#
# With LKM_KEEP_DBG=1 an unstripped debug copy is saved too (extension .ko.debug,
# not matched by the *.ko glob or the packaging find -name '*.ko').
# ---------------------------------------------------------------------------
strip_products() {
    local ko tool before after
    tool=""
    for c in llvm-strip strip; do
        command -v "$c" >/dev/null 2>&1 && { tool="$c"; break; }
    done
    if [ -z "$tool" ]; then
        warn "no strip tool (llvm-strip/strip) in PATH; shipping unstripped .ko"
        return 0
    fi
    log "=== strip @ $KMI (tool: $tool) ==="
    for ko in "$OUT"/*-"$KMI".ko; do
        [ -f "$ko" ] || continue
        before=$(wc -c < "$ko")
        if [ "${LKM_KEEP_DBG:-0}" = "1" ]; then
            mkdir -p "$OUT/dbg"
            cp "$ko" "$OUT/dbg/$(basename "$ko" .ko).ko.debug"
        fi
        "$tool" -g "$ko"
        after=$(wc -c < "$ko")
        echo "  [STRIP] $(basename "$ko"): $before -> $after"
    done
}
strip_products

# ---------------------------------------------------------------------------
# Artifact symbol self-check
#
# Finding a missing symbol only after installation is the costliest failure: the user sees just
# "unknown symbol in module" and we get no signal at all. So check here for symbols known to be
# absent on some kernels and report them in CI.
#
# Known list (grouped by origin):
#
# A. Kernel config differences (not trimming)
#     __stack_chk_guard      5.10 GKI is in PER_TASK mode, no global symbol
#                                                   -> avoided at build time with -fno-stack-protector
#     cgroup_rm_cftypes      exists in 5.10 without EXPORT_SYMBOL_GPL (added in 6.1)
#                                                   -> cpu_mod/pids_mod resolve it at runtime with cpu_ksym()
#     drm_crtc_add_crc_entry a module dependency on drm.ko, missing if load order is wrong
#                                                   -> patch_vkms_debugfs.py removes the call
#   drmm_crtc_init_with_planes
#                                                   6.12 vendor kernels (Xiaomi) only trimmed the newer drmm_ variant
#                                                   -> switch to drm_crtc_init_with_planes, same signature
#                                                   (both variadic, both EXPORT_SYMBOL upstream)
#                                                  measured: K90PM / OnePlus 15 / 6.12.23-android16-5
#
# B. CONFIG_TRIM_UNUSED_KSYMS kind (vendors keep only exports used by in-tree modules)
#     All of the following are resolved at runtime via VNS_OVL_VFS_COMPAT_LIST + shadow_hook_resolve
#     or same-name forwarding functions (/glue/vendor_kernel_ovl_vfs_compat.c):
#
#   file_remove_privs / seq_escape_mem / kill_pid
#             from the vendored overlayfs and diag paths. Measured on Meizu 21 Pro /
#       Flyme 12.7 / 6.1.25-android14-11（issue #2）。
#   path_put / kern_path
#             used for path lookup by cgroup throttling.
#   ip_check_defrag / __netif_rx / ndo_dflt_fdb_dump
#             IPv4/netdev symbols referenced when macvlan is built from tree sources.
#             Note __netif_rx left mainline after 5.18: seeing it means
#             the build tree is older than the target kernel, and such symbols can never resolve on the target.
#   get_next_ino
#             used by mqueue / diagfs. Trimmed by 6.12 vendor kernels (issue #3 / #4).
#             -> listed in all three lists + same-name forwarding functions
#   cgroup_add_dfl_cftypes
#             used by the merged droidspaces_core (pids / cpu components). Formerly called directly, not exported on 6.12
#             (issue #3 / #4) -> now via cpu_ksym() / kallrecon_klp()
#   __dev_forward_skb / dev_forward_skb / dev_mc_add_excl / dev_uc_add_excl
#   eth_header_cache / eth_header_cache_update
#             used by macvlan. 6.12 does not even export dev_forward_skb, so renaming does not help
#             -> same-name forwarding functions + runtime resolution (MACVLAN_SYMRES shim)
#   backing_file_user_path
#             reported missing on a 6.12 device (issue #3 / #4), but the only call site is
#             inside a #if >= 6.18 branch: contradiction unresolved, listed as "possibly trimmed" for now
#
# C. any _trace_android_vh_*  vendor hook: not enabled on every vendor kernel
#
# Purpose of this list: if any change makes a .ko carry these symbols again, CI reports it
# at once instead of users seeing only "unknown symbol in module" after installing.
# ---------------------------------------------------------------------------
echo
echo "$(printf "$B_SYMCHECK_HEAD" "$KMI")"
BAD_SYMS="__stack_chk_guard cgroup_rm_cftypes cgroup_add_dfl_cftypes \
drm_crtc_add_crc_entry drmm_crtc_init_with_planes \
file_remove_privs seq_escape_mem kill_pid path_put kern_path get_next_ino \
ip_check_defrag __netif_rx ndo_dflt_fdb_dump \
__dev_forward_skb dev_forward_skb dev_mc_add_excl dev_uc_add_excl \
eth_header_cache eth_header_cache_update \
backing_file_user_path \
d_instantiate d_obtain_alias d_splice_alias ihold clear_inode clear_nlink \
drop_nlink inc_nlink set_nlink inode_init_once inode_init_owner \
inode_set_flags init_special_inode unlock_new_inode iget5_locked ilookup5 \
insert_inode_hash __insert_inode_hash finish_open notify_change \
setattr_prepare sync_filesystem touch_atime truncate_inode_pages_final \
vfs_fsync generic_permission generic_file_splice_read kmem_cache_alloc_lru \
in_group_p current_umask \
__percpu_counter_init percpu_counter_destroy"
bad=0
for ko in "$OUT"/*-"$KMI".ko; do
    [ -f "$ko" ] || continue
    undef=$(nm -u "$ko" 2>/dev/null | awk '{print $2}')
    for sym in $BAD_SYMS; do
        if echo "$undef" | grep -qx "$sym"; then
            echo "  [SYM] $(printf "$B_SYM_BAD" "$(basename "$ko")" "$sym")"
            bad=$((bad + 1))
        fi
    done
    vh=$(echo "$undef" | grep -E '^_trace_android_vh_' | head -3)
    [ -n "$vh" ] && { echo "  [SYM] $(basename "$ko") 依赖 vendor hook:"; echo "$vh" | sed 's/^/         /'; bad=$((bad + 1)); }
done
if [ "$bad" -eq 0 ]; then
    echo "  [OK] $B_SYM_OK"
else
    echo "  [WARN] $(printf "$B_SYM_WARN" "$bad")"
fi

# ---------------------------------------------------------------------------
# Regression check: these symbols are now resolved at runtime/forwarded and **must not reappear in nm -u**.
#
# The BAD_SYMS check above is a soft warning (a few legacy items are not fixed yet, see group C);
# this one is hard: a fixed symbol becoming a static import again means someone reverted it or
# patch order broke, and it must fail now rather than as "unknown symbol" on a user's device.
#
# Maintenance: each time a symbol is fixed, add it to MUST_NOT_APPEAR.
# ---------------------------------------------------------------------------
MUST_NOT_APPEAR="get_next_ino cgroup_add_dfl_cftypes \
dev_forward_skb eth_header_cache eth_header_cache_update \
drmm_crtc_init_with_planes \
file_remove_privs seq_escape_mem kill_pid \
__dev_forward_skb dev_mc_add_excl dev_uc_add_excl \
ip_check_defrag __netif_rx ndo_dflt_fdb_dump"

regress=0
for ko in "$OUT"/*-"$KMI".ko; do
    [ -f "$ko" ] || continue
    undef=$(nm -u "$ko" 2>/dev/null | awk '{print $2}')
    for sym in $MUST_NOT_APPEAR; do
        if echo "$undef" | grep -qx "$sym"; then
            echo "  [REGRESS] $(basename "$ko") 重新静态导入了 $sym"
            echo "            这个符号已改成运行时解析/同名转发，不该再出现在 nm -u 里"
            regress=$((regress + 1))
        fi
    done
done

if [ "$regress" -gt 0 ]; then
    # A symbol regression is a code defect, not "unsupported device", so fail this cell.
    # (Only module compile failures are tolerated: see the FAILED comment above.)
    echo
    echo "  [FATAL] $KMI: $regress 个已修好的符号重新变成静态导入"
    echo "          改回去会重现 issue #2/#3/#4 的装机失败，拒绝出货"
    exit 1
fi

echo
echo "$(printf "$B_PROD_HEAD" "$KMI")"
ls -lh "$OUT" 2>/dev/null
echo
if [ ${#FAILED[@]} -gt 0 ]; then
    echo "$(printf "$B_FAIL_HEAD" "${#FAILED[@]}")"
    printf '  - %s\n' "${FAILED[@]}"
fi
# Do not return non-zero: a partial module failure should not stop the matrix; other KMIs should still build.

  # ---------------------------------------------------------------------
  # Artifact completeness: no core module may be missing
  #
  # Lesson: in v0.1.18 the reloc_audit I added "always failed" because it was defined after its call site,
  # the failure branch was "delete artifact + continue", the build stayed green, and pids/cpu of every KMI
  # were silently deleted; only after release did we find just 6 modules.
  #
  # So name the missing items and return non-zero: better a red cell than an incomplete package.
  # ---------------------------------------------------------------------
  missing=""
  for want in droidspaces_core vkms; do
      [ -f "$OUT/$want-$KMI.ko" ] || missing="$missing $want"
  done
  if [ -n "$missing" ]; then
      echo "  $(printf "$B_MISSING" "$KMI" "$missing")"
      echo "         $B_INCOMPLETE"
      exit 1
  fi
  echo "  [OK] $B_ALL_PRESENT"

  # ---------------------------------------------------------------------
  # Kernel export dependency list
  #
  # The most common install failure is "this kernel does not export some symbol", but insmod only says
  # "unknown symbol in module"; which symbol is only in dmesg, and many devices
  # cannot read dmesg (of two devices in the issues, one could and one could not).
  #
  # So at build time save each .ko's **undefined symbols** as a list inside the package;
  # at install time check each against __ksymtab_ in /proc/kallsyms and report which are missing.
  # Needs neither dmesg nor nm on the device.
  # ---------------------------------------------------------------------
  SYMFILE="$OUT/symcheck-$KMI.txt"
  : > "$SYMFILE"
  # The DDK container has a clang toolchain, not necessarily binutils nm; llvm-nm is usually
  NM=""
  for c in nm llvm-nm "$CROSS_COMPILE"nm; do
      if command -v "$c" >/dev/null 2>&1; then NM="$c"; break; fi
  done
  if [ -z "$NM" ]; then
      echo "  [WARN] $B_NO_NM"
  else
      echo "  [OK] $(printf "$B_NM_TOOL" "$NM")"
  fi
  for ko in "$OUT"/*-"$KMI".ko; do
      [ -f "$ko" ] || continue
      mod=$(basename "$ko" "-$KMI.ko")
      [ -n "$NM" ] || continue
      "$NM" -u "$ko" 2>/dev/null | awk '{print $2}' | \
          grep -vE '^(__this_module|_GLOBAL_OFFSET_TABLE_)$' | \
          while read -r s; do echo "$mod $s"; done >> "$SYMFILE"
  done
  n_syms=$(wc -l < "$SYMFILE" 2>/dev/null || echo 0)
  echo "  [OK] $(printf "$B_MANIFEST" "$(basename "$SYMFILE")" "$n_syms")"

  # ---------------------------------------------------------------------
  # Symbol allowlist (P3)
  #
  # The list itself is only for install diagnostics, but "where does this symbol come from" must be answered: an
  # unregistered symbol means a module started statically importing private kernel symbols again, which is
  # the source of the install failures in issue #2/#3/#4. So every symbol must appear in
  # scripts/symcheck.allow.
  #
  # The manifest drives the on-device diagnostics, but a symbol that was never
  # listed means a module went back to importing a private kernel symbol - the
  # exact cause of the install failures in issues #2/#3/#4. Every symbol has to
  # be listed in scripts/symcheck.allow.
  # ---------------------------------------------------------------------
  ALLOW="$WS/scripts/symcheck.allow"
  if [ -f "$ALLOW" ]; then
      _unexpected=$(awk '{print $2}' "$SYMFILE" | sort -u |           grep -vxF -f <(grep -vE '^[[:space:]]*(#|$)' "$ALLOW") || true)
      if [ -n "$_unexpected" ]; then
          echo "  [FATAL] 未登记的内核符号 / symbols missing from scripts/symcheck.allow:"
          echo "$_unexpected" | sed 's/^/    /'
          echo "  确认目标内核真的导出它之后再加进白名单。"
          echo "  Add a symbol only after confirming the target kernels export it."
          exit 1
      fi
      echo "  [OK] 符号白名单检查通过 / every symbol is listed in symcheck.allow"
  fi

exit 0
