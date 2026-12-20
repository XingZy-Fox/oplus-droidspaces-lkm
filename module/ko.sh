#!/system/bin/sh
# ko.sh - read and rewrite a .ko's vermagic (shared by service.sh and customize.sh)
#
# Single-binary pillar 3: before loading, rewrite the .ko vermagic to what the
# running kernel expects. .modinfo holds a NUL-terminated string like
# "vermagic=<release> <flags> aarch64" in a fixed-size field, so the replacement
# is in place and equal-or-shorter; a longer target is refused and the caller
# falls back to a per-KMI artifact, never a half write.
#
# Only the given file is modified; every failure returns non-zero. modversions
# is dropped at packaging time (tools/rewrite_ko.py --drop-versions); this
# handles vermagic only.

# dsl_ko_vermagic <ko>: print the full vermagic (without "vermagic="), non-zero on failure.
dsl_ko_vermagic() {
    local off
    off=$(LC_ALL=C grep -abo -m1 'vermagic=' "$1" 2>/dev/null | cut -d: -f1)
    [ -n "$off" ] || return 1
    dd if="$1" bs=1 skip=$((off + 9)) count=128 2>/dev/null | tr '\0' '\n' | head -1
}

# dsl_ko_vermagic_want <ko> [release]: the full vermagic the running kernel expects.
# release defaults to uname -r; the flags part is copied from the .ko itself
# (SMP/preempt/mod_unload/modversions/aarch64 come from the kernel config and
# do not change within a KMI family).
dsl_ko_vermagic_want() {
    local vm rel
    rel=${2:-$(uname -r)}
    vm=$(dsl_ko_vermagic "$1") || return 1
    case "$vm" in
        *" "*) printf '%s %s\n' "$rel" "${vm#* }" ;;
        *)     printf '%s\n' "$rel" ;;
    esac
}

# dsl_ko_vermagic_patch <ko> [release]: rewrite in place.
# 0 = already the target or rewritten; non-zero = unreadable, does not fit, or
# post-write verification failed.
dsl_ko_vermagic_patch() {
    local ko="$1" old new off
    old=$(dsl_ko_vermagic "$ko") || return 1
    new=$(dsl_ko_vermagic_want "$ko" "${2:-}") || return 1
    [ "$old" = "$new" ] && return 0
    [ ${#new} -le ${#old} ] || return 1
    off=$(LC_ALL=C grep -abo -m1 'vermagic=' "$ko" 2>/dev/null | cut -d: -f1)
    [ -n "$off" ] || return 1
    printf '%s' "$new" | dd of="$ko" bs=1 seek=$((off + 9)) conv=notrunc 2>/dev/null || return 1
    # Pad the rest of the old string with NUL (including its terminator), so
    # the field length is unchanged.
    dd if=/dev/zero of="$ko" bs=1 seek=$((off + 9 + ${#new})) \
        count=$(( ${#old} - ${#new} + 1 )) conv=notrunc 2>/dev/null || return 1
    [ "$(dsl_ko_vermagic "$ko")" = "$new" ]
}
