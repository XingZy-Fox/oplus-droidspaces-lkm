#!/system/bin/sh
# uninstall.sh - runs on uninstall
#
# Deliberately no rmmod here.
#
# These modules provide namespaces, filesystems and character devices that
# running processes or containers may still hold (a container's nsproxy can
# point at one the module created). Unloading frees those structures while the
# kernel still uses them from another context - a panic, not a clean exit.
#
# The modules stay resident until the next reboot; the module directory is
# gone by then, so nothing loads them again.

rm -rf /data/adb/droidspaces_lkm.d
rm -f /data/adb/droidspaces_lkm.log /data/adb/droidspaces_lkm.log.old
