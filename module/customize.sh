# customize.sh - installer (KernelSU runs it after unpacking the zip)
#
# KernelSU "Module guide" rules:
#   - scripts derive their own directory with MODDIR=${0%/*}, never a hard-coded
#     /data/adb/modules/<id>
#   - install-time decisions only here; runtime logic belongs in service.sh
#   - SKIPUNZIP=0 unpacks normally; 1 means we unpack everything ourselves
#
# This module has no system/ overlay and needs no sepolicy.rule: it only puts
# a few .ko files into ko/, and service.sh loads them by KMI at late_start.

SKIPUNZIP=0

# String language directory: follow the system language during install.
# shellcheck source=i18n.sh
[ -f "${MODPATH:-.}/i18n.sh" ] && . "${MODPATH:-.}/i18n.sh"
[ -f "${0%/*}/i18n.sh" ] && . "${0%/*}/i18n.sh"

ui_print " "
ui_print "*********************************"
ui_print "  Droidspaces LKM"
ui_print "  ${M_INSTALL_TAGLINE}"
ui_print "*********************************"
ui_print " "

# arm64 only: every .ko is aarch64
case "$(uname -m)" in
    aarch64|arm64) ;;
    *)
        ui_print "! ${M_ARCH_UNSUPPORTED}$(uname -m)"
        abort "  ${M_INSTALL_ABORTED}"
        ;;
esac

KREL=$(uname -r)
ui_print "- ${M_KERNEL}: $KREL"

# Show which KMI will be selected so a wrong package is obvious (issues/1).
major=$(echo "$KREL" | grep -oE '^[0-9]+[.][0-9]+')
case "$major" in
    5.10) ui_print "- ${M_KERNEL_LINE}: 5.10 (Android 12 / 13)" ;;
    5.15) ui_print "- ${M_KERNEL_LINE}: 5.15 (Android 13 / 14)" ;;
    6.1)  ui_print "- ${M_KERNEL_LINE}: 6.1 (Android 14)" ;;
    6.6)  ui_print "- ${M_KERNEL_LINE}: 6.6 (Android 15)" ;;
    6.12) ui_print "- ${M_KERNEL_LINE}: 6.12 (Android 16)" ;;
    *)    ui_print "! ${M_KERNEL_UNSUPPORTED}: ${major:-?}" ;;
esac

ui_print "- ${M_COMPONENTS}: droidspaces_core / vkms / mali_nsfix / midas_nsfix"
ui_print "-                droidspaces_core: pids / cpu / uart_guard / devtmpfs / ip6nat"
ui_print "- ${M_LOAD_STAGE}"

# ---------------------------------------------------------------------------
# Generation check for single-KMI packages (5.10 and 5.15 each have two
# generations sharing one kernel version string)
#
# On 5.10 both android12-5.10 and android13-5.10 report 5.10.x and vermagic only
# compares down to 5.10 (see ko_vermagic_ok in service.sh), so the wrong package
# still "installs". The result is not an error but a hang on the namespace path
# (both issue #1 reporters had flashed an android12 package on an android13
# device with factory API level 33).
#
# The criterion is the FACTORY API level (ro.board.first_api_level), not the
# OTA-dependent ro.build.version.release. A multi-generation package (several
# entries in ko/) is checked by service.sh with the same rules instead.
# ---------------------------------------------------------------------------
pkg_android=""
case "$(ls ko/*.ko 2>/dev/null | head -1)" in
    *-android[0-9]*-*) pkg_android=$(ls ko/*.ko 2>/dev/null | head -1 | sed -E 's/.*-(android[0-9]+)-.*/\1/') ;;
esac
pkg_all_same=1
for f in ko/*.ko; do
    [ -f "$f" ] || continue
    a=$(echo "$f" | sed -E 's/.*-(android[0-9]+)-.*/\1/')
    [ "$a" = "$pkg_android" ] || pkg_all_same=0
done

dev_android=""
api=$(getprop ro.board.first_api_level 2>/dev/null | grep -oE '^[0-9]+')
[ -z "$api" ] && api=$(getprop ro.product.first_api_level 2>/dev/null | grep -oE '^[0-9]+')
case "$api" in
    31|32) dev_android=android12 ;;
    33)    dev_android=android13 ;;
    34)    dev_android=android14 ;;
    35)    dev_android=android15 ;;
    36)    dev_android=android16 ;;
    37)    dev_android=android17 ;;
    # Some vendors write first_api_level as YYYYMM; convert with a 2009 offset
    [0-9][0-9][0-9][0-9][0-9][0-9])
        dev_android=android$(( ${api:0:4} - 2009 )) ;;
esac

if [ -n "$pkg_android" ] && [ "$pkg_all_same" = 1 ]; then
    if [ -z "$dev_android" ]; then
        ui_print "! ${M_KMI_UNKNOWN}"
    elif [ "$pkg_android" != "$dev_android" ]; then
        ui_print "! ${M_KMI_MISMATCH_HEAD}"
        ui_print "!   $(msg "$M_KMI_MISMATCH" "$pkg_android" "$dev_android")"
        ui_print "! ${M_KMI_MISMATCH_TAIL}"
        abort "  ${M_INSTALL_ABORTED}"
    fi
fi
ui_print " "
ui_print "- ${M_RUNTIME_LOG}: /data/adb/droidspaces_lkm.log"
ui_print "- ${M_HANG_REPORT}: /data/adb/droidspaces_lkm.d/hang-report.txt"
ui_print "- ${M_STATUS_QUERY}"
ui_print " "

# description stays English as in the repo, never localised.
#
# Localising it would be a one-shot install-time write: after a language change
# the module page would still show the old language. KernelSU's module list is
# an English UI, so keep the description English. Only install prompts are
# localised (through i18n.sh).

# ---------------------------------------------------------------------------
# Display route (route): auto / anland6 / desktop5
#
# Upgrades keep the previous choice; a fresh install on MediaTek prompts with
# the volume keys. The manager only intercepts UI-level keys, so this reads raw
# evdev events; if none arrive the install is not blocked.
# ---------------------------------------------------------------------------
ROUTE_FILE="${MODPATH:-.}/route"
ROUTE_OLD=/data/adb/modules/droidspaces_lkm/route

route_valid() {
    case "$1" in
        auto|anland6|desktop5) return 0 ;;
        *) return 1 ;;
    esac
}

route_soc_is_mtk() {
    _p="$(getprop ro.board.platform 2>/dev/null)$(getprop ro.soc.model 2>/dev/null)$(getprop ro.hardware 2>/dev/null)"
    _p=$(printf '%s' "$_p" | tr '[:upper:]' '[:lower:]')
    case "$_p" in
        *mtk*|*mediatek*|*mt[0-9]*) return 0 ;;
        *) return 1 ;;
    esac
}

route_keytest() {
    command -v timeout >/dev/null 2>&1 || { echo none; return; }
    _out=$(timeout 8 getevent -ql 2>/dev/null | grep -m1 -E 'KEY_VOLUMEUP|KEY_VOLUMEDOWN|KEY_VOLUME')
    if [ -z "$_out" ]; then
        # Fallback: listen to each input device for one second
        for _d in /dev/input/event*; do
            [ -r "$_d" ] || continue
            _out=$(timeout 1 getevent -ql "$_d" 2>/dev/null | grep -m1 -E 'KEY_VOLUMEUP|KEY_VOLUMEDOWN|KEY_VOLUME')
            [ -n "$_out" ] && break
        done
    fi
    case "$_out" in
        *KEY_VOLUMEUP*) echo up ;;
        *KEY_VOLUMEDOWN*) echo down ;;
        *) echo none ;;
    esac
}

ROUTE=""
if [ -f "$ROUTE_OLD" ] && [ "$ROUTE_OLD" != "$ROUTE_FILE" ]; then
    ROUTE=$(cat "$ROUTE_OLD" 2>/dev/null)
fi
if route_valid "$ROUTE"; then
    ui_print "- $(printf "$M_ROUTE_KEEP" "$ROUTE")"
else
    if route_soc_is_mtk; then
        ui_print "! ${M_ROUTE_NEED}"
        ui_print "  ${M_ROUTE_OPT6}"
        ui_print "  ${M_ROUTE_OPT5}"
        ui_print "  ${M_ROUTE_WAIT}"
        case "$(route_keytest)" in
            up)   ROUTE=anland6 ;;
            down) ROUTE=desktop5 ;;
            *)    ROUTE=auto ;;
        esac
        [ "$ROUTE" = auto ] && ui_print "! ${M_ROUTE_NO_KEY}"
    else
        ROUTE=auto
        ui_print "- ${M_ROUTE_QUALCOMM}"
    fi
fi
printf '%s\n' "$ROUTE" > "$ROUTE_FILE" 2>/dev/null
ui_print "- $(printf "$M_ROUTE_SET" "$ROUTE")"
ui_print "- ${M_ROUTE_CHANGE}"

# Per-module load switches: keep an existing user file across upgrades.
# The packaged file is a comment-only template, so a fresh install still
# follows route/default for every module.
KO_SWITCH_FILE="${MODPATH:-.}/ko_switch"
KO_SWITCH_OLD=/data/adb/modules/droidspaces_lkm/ko_switch
if [ -f "$KO_SWITCH_OLD" ] && [ "$KO_SWITCH_OLD" != "$KO_SWITCH_FILE" ]; then
    cp -f "$KO_SWITCH_OLD" "$KO_SWITCH_FILE" 2>/dev/null
fi

# ---------------------------------------------------------------------------
# lkm/ candidate set and an install-time load attempt
#
# Copy the candidates for the device's KMI from ko/ to lkm/ and try to load
# droidspaces_core via ksud insmod, then lkm/lkmloader, then insmod. The result
# is reported but never aborts the install: service.sh retries at boot with the
# same KMI logic.
# ---------------------------------------------------------------------------
[ -f "$MODPATH/kmi.sh" ] && . "$MODPATH/kmi.sh"
[ -f "$MODPATH/ko.sh" ] && . "$MODPATH/ko.sh"
INSTALL_KMI=""
command -v dsl_detect_kmi >/dev/null 2>&1 && INSTALL_KMI=$(KREL="$KREL" dsl_detect_kmi 2>/dev/null)
ui_print "- $(msg "$M_LKM_KMI" "${INSTALL_KMI:-unknown}")"

if [ -n "$INSTALL_KMI" ] && [ -d "$MODPATH/ko" ]; then
    # The package ships every KMI; keep only this device's binaries and symbol
    # list so the installed module is small and unambiguous.
    for _f in "$MODPATH"/ko/*; do
        [ -f "$_f" ] || continue
        case "$(basename "$_f")" in
            *-"$INSTALL_KMI".ko|symcheck-"$INSTALL_KMI".txt) ;;
            *) rm -f "$_f" ;;
        esac
    done

    LKM_DIR="$MODPATH/lkm"
    rm -rf "$LKM_DIR"
    mkdir -p "$LKM_DIR"
    # vkms only helps on Mali platforms (Adreno has a native render node);
    # skip installing it elsewhere (typically Qualcomm).
    _keep_vkms() {
        case "$(getprop ro.hardware 2>/dev/null)" in
            *mt[0-9]*|*MT[0-9]*) return 0 ;;
        esac
        [ -e /dev/mali0 ] && return 0
        grep -q '^mali_kbase' /proc/modules 2>/dev/null && return 0
        return 1
    }
    for _m in lkm4ctr droidspaces_core mali_nsfix midas_nsfix vkms; do
        if [ "$_m" = vkms ] && ! _keep_vkms; then
            ui_print "- ${M_VKMS_SKIP}"
            continue
        fi
        _src="$MODPATH/ko/$_m-$INSTALL_KMI.ko"
        [ -f "$_src" ] && cp "$_src" "$LKM_DIR/"
    done
    if [ ! -f "$LKM_DIR/droidspaces_core-$INSTALL_KMI.ko" ]; then
        ui_print "! $(msg "$M_LKM_NO_CANDIDATE" "$INSTALL_KMI")"
    elif grep -q '^droidspaces_core ' /proc/modules 2>/dev/null; then
        ui_print "- $M_LKM_ALREADY"
    else
        _ko="$LKM_DIR/droidspaces_core-$INSTALL_KMI.ko"
        # Rewrite vermagic to the running kernel's release before trying; if it
        # does not fit, try with the packaged value anyway.
        type dsl_ko_vermagic_patch >/dev/null 2>&1 && dsl_ko_vermagic_patch "$_ko" 2>/dev/null
        _loaded=0
        if command -v ksud >/dev/null 2>&1; then
            _out=$(timeout 20 ksud insmod "$_ko" 2>&1) && _loaded=1
            [ "$_loaded" -eq 1 ] || ui_print "  [!] ksud insmod: $_out"
        fi
        if [ "$_loaded" -eq 0 ] && [ -x "$LKM_DIR/lkmloader" ]; then
            _out=$(timeout 20 "$LKM_DIR/lkmloader" "$_ko" 2>&1) && _loaded=1
            [ "$_loaded" -eq 1 ] || ui_print "  [!] lkmloader: $_out"
        fi
        if [ "$_loaded" -eq 0 ]; then
            _out=$(timeout 20 insmod "$_ko" 2>&1) && _loaded=1
            [ "$_loaded" -eq 1 ] || ui_print "  [!] insmod: $_out"
        fi
        if [ "$_loaded" -eq 1 ]; then
            ui_print "- $M_LKM_LOAD_OK"
        else
            ui_print "! $M_LKM_LOAD_FAIL"
        fi
    fi
fi

ui_print "${M_REBOOT_AFTER}"
ui_print " "
