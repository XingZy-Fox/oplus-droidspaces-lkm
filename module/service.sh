#!/system/bin/sh
# service.sh - load modules in the late_start stage
#
# Per KernelSU docs, service.sh runs in the late_start service stage, non-blocking,
# and is the recommended stage for boot scripts. This module only insmods into the kernel and never touches system partitions,
# so post-fs-data.sh is not needed (that stage is blocking; avoid it when possible).
#
# Directory convention (generated at packaging time):
#   ko/<module-name>-<kmi>.ko
#
# MODDIR is derived canonically, not hardcoded to /data/adb/modules/droidspaces_lkm.

# ---- Load order of each module and why ----
# Load order matters:
#   1) lkm4ctr          - PID/UTS/IPC namespaces, a hard prerequisite for Droidspaces
#   2) droidspaces_core - devtmpfs + IPv6 NAT + macvlan + pids/cpu/uart_guard components
#   3) vkms             - virtual DRM device, provides /dev/dri/renderD128
#   4) mali_nsfix       - PID namespace fix for Mali GPU contexts
#   5) midas_nsfix      - PID namespace fix for the OnePlus oplus_bsp_midas cpufreq hook
#
# Role of vkms (revised after measurement)
# ---------------------------------
# It was previously assumed that vkms was a prerequisite for anland / Wayland
# desktops: the Wayland backends of Hyprland and KWin need a DRM render node
# that can gbm_create_device(), but vendor kernels don't enable CONFIG_DRM_VGEM / CONFIG_DRM_VKMS, only card0 (the display controller).
#
# Measurement on a vendor kernel overturned that assumption: after removing vkms,
# /dev/dri/renderD128 disappeared, yet GL clients still rendered and presented
# correctly; the compositor waylandbridge maps libGLES_mali.so and opens /dev/mali0,
# and the fd count for /dev/dri/renderD128 was 0 - it was never opened.
#
# So Mali platforms (with /dev/mali0 or mali_kbase) no longer load vkms; see the
# platform detection section below. Non-Mali platforms without a render node still load it, which is where it still makes sense.
#
# Why vkms and not vgem: the GBM backend of Mesa looks up the dri driver by DRM
# driver name; vkms_dri.so exists but vgem_dri.so does **not**. With vgem, Hyprland gets stuck at
#     openRenderNode got drm device /dev/dri/renderD128
#     CRIT: Couldn't open a gbm device   (OpenGL.cpp:351)
#
# This repo patches vkms: upstream driver_features is only
# MODESET|ATOMIC|GEM, which does not create a render node; adding DRIVER_RENDER
# makes it create /dev/dri/renderD128. See scripts/patch_vkms_debugfs.py (the same
# patch also fixes the upstream drm_crtc_add_crc_entry dependency on DEBUG_FS).
#
# Note that vkms has no GPU behind it: Mesa can only fall back to llvmpipe
# (CPU software rendering) on the render node it provides. So it should not be treated as a "performance fallback when mali_nsfix fails" -
# that path silently downgrades the user to software rendering with no visible anomaly in the UI.
#
# The devtmpfs component of droidspaces_core must use devtmpfs_probe=2:
#   the default probe=0 starts a kthread and installs device_add/device_del inline hooks,
#   and that code rewrites kernel read-only sections. Loading with the default parameters during boot has been measured to cause boot hangs.
#   probe=2 only registers the filesystem and does not touch hooks - which is all Droidspaces needs,
#   since it only checks /proc/filesystems for devtmpfs.

MODDIR=${0%/*}
# Absolute path of the module directory. Several places check switch files under
# the module directory (enable_vkms / disable_pids / disable_cpu), and $0 may be passed as a relative path, so pin it to an absolute value.
DSM_DIR="/data/adb/modules/droidspaces_lkm"
[ "$MODDIR" = "$0" ] && MODDIR=.
# ---------------------------------------------------------------------------
# Logging: written to all sinks at once
#
# Why not only /data/local/tmp:
#   KernelSU's bugreport only captures the **file name listing** of /data/adb (ls -l),
#   it does not capture /data/local/tmp at all; dmesg is what gets exported by content into bootlog.tar.gz.
#   So logs must also go to the kernel log, otherwise nothing shows up in a user-submitted report.
#
#   /data/adb/droidspaces_lkm.log   persistent, survives reboots, can adb pull
#   /dev/kmsg                      goes to dmesg, captured by content in bugreport
#
# Rotate instead of truncate: after a boot hang and reboot the previous evidence must still be there.
# ---------------------------------------------------------------------------
STATE_DIR=/data/adb/droidspaces_lkm.d
LOG=/data/adb/droidspaces_lkm.log
SNAP=$STATE_DIR/snapshot.txt
PREV=$STATE_DIR/prev-boot.txt
HANG=$STATE_DIR/hang-report.txt
mkdir -p "$STATE_DIR" 2>/dev/null
chmod 755 "$STATE_DIR" 2>/dev/null

# Rotate once past 256KB to avoid unbounded growth
if [ -f "$LOG" ] && [ "$(wc -c < "$LOG" 2>/dev/null || echo 0)" -gt 262144 ]; then
    mv -f "$LOG" "$LOG.old" 2>/dev/null
fi

dlog() {
    _line="[$(date '+%m-%d %H:%M:%S')] $*"
    printf '%s
' "$_line" >> "$LOG" 2>/dev/null
# Also goes to the kernel log, which is where bugreport exports it from
    printf '<6>droidspaces_lkm: %s
' "$*" > /dev/kmsg 2>/dev/null
# Must return 0: dlog is used in `test && dlog ... || dlog ...`, and a
# non-zero return when /dev/kmsg is not writable would report success as failure
    return 0
}

# Message language catalog: must be sourced before any localized output
# (the human-readable part of dlog follows the system language). [OK]/[FAIL]/[MISS] tags and symbol names are not translated.
[ -f "$MODDIR/i18n.sh" ] && . "$MODDIR/i18n.sh"

dlog "=== Droidspaces LKM ==="
dlog "kernel: $(uname -r)"
dlog "moddir: $MODDIR"

# Derive the KMI tag from the kernel version, e.g. android14-6.1
# 6.1.157-android14-11-o-g... -> android14-6.1
#
# The derivation logic lives in kmi.sh: the installer customize.sh uses the same
# copy (it selects lkm/ candidates by the same tag and tries to load them). When the two implementations diverge you get a mismatch where "install picks A,
# boot loads B" and nothing reports an error.
#
# The derivation lives in kmi.sh: customize.sh uses the same function to pick
# the lkm/ candidates it tries to load. Two copies would drift apart silently.
KREL=$(uname -r)
[ -f "$MODDIR/kmi.sh" ] && . "$MODDIR/kmi.sh"
[ -f "$MODDIR/ko.sh" ] && . "$MODDIR/ko.sh"
KMI=$(dsl_detect_kmi 2>/dev/null)
dlog "kmi:     ${KMI:-unknown}"


# ---------------------------------------------------------------------------
# Display route: auto / anland6 / desktop5
#
#   auto      current behavior: on Mali, mali_nsfix is installed automatically; vkms is loaded only when enable_vkms exists
#   anland6   Anland 6.x / waylandbridge: installs mali_nsfix, forces vkms off
#   desktop5  desktop with its own standard compositor (Anland 5.x route): on Mali forces vkms on,
#             does not install mali_nsfix; on Qualcomm no vkms (Adreno has a native render node)
#
# The module/route config file is written by the installer; falls back to auto when missing on old installs.
# ---------------------------------------------------------------------------
ROUTE=$(cat "$MODDIR/route" 2>/dev/null)
case "$ROUTE" in
    auto|anland6|desktop5) ;;
    *)
        [ -n "$ROUTE" ] && dlog "$(msg "$M_ROUTE_INVALID" "$ROUTE")"
        ROUTE=auto
        ;;
esac
dlog "route:   $ROUTE"

# ---------------------------------------------------------------------------
# Per-module load switches (ko_switch)
#
# The file $MODDIR/ko_switch is maintained by hand (one <name>=<0|1> per line).
# Can be overridden with DSL_KO_SWITCH; CI tests the parsing logic with fixtures -
# the same pattern as DSL_KERNEL_CONFIG in action.sh.
#
# Priority (high to low):
#   1. explicit value in ko_switch (1=load / 0=do not load)
#   2. legacy single-file switches (disable_pids / disable_cpu /
#      disable_mali / enable_vkms / mali_nsfix_dryrun) - backward compatible, only
#      effective when ko_switch has no such key
#   3. route logic and per-module defaults (all loaded by default)
#
# Missing / empty / all-malformed file = everything uses defaults, boot is unaffected. Unknown module names, values
# that are not 0/1, and lines missing = are ignored with a single WARN; never let one bad line break other modules.
# ---------------------------------------------------------------------------
# BEGIN_KO_SWITCH_HELPERS  (scripts/ci_static_check.sh extracts this section to run
#                            truth-table tests; do not touch this marker pair when changing the functions below)
DSL_KO_NAMES="lkm4ctr droidspaces_core mali_nsfix midas_nsfix vkms"
# Legacy ko_switch keys: not reported as unknown modules, mapped to the droidspaces_core component blacklist.
DSL_KO_LEGACY="devtmpfs_lkm ip6table_nat droid_lkm_cg macvlan"
DSL_KO_SWITCH=${DSL_KO_SWITCH:-/data/adb/modules/droidspaces_lkm/ko_switch}
_ko_warned=0

ko_known() {
    local n
    for n in $DSL_KO_NAMES $DSL_KO_LEGACY; do
        [ "$n" = "$1" ] && return 0
    done
    return 1
}

# ko_switch_val <name>: prints 1 / 0; prints an empty string when unset or invalid (=use default).
# Malformed lines are WARNed only once on the first parse (_ko_warned dedupes). Uses < redirection instead of a pipe
# so assignments inside the while loop do not run in a subshell and get lost.
ko_switch_val() {
    local want="$1" line key val out=""
    [ -r "$DSL_KO_SWITCH" ] || return 0
    if [ "$_ko_warned" = "0" ]; then
        _ko_warned=1
        while IFS= read -r line || [ -n "$line" ]; do
            case "$line" in ''|'#'*) continue ;; esac
            case "$line" in
                *=*) : ;;
                *) dlog "[WARN] ko_switch: ${M_KO_NOEQ} $line"; continue ;;
            esac
            key=${line%%=*}; val=${line#*=}
            ko_known "$key" || dlog "[WARN] ko_switch: ${M_KO_UNKNOWN} $key"
            case "$val" in
                0|1) : ;;
                *) dlog "[WARN] ko_switch: ${M_KO_BADVAL} $key=$val" ;;
            esac
        done < "$DSL_KO_SWITCH"
    fi
    while IFS= read -r line || [ -n "$line" ]; do
        case "$line" in ''|'#'*) continue ;; esac
        case "$line" in *=*) : ;; *) continue ;; esac
        key=${line%%=*}; val=${line#*=}
        [ "$key" = "$want" ] || continue
        case "$val" in 0|1) out="$val" ;; esac
    done < "$DSL_KO_SWITCH"
    [ -n "$out" ] && printf '%s' "$out"
    return 0
}

# ko_gate <base> [legacy_disable_file]: combines ko_switch and legacy switches to decide whether to load.
# Returns 0=load, 1=skip (and logs the reason).
ko_gate() {
    local base="$1" legacy="$2" v
    v=$(ko_switch_val "$base")
    case "$v" in
        0) dlog "[SKIP] $base ${M_KO_OFF_SWITCH}"; return 1 ;;
        1) return 0 ;;
    esac
    if [ -n "$legacy" ] && [ -f "$legacy" ]; then
        dlog "[SKIP] $base ${M_KO_OFF_LEGACY} ($(basename "$legacy"))"
        return 1
    fi
    return 0
}
# END_KO_SWITCH_HELPERS

# Pick a ko: prefer an exact KMI match, otherwise fall back to the single set in the directory
# Reads the .ko vermagic and compares "major.minor" with uname -r. Used only when the KMI
# cannot be determined, as a last line of defense - a module with a mismatched version always fails insmod.
ko_vermagic_ok() {
    local ko="$1"
    local vm kmaj
# grep -ao exists on all Android; strings may not.
    vm=$(grep -ao 'vermagic=[^ ]*' "$ko" 2>/dev/null | head -1 | sed 's/^vermagic=//')
    [ -z "$vm" ] && return 1
    kmaj=$(echo "$(uname -r)" | grep -oE '^[0-9]+[.][0-9]+')
    case "$vm" in
        *" $kmaj "*|"$kmaj "*|*" $kmaj."*|"$kmaj."*) return 0 ;;
    esac
    return 1
}


# 5.10 / 5.15 each have two generations sharing the same kernel version number:
#   5.10 -> android12-5.10 and android13-5.10
#   5.15 -> android13-5.15 and android14-5.15
# When the kernel string has no androidNN (e.g. 5.10.269-gki-g...), we can only guess.
# A wrong guess does not brick the device - insmod fails on vermagic mismatch - but the user sees "module will not install".
# So identify it by the ko's own vermagic instead of guessing: try both generations and use whichever matches.
find_sibling_ko() {
    local base="$1" cur="$2" sib n
    case "$cur" in
        android12-5.10) sib=android13-5.10 ;;
        android13-5.10) sib=android12-5.10 ;;
        android13-5.15) sib=android14-5.15 ;;
        android14-5.15) sib=android13-5.15 ;;
        *) return 1 ;;
    esac
    n="$MODDIR/ko/$base-$sib.ko"
    [ -f "$n" ] || return 1
    ko_vermagic_ok "$n" || return 1
    dlog "[KMI] $base: vermagic mismatch on $cur, using $sib"
    echo "$n"
}

find_ko() {
    local base="$1"
    local f="$MODDIR/ko/$base-$KMI.ko"
    if [ -n "$KMI" ] && [ -f "$f" ]; then
# For dual-generation combos like 5.10/5.15, vermagic decides
        if ko_vermagic_ok "$f"; then
            echo "$f"; return 0
        fi
        if f2=$(find_sibling_ko "$base" "$KMI"); then
            echo "$f2"; return 0
        fi
        dlog "[MISS] $base: ${M_LOG_VERMAGIC} $(uname -r) ${M_LOG_VERMAGIC_TAIL}"
        return 1
    fi
# No longer "pick any KMI's ko". Previously, when the KMI was not detected, ls | head -1
# would pick a different KMI, insmod would inevitably hit unknown symbol, and the user saw "all modules fail to install"
# while the real cause was hidden (see issues/1).
    #
# Use it only when this module has a single copy in the directory and its vermagic matches the running kernel.
    local all
    all=$(ls "$MODDIR/ko/$base"-*.ko 2>/dev/null)
    [ -z "$all" ] && return 1
    if [ "$(echo "$all" | wc -l)" -ne 1 ]; then
        dlog "[MISS] $base: $(msg "$M_LOG_KMI_AMBIG" "${KMI:-?}")"
        return 1
    fi
# The single-file fallback must also check the **generation**. 5.10/5.15 have two
# generations sharing the same kernel version number, and vermagic only compares down to 5.10, so a package from the wrong generation also installs;
# the wrong generation does not error out but hangs the module on the namespace path (both
# reporters in issue #1 installed an android12 package on an android13 device with factory API level=33).
    case "$KMI" in
        android*-*)
            f_android=$(echo "$all" | sed -E 's/.*-(android[0-9]+)-.*/\1/')
            kmi_android=${KMI%%-*}
            if [ -n "$f_android" ] && [ "$f_android" != "$kmi_android" ]; then
                dlog "[MISS] $base: generation mismatch (package=$f_android device=$kmi_android)"
                return 1
            fi
            ;;
    esac
    if ! ko_vermagic_ok "$all"; then
        dlog "[MISS] $base: $(basename "$all") ${M_LOG_VERMAGIC} != $(uname -r)"
        return 1
    fi
    echo "$all"
    return 0
}

# Whether a parameter is actually supported by this .ko.
#
# The only cause of insmod "unknown parameter" is passing a parameter the module does not declare.
# modinfo may not exist on the device, so look for the parameter name directly in the .ko - module
# parameters remain as strings in the __param / .modinfo sections; if found, it is supported.
ko_has_param() {
    local ko="$1" name="$2"
    grep -aq "$name" "$ko" 2>/dev/null
}

# Extract the specific insmod failure reason from the kernel log.
#
# "unknown symbol in module" is only a vague conclusion; the kernel log says which symbol is really missing:
#   lkm4ctr: Unknown symbol foo_bar (err -2)
# Copy it into the module log so the user can see at a glance what is missing when reporting a problem.
ko_load_error() {
    local mod="$1"
    dmesg 2>/dev/null | grep -E "Unknown symbol|unknown parameter|disagrees about version"         | tail -3 | while read -r _l; do dlog "  [kernel] $_l"; done

# The dmesg capture above does not work on every device: in issue #2 one device captured the specific symbols,
# another device got none, leaving only the vague "unknown symbol in module".
    #
# So at build time each .ko's undefined symbols are exported to ko/symcheck-<kmi>.txt and packaged;
# here we look up each entry against __ksymtab_ entries in /proc/kallsyms - independent of dmesg
# and of nm being present on the device. Anything not found is a symbol this kernel does not export.
    local f="$MODDIR/ko/symcheck-${KMI:-}.txt"
    if [ ! -f "$f" ]; then
        return 0
    fi
    local miss="" m sym
# Read /proc/kallsyms once, then compare.
# Grepping the whole file per entry would scan 200k+ lines on CONFIG_KALLSYMS_ALL=y devices,
# hundreds of full scans per module - clearly slowing boot.
    local have
    have=$(mktemp 2>/dev/null) || have=""
    if [ -n "$have" ]; then
        grep -a '__ksymtab_' /proc/kallsyms 2>/dev/null \
            | sed 's/.*__ksymtab_//' | sort -u > "$have"
        miss=$(awk -v m="$mod" '
            FNR == NR { have[$1] = 1; next }
            $1 == m && NF >= 2 && !($2 in have) { printf " %s", $2 }
        ' "$have" "$f" 2>/dev/null)
        rm -f "$have"
    fi
    if [ -n "$miss" ]; then
        dlog "  [SYM] $mod ${M_LOG_MISSING_SYM}$miss"
        dlog "           ${M_LOG_MISSING_SYM_TAIL}"
    fi
}

# Check whether it is already loaded: use the module name, not the file name, because the file name carries a KMI suffix.
#
# Names in /proc/modules replace '-' with '_'. Grepping by the hyphenated base or
# file name would miss it, and a miss causes a duplicate insmod (the kernel rejects it, adding a fake failure to the log).
mod_loaded() {
    local n
    n=$(echo "$1" | tr '-' '_')
    grep -q "^${n} " /proc/modules 2>/dev/null
}

# Bounded retry loading. Used for modules that "depend on another module being ready first"
# (vkms depends on drm.ko exports, mali_nsfix depends on find_get_pid being resolvable). Sleeps between attempts; logs keep
# load_mod's [OK]/[TRY]/[FAIL] tags; tries<=0 degenerates to a single attempt, same as load_mod.
load_mod_retry() {
    local base="$1" params="$2" tries="${3:-1}" i=1
    while [ "$i" -le "$tries" ]; do
        if load_mod "$base" "$params"; then
            return 0
        fi
        [ "$i" -lt "$tries" ] && sleep 2
        i=$((i + 1))
    done
    return 1
}

load_mod() {
    local base="$1" params="$2"
    local ko
    if ! ko=$(find_ko "$base"); then
        dlog "[MISS] $base (KMI=${KMI:-?})"
        return 1
    fi
    local name
    name=$(basename "$ko" .ko)

# Single binary: first rewrite vermagic to the running kernel's release
# (in-place equal-length replacement of the .modinfo field). If it does not fit or cannot be read, leave it as-is; the KMI check below still guards.
    if type dsl_ko_vermagic_patch >/dev/null 2>&1; then
        if dsl_ko_vermagic_patch "$ko" 2>/dev/null; then
            :
        else
            dlog "[WARN] $base: vermagic kept as packaged"
        fi
    fi

# Verify vermagic first: with the wrong KMI, insmod only reports "unknown symbol in module",
# burying the real cause "module doesn't match kernel" (this is how issues/1 was misdiagnosed).
    if ! ko_vermagic_ok "$ko"; then
        local vm
        vm=$(grep -ao 'vermagic=[^ ]*' "$ko" 2>/dev/null | head -1 | sed 's/^vermagic=//')
        dlog "[FAIL] $base: $(basename "$ko") ${M_LOG_VERMAGIC} (${vm:-?}) != $(uname -r), skipped"
        return 1
    fi

# Pass only parameters this .ko actually supports, otherwise the kernel returns "unknown parameter"
    if [ -n "$params" ]; then
        local kept="" pname
        for p in $params; do
            pname=${p%%=*}
            if ko_has_param "$ko" "$pname"; then
                kept="$kept $p"
            else
                dlog "[WARN] $base: unsupported param $pname ignored"
            fi
        done
        params=${kept# }
    fi

# Check if already loaded: use the module name, not the file name, which carries a KMI suffix
    if mod_loaded "$base"; then
        dlog "[SKIP] $base already loaded"
        return 0
    fi

# Blacklist: if the last boot hung loading this module, do not retry.
# Better to lose one feature than to hang the device on boot again.
    if [ -f "$STATE_DIR/blacklist" ] && grep -qx "$base" "$STATE_DIR/blacklist" 2>/dev/null; then
        dlog "[SKIP] $base is blacklisted from last boot (it hung), skipped"
        return 1
    fi

    local out rc _sib _tryko
# 5.10 / 5.15 each have two generations sharing the same kernel version
# (android12-5.10 with android13-5.10, android13-5.15 with android14-5.15). When the kernel string has no androidNN, KMI is only a guess;
# the wrong generation's vermagic only reaches the 5.10 granularity and cannot be told apart, so insmod
# fails on symbol version mismatch. Here we try the other generation's ko once more.
    #
# Cannot use bash arrays (cands=(...)): the sh on Android is mksh, which does not support `=()`
# and errors out with a syntax error that bash -n will not catch. Use two sequential attempts instead of a loop.
    case "$KMI" in
        android12-5.10) _sib=android13-5.10 ;;
        android13-5.10) _sib=android12-5.10 ;;
        android13-5.15) _sib=android14-5.15 ;;
        android14-5.15) _sib=android13-5.15 ;;
        *)              _sib="" ;;
    esac

    _try_load() {
        local k="$1" o
        printf '%s
' "${base}" > "$STATE_DIR/loading" 2>/dev/null
        sync
        if [ -n "$params" ]; then
            o=$(insmod "$k" $params 2>&1)
        else
            o=$(insmod "$k" 2>&1)
        fi
        out="$o"
        mod_loaded "$base"
    }

    if _try_load "$ko"; then
        rm -f "$STATE_DIR/loading" 2>/dev/null
        dlog "[OK]   $base  ($(basename "$ko"))${params:+ $params}"
        return 0
    fi

    if [ -n "$_sib" ] && [ -f "$MODDIR/ko/$base-$_sib.ko" ]; then
        _tryko="$MODDIR/ko/$base-$_sib.ko"
        dlog "[TRY] $base: $(basename "$ko") failed, retry with $_sib"
        if _try_load "$_tryko"; then
            rm -f "$STATE_DIR/loading" 2>/dev/null
            dlog "[KMI] $base: ${KMI} mismatch, actually used $(basename "$_tryko")"
            dlog "[OK]   $base  ($(basename "$_tryko"))${params:+ $params}"
            return 0
        fi
    fi
    rm -f "$STATE_DIR/loading" 2>/dev/null
# Copy the specific missing symbols from the kernel log so the user does not only see a vague error
    ko_load_error "$base"
    return 1
}

dlog "${M_LOG_LOADING}"
# lkm4ctr is now a component of droidspaces_core (see the core module section below).
# ---------------------------------------------------------------------------
# droidspaces_core - merged module of this repo's own components
#   pids / cpu / uart_guard / devtmpfs / ip6nat / macvlan
#
# Component-level switches are aggregated into a component_blacklist= parameter:
#   - legacy ko_switch keys devtmpfs_lkm=0 / ip6table_nat=0 / droid_lkm_cg=0 / macvlan=0
#   - legacy files disable_pids / disable_cpu / disable_uart_guard
#   - file $MODDIR/component_blacklist (comma-separated component names)
# When the file is absent and no legacy switch fired, all components are enabled; a component init failure only degrades.
# ---------------------------------------------------------------------------
_core_bl=""
_add_bl() {
    [ -n "$1" ] || return 0
    case ",$_core_bl," in
        *",$1,"*) ;;
        *) _core_bl="${_core_bl:+$_core_bl,}$1" ;;
    esac
}
[ "$(ko_switch_val devtmpfs_lkm)" = "0" ] && _add_bl devtmpfs
[ "$(ko_switch_val ip6table_nat)" = "0" ] && _add_bl ip6nat
if [ "$(ko_switch_val droid_lkm_cg)" = "0" ]; then
    _add_bl pids
    _add_bl cpu
    _add_bl uart_guard
fi
[ "$(ko_switch_val macvlan)" = "0" ] && _add_bl macvlan
if [ "$(ko_switch_val lkm4ctr)" = "0" ]; then
    _add_bl lkm4ctr
    dlog "[WARN] ${M_KO_LKM4CTR_WARN}"
fi
[ -e "$DSM_DIR/disable_pids" ] && _add_bl pids
[ -e "$DSM_DIR/disable_cpu" ] && _add_bl cpu
[ -e "$DSM_DIR/disable_uart_guard" ] && _add_bl uart_guard
if [ -r "$DSM_DIR/component_blacklist" ]; then
    _fbl=$(tr -d ' \t\r\n' < "$DSM_DIR/component_blacklist" 2>/dev/null)
    if [ -n "$_fbl" ]; then
        _old_ifs=$IFS
        IFS=,
        for _c in $_fbl; do _add_bl "$_c"; done
        IFS=$_old_ifs
    fi
fi
[ -n "$_core_bl" ] && dlog "[INFO] droidspaces_core component_blacklist=$_core_bl"
if ko_gate droidspaces_core ""; then
    _core_params="devtmpfs_probe=2${_core_bl:+ component_blacklist=$_core_bl}"
    load_mod droidspaces_core "$_core_params"
fi
# ---------------------------------------------------------------------------
# Platform detection
#
# Only one thing is decided here: whether there is a Mali GPU. The criterion is an observable fact (/dev/mali0 or
# the mali_kbase module), not a hardcoded vendor name - Samsung Exynos, Google Tensor and HiSilicon Kirin
# are all Mali and take the same path.
#
# mali_nsfix is loaded only on Mali platforms: it fixes find_get_pid in mali_kbase,
# so installing it on a device without Mali is pure waste.
#
# vkms is not part of this decision; see the section below - it now defaults to off and is enabled explicitly by the user.
# ---------------------------------------------------------------------------
GPU_HAS_MALI=0
if [ -e /dev/mali0 ] || lsmod 2>/dev/null | grep -q '^mali_kbase'; then
    GPU_HAS_MALI=1
fi

dlog "platform: mali=${GPU_HAS_MALI} renderD128=$([ -e /dev/dri/renderD128 ] && echo present || echo absent)"
dlog "$(msg "$M_ROUTE_DEFAULT" "$ROUTE" "$([ -f "$MODDIR/route" ] || msg "$M_ROUTE_DEFAULT_MARK")")"

# vkms - not loaded by default, enabled explicitly by those who need it
# ------------------------------------
# The criterion changed from "is there a render node" to "does the user want it".
#
# Measured on a vendor kernel:
#   remove vkms -> /dev/dri/renderD128 disappears -> GL clients still render and present
#   compositor waylandbridge: libGLES_mali.so mapped, /dev/mali0 fd=1,
#                            /dev/dri/renderD128 fd=0 - never opened
#
# In other words, anland uses /dev/mali0 directly on Mali platforms and does not need renderD128.
#
# Why not decide automatically per platform: the only observable facts are
# "is /dev/mali0 present" and "is renderD128 present", but "does a given
# third-party compositor / container program require renderD128 to exist" is not observable. Qualcomm has a native node so it never reaches here; the rest
# of the platforms are almost all Mali and do not need it either. The cost of the rare exception is asymmetric:
#
#   guess "needed" -> load an extra GPU-less virtual device, Mesa falls back to llvmpipe (CPU software
#                     rendering); the user feels lag but cannot see why
#   guess "not needed" -> programs that depend on it fail to start, with a clear error
#
# The latter is easier to diagnose, so it defaults to off.
#
# To enable: drop an empty file in the module directory
#   touch /data/adb/modules/droidspaces_lkm/enable_vkms
# then reboot the device or restart the container.
#
# vkms depends on drm_crtc_add_crc_entry exported by drm.ko. In 5.10 this symbol is exported,
# but it is a **module dependency** of drm.ko: if drm is not loaded yet, insmod only reports
# "Unknown symbol", and this runs at late_start when drm may not be ready. So after a failure
# retry a few times.
#
# Note the unload behavior: rmmod vkms while a container is running leaves the container's bind mount
# pointing at a deleted inode - ls sees it, open() returns EPERM. A program that only checks
# "does the node exist" passes the check then fails. This is another reason not to make it an automatic runtime decision.
# Use an absolute path: MODDIR here is still the relative form ${0%/*}; if the script is invoked with
# a relative path it resolves wrong. Keep this consistent with the other absolute-path assignments.
_vks=$(ko_switch_val vkms)
if [ "$_vks" = "0" ]; then
# Explicitly off: overrides all routes (including desktop5's forced load)
    dlog "[SKIP] vkms ${M_KO_OFF_SWITCH} ${M_KO_OV_ROUTE}($ROUTE)"
elif [ "$_vks" = "1" ]; then
# Explicitly on: overrides all routes (including anland6/auto's default-off)
    dlog "[INFO] vkms ${M_KO_ON_SWITCH} ${M_KO_OV_ROUTE}($ROUTE)"
    load_mod_retry vkms "" 6 || true
else
    case "$ROUTE" in
        anland6)
            dlog "$M_VKMS_ANLAND6"
            ;;
        desktop5)
            if [ "$GPU_HAS_MALI" = "1" ]; then
                dlog "$M_VKMS_FORCE"
                load_mod_retry vkms "" 6 || true
            else
                dlog "$M_VKMS_ADRENO"
            fi
            ;;
        *)
# auto: honor the enable_vkms switch
            if [ -f "$DSM_DIR/enable_vkms" ]; then
# Previously load_mod + a for 1..5 retry (6 attempts total). Now uses the unified
# bounded retry with the same count (tries=6) and unchanged log tags.
                load_mod_retry vkms "" 6 || true
            else
                dlog "[SKIP] ${M_SKIP_VKMS_OFF}"
            fi
            ;;
    esac
fi

# uart_guard: serial sysfs attributes lock a tty_port mutex that may be corrupted;
# a udev scan of /sys/class/tty inside a container can panic the host. Now
# initialized as a droidspaces_core component; dmesg still prints [uart_guard] lines.

# mali_nsfix: redirects find_get_pid in mali_kbase to the group leader.
# Loaded only on Mali platforms - it attaches a kprobe to the hot find_get_pid
# function, so installing it on a device without mali_kbase is pure waste.
# It sits on the GPU context creation path; failure does not affect the container itself.
if [ "$GPU_HAS_MALI" = "1" ]; then
    _ms=$(ko_switch_val mali_nsfix)
    case "$ROUTE" in
        desktop5)
# desktop5 does not install mali_nsfix by default; ko_switch=1 is an explicit user override
            if [ "$_ms" = "0" ]; then
                dlog "[SKIP] mali_nsfix ${M_KO_OFF_SWITCH}"
            elif [ "$_ms" = "1" ]; then
                dlog "[INFO] mali_nsfix ${M_KO_ON_SWITCH} ${M_KO_OV_ROUTE}(desktop5)"
                load_mod mali_nsfix ""
            else
                dlog "$M_MALI_NS_FIX"
            fi
            ;;
        *)
            if [ "$_ms" = "0" ]; then
                dlog "[SKIP] mali_nsfix ${M_KO_OFF_SWITCH}"
            elif [ -f "$MODDIR/disable_mali" ]; then
                dlog "[SKIP] ${M_SKIP_MALI_DISABLE}"
            elif [ -f "$MODDIR/mali_nsfix_dryrun" ]; then
# Dry run: the module stays in the kernel but does not hook, used to first answer
# "can this take effect here" on unverified devices. Check nshf_active /
# nshf_probe_ok / nshf_layout_valid, see src/mali_nsfix/README.md.
                if load_mod mali_nsfix "nshf_activate=0"; then
                    dlog "[INFO] mali_nsfix dry-run: ${M_MALI_DRYRUN_OK}"
                fi
            else
                load_mod mali_nsfix ""
            fi
            ;;
    esac
else
    dlog "[SKIP] ${M_SKIP_MALI}"
fi

# mali_nsfix status: armed / dry-run / probe availability / bound driver.
# Reports facts only, does not draw conclusions for the user.
if mod_loaded mali_nsfix; then
    _ns_act=$(cat /sys/module/mali_nsfix/parameters/nshf_active 2>/dev/null)
    _ns_probe=$(cat /sys/module/mali_nsfix/parameters/nshf_probe_ok 2>/dev/null)
    _ns_drv=$(cat /sys/module/mali_nsfix/parameters/nshf_driver 2>/dev/null)
    case "$_ns_act" in
        1) dlog "[OK]   mali_nsfix armed (driver=${_ns_drv:-?})" ;;
        *) dlog "[WARN] mali_nsfix loaded, not armed ${M_MALI_NOT_ARMED} (probe_ok=${_ns_probe:-?}, driver=${_ns_drv:-?})" ;;
    esac
else
    dlog "[--]   mali_nsfix not loaded"
fi

# midas_nsfix: OnePlus oplus_bsp_midas registers midas_record_task_times() on
# the cpufreq accounting vendor hook (timer tick) and calls
# find_task_by_vpid(task_tgid_nr(p)). task_tgid_nr() is an init-ns value while
# find_task_by_vpid() searches current's active ns, so for a container process
# the lookup returns NULL and the vendor code dereferences it. This module
# redirects midas callers to the accounting task's group leader.
#
# Loaded only when oplus_bsp_midas is present: the kprobe sits on a function
# Android calls from many paths, so there is no reason to arm it on devices
# without the vendor module. An explicit ko_switch=1 cannot make it useful
# where the vendor module is absent.
HAS_MIDAS=0
if [ -d /sys/module/oplus_bsp_midas ] || lsmod 2>/dev/null | grep -q '^oplus_bsp_midas'; then
    HAS_MIDAS=1
fi
if [ "$HAS_MIDAS" = "1" ]; then
    _mds=$(ko_switch_val midas_nsfix)
    if [ "$_mds" = "0" ]; then
        dlog "[SKIP] midas_nsfix ${M_KO_OFF_SWITCH}"
    elif [ -f "$MODDIR/midas_nsfix_dryrun" ]; then
# Dry run: loaded but unarmed, for first-install validation of a new device.
        if load_mod midas_nsfix "mnsf_activate=0"; then
            dlog "[INFO] midas_nsfix dry-run: ${M_MIDAS_DRYRUN_OK}"
        fi
    else
        load_mod midas_nsfix ""
    fi
else
    dlog "$M_MIDAS_ABSENT"
fi

# midas_nsfix status: armed / dry-run / probe availability / bound driver.
# Facts only, no conclusions.
if mod_loaded midas_nsfix; then
    _md_act=$(cat /sys/module/midas_nsfix/parameters/mnsf_active 2>/dev/null)
    _md_probe=$(cat /sys/module/midas_nsfix/parameters/mnsf_probe_ok 2>/dev/null)
    _md_drv=$(cat /sys/module/midas_nsfix/parameters/mnsf_driver 2>/dev/null)
    case "$_md_act" in
        1) dlog "[OK]   midas_nsfix armed (driver=${_md_drv:-?})" ;;
        *) dlog "[WARN] midas_nsfix loaded, not armed ${M_MIDAS_NOT_ARMED} (probe_ok=${_md_probe:-?}, driver=${_md_drv:-?})" ;;
    esac
else
    dlog "[--]   midas_nsfix not loaded"
fi

# Note: the boot counter is **not** cleared here.
# service.sh only means "the module loading flow finished", not that the system came up correctly -
# hangs after a successful load have really happened. Clearing is left to boot-completed.sh,
# the signal that Android actually finished booting.

dlog "--- lsmod ---"
lsmod 2>/dev/null | grep -E '^(lkm4ctr|droidspaces_core|vkms|mali_nsfix|midas_nsfix)' | while read -r _l; do dlog "  $_l"; done

dlog "${M_LOG_CAPS}"
unshare -pf true 2>/dev/null \
    && dlog "[OK] PID namespace" \
    || dlog "[FAIL] PID namespace"
unshare -i true 2>/dev/null \
    && dlog "[OK] IPC namespace" \
    || dlog "[FAIL] IPC namespace"
grep -q devtmpfs /proc/filesystems 2>/dev/null \
    && dlog "[OK] devtmpfs" \
    || dlog "[--] ${M_CAP_DEVTMPFS_NO}"
mod_loaded droidspaces_core \
    && dlog "[OK] pids + cpu.max emulation" \
    || dlog "[--] pids / cpu.max emulation not loaded"

# Status of /dev/dri/renderD128.
#
# Cannot say "missing = problem": vkms is off by default now and Mali platforms
# do not need it, so absent is normal. It is only a failure when the user explicitly enabled enable_vkms but the node did not appear.
if [ -e /dev/dri/renderD128 ]; then
    dlog "[OK] /dev/dri/renderD128"
elif [ -f "$DSM_DIR/enable_vkms" ]; then
    dlog "[FAIL] /dev/dri/renderD128 ${M_CAP_VKMS_NO} (enable_vkms is set)"
else
    dlog "[--] /dev/dri/renderD128 absent (vkms off by default, not required on Mali)"
fi

# ---------------------------------------------------------------------------
# Background snapshot watchdog
#
# A boot hang is a "freeze without a panic": nothing lands in pstore, and dmesg is wiped on reboot.
# The only way to preserve the scene is to flush state to disk repeatedly **before** the hang.
#
# This background loop runs for 10 minutes (40 times x 15 seconds), each time writing
#   uptime / load / our modules' refcounts / dmesg tail
# into snapshot.txt and syncing. If it really hangs, the last snapshot.txt is the scene.
#
# Always sync: without it the data may still be in the page cache
# and is lost on a hang and reboot.
#
# The previous boot's snapshot was already copied to prev-boot.txt in post-fs-data.sh,
# so here we just overwrite snapshot.txt.
# ---------------------------------------------------------------------------
snapshot_once() {
    {
        printf '=== %s ===\n' "$(date '+%m-%d %H:%M:%S')"
        printf -- '-- uptime: %s\n' "$(cut -d' ' -f1 /proc/uptime 2>/dev/null)"
        printf -- '-- load  : %s\n' "$(cut -d' ' -f1-3 /proc/loadavg 2>/dev/null)"
        printf -- '%s\n' "$M_DOC_MOD"
        grep -E '^(lkm4ctr|droidspaces_core|vkms|mali_nsfix|midas_nsfix) ' \
            /proc/modules 2>/dev/null \
            | awk '{printf "   %-16s ref=%-4s size=%s\n", $1, $3, $2}'
        printf -- '%s\n' "$(msg "$M_DOC_R128" "$([ -e /dev/dri/renderD128 ] && msg "$M_DOC_YES" || msg "$M_DOC_NO")")"
        printf -- '%s\n' "$M_DOC_DMESG"
        # The vendor watchdog dumps every CPU on one kick (MTK prints
        # [wdk-c] / wdt_dump_cntcv) and it is not our crash; it would push the
        # useful lines out of this 40-line tail. Drop it and the heartbeat.
        dmesg 2>/dev/null \
            | grep -vE '\[wdk-[ck]\]|wdt_dump_cntcv|panic_logger: periodic' \
            | tail -40

        #
        # Our own log goes in separately: the dmesg tail is easily flooded by charging/Bluetooth/CCCI spam,
        # pushing out the "how far did service.sh get" lines we actually want. The snapshot includes this section,
        # so afterwards hang-report.txt alone is enough.
        printf -- '%s\n' "$M_DOC_MLOG"
        tail -30 "$LOG" 2>/dev/null
    } > "$SNAP.tmp" 2>/dev/null
    mv -f "$SNAP.tmp" "$SNAP" 2>/dev/null
    sync
}

snapshot_watchdog() {
    local i=0
    snapshot_once
    while [ "$i" -lt 40 ]; do
        sleep 15
        i=$((i + 1))
        snapshot_once
    done
}

# Take a "load complete" snapshot right away (runs in the background, does not block exit)
( snapshot_watchdog ) >/dev/null 2>&1 &

dlog "${M_LOG_DONE}${M_LOG_DONE_HINT}"
exit 0
