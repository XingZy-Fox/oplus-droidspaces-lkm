#!/system/bin/sh
MODDIR=${0%/*}
[ "$MODDIR" = "$0" ] && MODDIR=.

# String catalog: human-readable lines follow the system language.
[ -f "$MODDIR/i18n.sh" ] && . "$MODDIR/i18n.sh"
# boot-completed.sh - clear the boot counter only after Android really booted
#
# Why not in service.sh:
#   It used to clear as soon as service.sh finished. But the modules are
#   insmod'd from service.sh itself: if loading succeeds and the system hangs
#   afterwards, the counter was already cleared and the guard never triggers.
#   That happened: service.sh printed "=== done ===" and the system hung, with
#   only a manual boot into safe mode to recover.
#
#   boot-completed is called by KernelSU after the system finished booting
#   (zygote and system_server are up), so a hang cannot be mistaken for success.
#
# This script must be fast: it changes no logic, it deletes one file.

rm -f /data/adb/droidspaces_lkm.bootcount

# Boot succeeded: leave one line in the kernel log and one in the persistent
# log, so a bugreport shows whether this boot actually completed.
_msg="$M_LOG_BOOT_OK"
printf '%s
' "[$(date '+%m-%d %H:%M:%S')] $_msg" >> /data/adb/droidspaces_lkm.log 2>/dev/null
printf '<6>droidspaces_lkm: %s
' "$_msg" > /dev/kmsg 2>/dev/null
exit 0
