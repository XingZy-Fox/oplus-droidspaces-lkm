#!/system/bin/sh
# post-fs-data.sh - boot-loop guard
#
# This module insmods into the kernel and rewrites function entries. If one
# build panics on a specific kernel, the result is reboot -> panic -> endless
# loop, leaving only a manual safe-mode entry.
#
# So keep a counter:
#   +1 on every boot; boot-completed.sh clears it after a successful boot.
#   After 3 failed boots in a row, create "disable" so the device boots again.
#
# It only counts and writes files, loads nothing, and costs microseconds - fine
# even in the blocking post-fs-data stage.

MODDIR=${0%/*}
[ "$MODDIR" = "$0" ] && MODDIR=.

# Catalog: human-readable lines follow the system language.
[ -f "$MODDIR/i18n.sh" ] && . "$MODDIR/i18n.sh"
COUNT=/data/adb/droidspaces_lkm.bootcount
LIMIT=3

# State directory shared with service.sh
STATE_DIR=/data/adb/droidspaces_lkm.d
LOG=/data/adb/droidspaces_lkm.log
SNAP=$STATE_DIR/snapshot.txt
PREV=$STATE_DIR/prev-boot.txt
HANG=$STATE_DIR/hang-report.txt
mkdir -p "$STATE_DIR" 2>/dev/null
chmod 755 "$STATE_DIR" 2>/dev/null

# Log to the kernel log too. KernelSU's bugreport exports dmesg by content and
# never captures /data/local/tmp, so a file-only log would be invisible.
plog() {
    _line="[$(date '+%m-%d %H:%M:%S')] $*"
    printf '%s\n' "$_line" >> "$LOG" 2>/dev/null
    printf '<6>droidspaces_lkm: %s\n' "$*" > /dev/kmsg 2>/dev/null
    return 0
}

# The snapshot from the previous boot is the hang scene. Freeze it at the start
# of this boot, otherwise service.sh's snapshot guard overwrites snapshot.txt
# with this boot and the last state of the hang is lost forever.
if [ -f "$SNAP" ]; then
    cp -f "$SNAP" "$PREV" 2>/dev/null
fi

# ---------------------------------------------------------------------------
# pstore scene: keep one copy of the LAST REAL kernel crash, if any
#
# Many vendor kernels (MTK/OPLUS among them) write the console into ramoops on
# every normal reboot too, so "console-ramoops is non-empty" does NOT mean the
# last boot crashed - the record often just ends with
# "reboot: Restarting system". Only copy when the record carries a panic
# marker.
#
# Division of labour with the breadcrumb below:
#   breadcrumb -> hang (no panic), the module name is still in "loading"
#   pstore     -> real panic (BUG/Oops/panic_on_oops), dumped by the kernel
#
# Keep exactly two files, panic-latest.txt and panic-prev.txt, and rotate only
# when the content changed: ramoops is never cleared by reading it, so without
# the content check every boot would add an identical copy.
#
# Why capture it automatically: issue #1 (5.10.269-gki) reported endless
# reboots and we asked for "cat /sys/fs/pstore/console-ramoops", but it never
# arrived - most users either reboot immediately and lose ramoops, or cannot
# boot at all.
#
# Never clear pstore: it belongs to the system and ramoops rotates on its own.
# ---------------------------------------------------------------------------
_ps=/sys/fs/pstore
_ps_marker='Kernel panic|Oops:|BUG: |Unable to handle kernel|Internal error|hung task|soft lockup|RCU stall'
_ps_crash=0
for _f in "$_ps"/console-ramoops* "$_ps"/dmesg-ramoops*; do
    [ -f "$_f" ] && [ -s "$_f" ] || continue
    if grep -qE "$_ps_marker" "$_f" 2>/dev/null; then
        _ps_crash=1
    fi
done
if [ "$_ps_crash" = 1 ]; then
    _tmp="$STATE_DIR/.pstore.tmp"
    {
        printf '%s\n' "$M_PSTORE_HEAD"
        printf '%s\n' "$(msg "$M_PSTORE_KERNEL" "$(uname -r)")"
        printf '%s\n\n' "$M_PSTORE_NOTE"
        for _f in "$_ps"/console-ramoops* "$_ps"/dmesg-ramoops*; do
            [ -f "$_f" ] || continue
            [ -s "$_f" ] || continue
            printf -- '--- %s ---\n' "$(basename "$_f")"
            cat "$_f"
            printf '\n'
        done
    } > "$_tmp" 2>/dev/null
    if [ -s "$_tmp" ] && ! cmp -s "$_tmp" "$STATE_DIR/panic-latest.txt"; then
        mv -f "$STATE_DIR/panic-latest.txt" "$STATE_DIR/panic-prev.txt" 2>/dev/null
        mv -f "$_tmp" "$STATE_DIR/panic-latest.txt" 2>/dev/null
        sync
        plog "$(msg "$M_PSTORE_SAVED" "$STATE_DIR/panic-latest.txt")"
        plog "$M_PSTORE_ATTACH"
    else
        rm -f "$_tmp" 2>/dev/null
    fi
fi
# Old timestamped copies: a normal reboot left no panic marker, drop those.
# A record that really contains a crash is kept.
for _old in "$STATE_DIR"/pstore-*.txt; do
    [ -f "$_old" ] || continue
    grep -qE "$_ps_marker" "$_old" 2>/dev/null || rm -f "$_old" 2>/dev/null
done

# ---------------------------------------------------------------------------
# Breadcrumb: did the last boot die while insmod'ing a module?
#
# service.sh writes the module name to "loading" and syncs before each insmod,
# deleting it on success. If it is still there, the last boot died loading that
# module - a named conclusion, not a guess.
#
# Blacklist it directly instead of making the user retry reboots: a boot hang
# is the worst failure mode.
# ---------------------------------------------------------------------------
if [ -f "$STATE_DIR/loading" ]; then
    _dead=$(head -1 "$STATE_DIR/loading" 2>/dev/null)
    if [ -n "$_dead" ]; then
        plog "$(msg "$M_BLACKLIST_ADD" "$_dead")"
        printf '%s\n' "$_dead" >> "$STATE_DIR/blacklist" 2>/dev/null
        sort -u "$STATE_DIR/blacklist" -o "$STATE_DIR/blacklist" 2>/dev/null
        cp -f "$STATE_DIR/loading" "$STATE_DIR/crash-module.txt" 2>/dev/null
        rm -f "$STATE_DIR/loading"
        sync
    fi
fi

cur=$(cat "$COUNT" 2>/dev/null)
case "$cur" in
    ''|*[!0-9]*) cur=0 ;;
esac
cur=$((cur + 1))
echo "$cur" > "$COUNT"

if [ "$cur" -gt "$LIMIT" ]; then
    # Too many failures in a row: disable and keep the evidence.
    # Save the final snapshot of the hang separately - it is the only record of
    # where it stopped and must not be overwritten next round.
    # Prefer prev-boot.txt; the first boot after an upgrade may not have it.
    if [ -f "$PREV" ]; then
        cp -f "$PREV" "$HANG" 2>/dev/null
    elif [ -f "$SNAP" ]; then
        cp -f "$SNAP" "$HANG" 2>/dev/null
    fi
    touch "$MODDIR/disable"
    plog "$(msg "$M_AUTO_DISABLE" "$((cur - 1))")"
    plog "$M_AUTO_DISABLE_HINT"
    plog "      adb pull /data/adb/droidspaces_lkm.log"
    echo 0 > "$COUNT"
fi
