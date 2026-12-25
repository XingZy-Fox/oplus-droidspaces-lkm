#!/system/bin/sh
# action.sh - KernelSU module "Action" button
#
# Purpose: a one-screen verdict of what actually works right now. Pasting it
# into an issue covers most problems (module loaded, right KMI, capabilities).
#
# i18n: strings come from i18n.sh and follow the system language. But the
# [OK] / [FAIL] / [--] / [SYM] markers, symbol names and KMI labels are never
# translated: they are machine-readable and must stay greppable across locales.

MODDIR=${0%/*}
[ "$MODDIR" = "$0" ] && MODDIR=.
LOG=/data/adb/droidspaces_lkm.log
STATE_DIR=/data/adb/droidspaces_lkm.d

# Subcommands:
#   action.sh route auto|anland6|desktop5   switch the display route (writes module/route, reboot to apply)
#   action.sh doctor                        print the diagnostics section only
case "${1:-}" in
    route)
        _r=$(printf '%s' "${2:-}" | tr '[:upper:]' '[:lower:]')
        case "$_r" in
            auto|anland6|desktop5) ;;
            *) echo "usage: action.sh route auto|anland6|desktop5" >&2; exit 2 ;;
        esac
        if ! printf '%s\n' "$_r" > "$MODDIR/route" 2>/dev/null; then
            echo "write route failed: $MODDIR/route" >&2
            exit 1
        fi
        echo "route -> $_r (reboot to apply)"
        exit 0
        ;;
esac

# `action.sh doctor`: diagnostics only (state/load/exports/capabilities), no log tail.
# KernelSU's Action button calls this script without arguments; the default path
# is unchanged.
_DOCTOR=0
[ "${1:-}" = "doctor" ] && _DOCTOR=1

# shellcheck source=i18n.sh
[ -f "$MODDIR/i18n.sh" ] && . "$MODDIR/i18n.sh"

echo "=== Droidspaces LKM ==="
echo "${M_KERNEL}: $(uname -r)"
echo "${M_MODULE_VER}: $(grep -m1 '^version=' "$MODDIR/module.prop" 2>/dev/null | cut -d= -f2)"
echo "${M_ARCH}: $(uname -m)"
echo "${M_ROUTE_NOW}: $(cat "$MODDIR/route" 2>/dev/null || echo auto)"
echo

echo "=== ${M_SEC_STATE} ==="
count=$(cat /data/adb/droidspaces_lkm.bootcount 2>/dev/null)
echo "${M_BOOTCOUNT}: ${count:-$M_NONE}${M_BOOTCOUNT_HINT}"
if [ -f "$MODDIR/disable" ]; then
    echo "${M_DISABLE}: ${M_DISABLE_YES}"
else
    echo "${M_DISABLE}: ${M_DISABLE_NO}"
fi
if [ -f "$STATE_DIR/hang-report.txt" ]; then
    echo "${M_HANG_REPORT}: ${M_HANGREPORT_HAS} ($(wc -c < "$STATE_DIR/hang-report.txt" 2>/dev/null || echo 0) bytes)"
    echo "          /data/adb/droidspaces_lkm.d/hang-report.txt"
else
    echo "${M_HANG_REPORT}: ${M_NONE}"
fi
snap_age=""
if [ -f "$STATE_DIR/snapshot.txt" ]; then
    snap_age=$(wc -c < "$STATE_DIR/snapshot.txt" 2>/dev/null)
fi
echo "${M_SNAPSHOT}: ${snap_age:-$M_NONE} bytes"
if [ -f "$STATE_DIR/crash-module.txt" ]; then
    echo "${M_LASTCRASH}: $(cat "$STATE_DIR/crash-module.txt" 2>/dev/null) ${M_LASTCRASH_HINT}"
fi
for _p in "$STATE_DIR/panic-latest.txt" "$STATE_DIR/panic-prev.txt"; do
    if [ -f "$_p" ]; then
        echo "${M_PANIC_LOG}: $_p ($(wc -c < "$_p" 2>/dev/null || echo 0) bytes)"
    fi
done
if [ -f "$STATE_DIR/blacklist" ]; then
    echo "${M_BLACKLIST}: $(tr '\n' ' ' < "$STATE_DIR/blacklist" 2>/dev/null)"
fi
echo

echo "=== ${M_SEC_LOAD} ==="
if lsmod | grep -qE '^(lkm4ctr|droidspaces_core)'; then
    lsmod | grep -E '^(lkm4ctr|droidspaces_core|vkms|mali_nsfix|midas_nsfix)'
else
    echo "${M_NOT_LOADED}"
fi
echo

# Per-module load switches (hand-written ko_switch). Print each module's intent as
# one machine-readable line: switch=<1|0|default> loaded=<yes|no>, language
# independent so scripts and issue templates can grep it. default = no ko_switch
# entry, so the legacy switch/route/default applies.
echo "=== ${M_SEC_KOSWITCH} ==="
[ -r "$MODDIR/ko_switch" ] || echo "  (${M_KO_FILE_ABSENT})"
for _kn in droidspaces_core mali_nsfix midas_nsfix vkms; do
    _kv=""
    if [ -r "$MODDIR/ko_switch" ]; then
        _kv=$(grep -E "^${_kn}=" "$MODDIR/ko_switch" 2>/dev/null | tail -1 | cut -d= -f2)
    fi
    case "$_kv" in 1|0) : ;; *) _kv=default ;; esac
    _ld=no; grep -q "^${_kn} " /proc/modules 2>/dev/null && _ld=yes
    echo "  ko_mod ${_kn} switch=${_kv} loaded=${_ld}"
done
# Component blacklist of droidspaces_core: one line each, language independent.
# Names match the component table in src/core/core_main.c; no file = all enabled.
echo "=== ${M_SEC_COMPONENTS} ==="
_bl=$(cat /sys/module/droidspaces_core/parameters/component_blacklist 2>/dev/null)
for _cn in lkm4ctr pids cpu uart_guard devtmpfs ip6nat macvlan; do
    case ",${_bl}," in
        *",${_cn},"*) _cst=yes ;;
        *)             _cst=no ;;
    esac
    echo "  ko_comp ${_cn} blacklisted=${_cst}"
done
echo

echo "=== ${M_SEC_EXPORT} ==="
# The build writes each .ko's undefined symbols to ko/symcheck-<kmi>.txt.
# Look them up in /proc/kallsyms' __ksymtab_ entries to name exactly what this
# kernel lacks, without needing dmesg (unreadable on some vendor kernels).
_kmi=""
# Do not copy service.sh's first pattern (*android14*-6.1*): it needs the literal
# "-6.1" in the release string, but a real one is 6.1.157-android14-11-o-g... with
# only "6.1.157-". service.sh gets the right KMI through its androidNN + X.Y
# fallback; do the same here.
_krel=$(uname -r)
_kandroid=$(echo "$_krel" | grep -oE 'android[0-9]+' | head -1)
_kmajor=$(echo "$_krel" | grep -oE '^[0-9]+[.][0-9]+' | head -1)
if [ -n "$_kandroid" ] && [ -n "$_kmajor" ]; then
    _kmi="${_kandroid}-${_kmajor}"
fi
# Fallback: service.sh logs the derived KMI at boot, read it from there
if [ -z "$_kmi" ] && [ -f "$LOG" ]; then
    _kmi=$(grep -a 'kmi:' "$LOG" 2>/dev/null | tail -1 | sed 's/.*kmi:[[:space:]]*//' | tr -d ' \r')
    case "$_kmi" in android*) ;; *) _kmi="" ;; esac
fi
_sf="$MODDIR/ko/symcheck-${_kmi}.txt"
if [ -z "$_kmi" ]; then
    echo "  [--]   ${M_EXPORT_NONE}"
elif [ ! -f "$_sf" ]; then
    echo "  [--]   $(msg "$M_EXPORT_NOFILE" "$_kmi")"
else
    # Read /proc/kallsyms once.
    #
    # It used to grep the whole file per symbol: hundreds of dependencies times
    # 200k+ lines on CONFIG_KALLSYMS_ALL=y, which looked like a hang in
    # KernelSU's Action button. Now extract the exported names (after
    # __ksymtab_) once and compare with a single awk pass.
    _have=$(mktemp)
    grep -a '__ksymtab_' /proc/kallsyms 2>/dev/null \
        | sed 's/.*__ksymtab_//' | sort -u > "$_have"

    _miss=$(awk '
        FNR == NR { have[$1] = 1; next }
        NF >= 2 && !($2 in have) { n++ }
        END { print n + 0 }
    ' "$_have" "$_sf" 2>/dev/null)
    _miss=${_miss:-0}

    if [ "$_miss" -eq 0 ]; then
        echo "  [OK]   ${M_EXPORT_ALL_OK}"
    else
        # The [SYM] marker is not translated; the description comes from i18n
        awk -v fmt="$M_EXPORT_MISS_ONE" '
            FNR == NR { have[$1] = 1; next }
            NF >= 2 && !($2 in have) { printf "  [SYM]  "; printf fmt "\n", $1, $2 }
        ' "$_have" "$_sf" 2>/dev/null
        echo "         $(msg "$M_EXPORT_MISS_HEAD" "$_miss")"
        echo "         ${M_EXPORT_MISS_TAIL}"
    fi
    rm -f "$_have"
fi
echo

echo "=== ${M_SEC_CAPS} ==="
userns=$(unshare -U readlink /proc/self/ns/user 2>/dev/null)
hostns=$(readlink /proc/self/ns/user 2>/dev/null)
if [ -n "$userns" ] && [ "$userns" != "$hostns" ]; then
    echo "  [OK]   ${M_CAP_USERNS} ($userns)"
else
    echo "  [FAIL] ${M_CAP_USERNS}"
fi

# PID + mount namespace combination, without -U: containers use the host user
# namespace, and -U enters a new userns whose root cannot mount proc (kernel
# userns mount restriction), producing a FAIL unrelated to the module. service.sh
# uses the same form.
if unshare -pmf true 2>/dev/null; then
    echo "  [OK]   ${M_CAP_PIDMNT}"
else
    echo "  [FAIL] ${M_CAP_PIDMNT}"
fi

# Mount /proc inside a container, onto a temp dir instead of over /proc:
# mounting over an existing mount point fails with EPERM in a userns and would
# pollute this session.
#
# Use /mnt, not /data/local/tmp: this script runs as root and /data/local/tmp is
# world-writable, so a user could pre-create a symlink to a sensitive directory
# and root's mount would follow it. /mnt is root-only (the devtmpfs probe below
# uses it too). The -L check bails out if it ever became a link.
_procmnt=/mnt/.dsp_proctest
if [ -L "$_procmnt" ]; then
    # A symlink elsewhere (-L does not follow): never mount through it.
    # Do not use [ ! -d ] alone: -d follows the link and would accept it.
    echo "  [FAIL] ${M_CAP_PROC}"
else
    mkdir -p "$_procmnt" 2>/dev/null
    if unshare -pf mount -t proc proc "$_procmnt" 2>/dev/null; then
        echo "  [OK]   ${M_CAP_PROC}"
        umount "$_procmnt" 2>/dev/null
        rmdir "$_procmnt" 2>/dev/null
    else
        echo "  [FAIL] ${M_CAP_PROC}"
    fi
fi

# /proc/filesystems is "nodev<TAB>devtmpfs": the fs name is the last column.
# Matching ^devtmpfs never hits - that bug made the Action button always report
# "devtmpfs not registered" while droidspaces check showed [v] devtmpfs support.
if awk '{print $NF}' /proc/filesystems 2>/dev/null | grep -qx devtmpfs; then
    # probe=2 only registers the filesystem (no device_add hook), so it mounts
    # empty. Registration is enough for Droidspaces; report the node count as-is.
    n=0
    mkdir -p /mnt/.dsp_devtest 2>/dev/null
    if mount -t devtmpfs devtmpfs /mnt/.dsp_devtest 2>/dev/null; then
        n=$(ls /mnt/.dsp_devtest 2>/dev/null | wc -l)
        umount /mnt/.dsp_devtest 2>/dev/null
        rmdir /mnt/.dsp_devtest 2>/dev/null
        echo "  [OK]   $(msg "$M_CAP_DEVTMPFS" "$n")"
    else
        rmdir /mnt/.dsp_devtest 2>/dev/null
        echo "  [--]   ${M_CAP_DEVTMPFS_MNT}"
    fi
else
    echo "  [--]   ${M_CAP_DEVTMPFS_NO}"
fi

# systemd inside the container mounts /run as tmpfs, where resolvconf's setfacl
# and NixOS suid-sgid wrappers' setcap land. Some vendor kernels disable
# CONFIG_TMPFS_XATTR / CONFIG_TMPFS_POSIX_ACL, and both calls then fail with
# Operation not supported - a compile-time feature an LKM cannot add, so the
# container must work around it. GKI enables IKCONFIG, so /proc/config.gz tells;
# kernels without it report NA.
#
# DSL_KERNEL_CONFIG overrides the config source (CI uses fixtures).
# .gz goes through zcat, plain text through cat.
DSL_KERNEL_CONFIG=${DSL_KERNEL_CONFIG:-/proc/config.gz}

# The only config reader; always pipe it into grep.
#
# Never store the whole config in a variable and printf it: Android's
# /system/bin/printf is external (toybox) and a single argument is limited by
# MAX_ARG_STRLEN (128KB), while a GKI config is ~260KB decompressed. printf then
# fails with "Argument list too long", grep sees nothing and every tmpfs /
# netfilter verdict is wrong.
_kcfg_read() {
    case "$DSL_KERNEL_CONFIG" in
        *.gz|*.xz) zcat "$DSL_KERNEL_CONFIG" 2>/dev/null ;;
        *)         cat "$DSL_KERNEL_CONFIG" 2>/dev/null ;;
    esac
}

if [ -r "$DSL_KERNEL_CONFIG" ]; then
    cfg=$(_kcfg_read | grep -E '^CONFIG_TMPFS_(XATTR|POSIX_ACL)=')
    if printf '%s\n' "$cfg" | grep -q '^CONFIG_TMPFS_XATTR=y' && \
       printf '%s\n' "$cfg" | grep -q '^CONFIG_TMPFS_POSIX_ACL=y'; then
        echo "  [OK]   ${M_CAP_TMPFS}"
    else
        echo "  [--]   ${M_CAP_TMPFS_NO}"
    fi
else
    echo "  [NA]   ${M_CAP_TMPFS_NA}"
fi

# Docker / iptables capabilities (the root cause of issue #5).
#
# GKI kernels ship no nf_tables: iptables-nft has no usable ABI and fails with
# "Could not fetch rule set generation id: Invalid argument". GKI also lacks
# CONFIG_BRIDGE_NETFILTER (not even br_netfilter.c), so docker's default bridge
# network gets no NAT.
#
# Both are compile-time settings no module can add. Report them so users know
# to use iptables-legacy + --network=host (README section 10.5).
#
# Reuse the _kcfg_read pipe; never keep the whole config in a variable.
if [ -r "$DSL_KERNEL_CONFIG" ]; then
    _nfcfg=$(_kcfg_read |
        grep -E '^CONFIG_(NF_TABLES|BRIDGE_NETFILTER|IP_NF_IPTABLES|NETFILTER_XTABLES_COMPAT|IP_NF_NAT)=')
    _nft=$(printf '%s\n' "$_nfcfg" | grep -E '^CONFIG_NF_TABLES=' | head -1 | cut -d= -f2)
    _brf=$(printf '%s\n' "$_nfcfg" | grep -E '^CONFIG_BRIDGE_NETFILTER=' | head -1 | cut -d= -f2)
    _ipt=$(printf '%s\n' "$_nfcfg" | grep -E '^CONFIG_IP_NF_IPTABLES=' | head -1 | cut -d= -f2)
    _xtc=$(printf '%s\n' "$_nfcfg" | grep -E '^CONFIG_NETFILTER_XTABLES_COMPAT=' | head -1 | cut -d= -f2)
    _nat=$(printf '%s\n' "$_nfcfg" | grep -E '^CONFIG_IP_NF_NAT=' | head -1 | cut -d= -f2)

    # nft kernel ABI: only =y works directly; =m needs the module loaded.
    case "$_nft" in
        y) _nf_nft=yes; echo "  [OK]   ${M_CAP_NF_NFT}" ;;
        m) _nf_nft=no;  echo "  [--]   ${M_CAP_NF_NFT_MOD}" ;;
        *) _nf_nft=no;  echo "  [--]   ${M_CAP_NF_NFT_NO}" ;;
    esac

    # legacy iptables: xtables compat layer + IPv4 NAT.
    # =m in the config but already running (/proc/net/ip_tables_names exists)
    # counts as usable - that is the real state, config only says "can".
    _nf_legacy=no
    if [ "$_ipt" = "y" ] && [ "$_xtc" = "y" ] && [ "$_nat" = "y" ]; then
        _nf_legacy=yes
    elif [ -e /proc/net/ip_tables_names ]; then
        _nf_legacy=yes
    fi
    if [ "$_nf_legacy" = "yes" ]; then
        echo "  [OK]   ${M_CAP_NF_LEGACY}"
    else
        echo "  [--]   ${M_CAP_NF_LEGACY_NO}"
    fi

    # bridge netfilter: prerequisite for NAT in docker's default bridge mode.
    case "$_brf" in
        y) echo "  [OK]   ${M_CAP_NF_BRIDGE}"; _nf_brf=yes ;;
        *) echo "  [--]   ${M_CAP_NF_BRIDGE_NO}"; _nf_brf=no ;;
    esac

    # Machine-readable line: greppable by scripts and issue templates.
    echo "  nft_status nf_tables=${_nf_nft} legacy=${_nf_legacy} ipv4_nat=${_nat:-no} bridge_netfilter=${_nf_brf}"
else
    echo "  [NA]   ${M_CAP_NF_NA}"
    echo "  nft_status nf_tables=unknown legacy=unknown ipv4_nat=unknown bridge_netfilter=unknown"
fi

# Two distinct parts of the display chain:
#   /dev/mali0         - device node mapped by Droidspaces --hw-access; mali_nsfix
#                        only lets container processes create a GPU context with it.
#   /dev/dri/renderD128 - DRM render node, needed only by a standard Wayland
#                        compositor (5.x / self-composited desktop), provided by
#                        vkms; 6.x waylandbridge uses /dev/mali0 directly.
if [ -e /dev/mali0 ]; then
    echo "  [OK]   ${M_DISP_MALI0}"
else
    echo "  [--]   ${M_DISP_MALI0_NO}"
fi
if lsmod | grep -q '^mali_kbase'; then
    echo "  [OK]   ${M_DISP_KBASE}"
else
    echo "  [--]   ${M_DISP_KBASE_NO}"
fi

# vkms is not loaded by default. Whether it is needed depends on the desktop
# route (6.x waylandbridge does not; 5.x / self-composited does), so absence
# alone is not a failure. FAIL only when enable_vkms is set but the node is gone.
if [ -e /dev/dri/renderD128 ]; then
    echo "  [OK]   ${M_CAP_VKMS}"
elif [ -f "/data/adb/modules/droidspaces_lkm/enable_vkms" ]; then
    echo "  [FAIL] ${M_CAP_VKMS_NO} (enable_vkms is set)"
else
    echo "  [--]   ${M_CAP_VKMS_NO} (${M_VKMS_HINT})"
fi

# Mali: /dev/mali0 means a Mali platform, where mali_nsfix decides whether a
# container can create a GPU context. Devices without it get [--], not a
# misleading FAIL.
#
# Beyond [OK]/[FAIL], dump the module's own state: armed / probe availability /
# layout check / bound driver / interception counters.
if [ -e /dev/mali0 ] || lsmod | grep -q '^mali_kbase'; then
    if ! lsmod | grep -q '^mali_nsfix'; then
        echo "  [FAIL] ${M_MALI_NOT_LOADED}"
    else
        _p=/sys/module/mali_nsfix/parameters
        _act=$(cat "$_p/nshf_active" 2>/dev/null)
        _probe=$(cat "$_p/nshf_probe_ok" 2>/dev/null)
        _lay=$(cat "$_p/nshf_layout_valid" 2>/dev/null)
        _drv=$(cat "$_p/nshf_driver" 2>/dev/null)
        _seen=$(cat "$_p/nshf_seen" 2>/dev/null)
        _hits=$(cat "$_p/nshf_hits" 2>/dev/null)
        # Mixed representations: nshf_active is int (1/0 in sysfs), while
        # nshf_probe_ok / nshf_layout_valid are bool (Y/N). Accept both.
        case "$_act" in
            1|Y|y) echo "  [OK]   ${M_MALI_ACTIVE} (${M_MALI_DRIVER}=${_drv:-?})" ;;
            *) echo "  [FAIL] ${M_MALI_DRY}" ;;
        esac
        case "$_probe" in
            1|Y|y) echo "  [OK]   ${M_MALI_PROBE_OK}" ;;
            *) echo "  [FAIL] ${M_MALI_PROBE_NO}" ;;
        esac
        case "$_lay" in
            1|Y|y) : ;;
            *) echo "  [FAIL] ${M_MALI_LAYOUT_BAD}" ;;
        esac
        printf "         %s\n" "$(printf "$M_MALI_COUNT" "${_seen:-?}" "${_hits:-?}")"
        # Machine-readable line: greppable by scripts and issue templates.
        echo "  nshf_status active=${_act:-?} probe_ok=${_probe:-?} layout=${_lay:-?} driver=${_drv:-?} seen=${_seen:-?} hits=${_hits:-?}"
    fi
else
    echo "  [--]   ${M_MALI_NA}"
fi

# OnePlus oplus_bsp_midas: its cpufreq accounting vendor hook calls
# find_task_by_vpid(task_tgid_nr(p)) from a possibly non-initial PID namespace
# and dereferences the NULL it gets. midas_nsfix redirects only that module's
# lookups to the accounting task's group leader. Devices without oplus_bsp_midas get [--], not FAIL.
if [ -d /sys/module/oplus_bsp_midas ] || lsmod | grep -q '^oplus_bsp_midas'; then
    if ! lsmod | grep -q '^midas_nsfix'; then
        echo "  [FAIL] ${M_MIDAS_NOT_LOADED}"
    else
        _p=/sys/module/midas_nsfix/parameters
        _act=$(cat "$_p/mnsf_active" 2>/dev/null)
        _probe=$(cat "$_p/mnsf_probe_ok" 2>/dev/null)
        _lay=$(cat "$_p/mnsf_layout_valid" 2>/dev/null)
        _drv=$(cat "$_p/mnsf_driver" 2>/dev/null)
        _hits=$(cat "$_p/mnsf_hits" 2>/dev/null)
        # mnsf_active is int (1/0), mnsf_probe_ok / mnsf_layout_valid are bool
        # (Y/N in sysfs). Accept both.
        case "$_act" in
            1|Y|y) echo "  [OK]   ${M_MIDAS_ACTIVE} (${M_MIDAS_DRIVER}=${_drv:-?})" ;;
            *) echo "  [FAIL] ${M_MIDAS_DRY}" ;;
        esac
        case "$_probe" in
            1|Y|y) echo "  [OK]   ${M_MIDAS_PROBE_OK}" ;;
            *) echo "  [FAIL] ${M_MIDAS_PROBE_NO}" ;;
        esac
        case "$_lay" in
            1|Y|y) : ;;
            *) echo "  [FAIL] ${M_MIDAS_LAYOUT_BAD}" ;;
        esac
        printf "         %s\n" "$(printf "$M_MIDAS_HITS" "${_hits:-?}")"
        # Machine-readable line: greppable by scripts and issue templates.
        echo "  mnsf_status active=${_act:-?} probe_ok=${_probe:-?} layout=${_lay:-?} driver=${_drv:-?} hits=${_hits:-?}"
    fi
else
    echo "  [--]   ${M_MIDAS_NA}"
fi

# doctor ends here; the default path continues with the log tail.
[ "$_DOCTOR" = "1" ] && exit 0
echo

echo "=== ${M_SEC_LOG} ==="
tail -30 "$LOG" 2>/dev/null || echo "(no log)"