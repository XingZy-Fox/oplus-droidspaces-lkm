#!/system/bin/sh
# kmi.sh - KMI label detection (shared by service.sh and customize.sh)
#
# One kernel must map to one label: the installer uses it to pick lkm/
# candidates and the boot service uses the same logic on ko/. Diverging copies
# produced silent mismatches ("installed as android14-6.1 but booted as
# android13-5.10"), so the logic lives here once.
#
# dsl_detect_kmi: prints one KMI label (e.g. android14-6.1) to stdout, or an
# empty line when detection fails. The KREL environment variable overrides
# uname -r (service.sh already has it).

dsl_detect_kmi() {
    _dsl_krel="${KREL:-$(uname -r)}"
    _dsl_kmi=""

    for _dsl_tag in android12-5.10 android13-5.10 android13-5.15 android14-5.15 \
                    android14-6.1 android15-6.6 android16-6.12 android17-6.18; do
        case "$_dsl_krel" in
            *"${_dsl_tag%-*}"*"-${_dsl_tag#*-}"*|*"-$_dsl_tag"*) _dsl_kmi="$_dsl_tag"; break ;;
        esac
    done

    # If detection fails, do not give up and do not trust properties first.
    #
    # The kernel major version is the hard constraint: 6.1 can only be
    # android14, 6.6 only android15. Some ROMs fake ro.build.version.release
    # (reporting 17 while the kernel is 6.1), which would derive a nonexistent
    # android17-6.1.
    #
    # So narrow by kernel version first, and use properties only for the
    # generations that genuinely share one (5.10: 12 or 13, 5.15: 13 or 14).
    if [ -z "$_dsl_kmi" ]; then
        _dsl_major=$(echo "$_dsl_krel" | grep -oE '^[0-9]+[.][0-9]+' | head -1)
        _dsl_android=$(echo "$_dsl_krel" | grep -oE 'android[0-9]+' | head -1)

        if [ -z "$_dsl_android" ]; then
            case "$_dsl_major" in
                5.10) _dsl_android="android12 android13" ;;
                5.15) _dsl_android="android13 android14" ;;
                6.1)  _dsl_android="android14" ;;
                6.6)  _dsl_android="android15" ;;
                6.12) _dsl_android="android16" ;;
                6.18) _dsl_android="android17" ;;
                *)    _dsl_android="" ;;
            esac

            # Only with several candidates look at properties; otherwise keep
            # the first (older) generation
            if [ "$(echo $_dsl_android | wc -w)" -gt 1 ]; then
                # Use the FACTORY API level, not ro.build.version.release.
                #
                # release follows OTA upgrades while the KMI is fixed at the
                # factory generation. Typical failure: an android13-5.15 device
                # upgraded to Android 16 reports release=16, whose android16 is
                # not in the candidate set {android13, android14}.
                #
                # ro.board.first_api_level is the factory level and OTA leaves
                # it alone.
                _dsl_api=$(getprop ro.board.first_api_level 2>/dev/null | grep -oE "^[0-9]+")
                [ -z "$_dsl_api" ] && _dsl_api=$(getprop ro.product.first_api_level 2>/dev/null | grep -oE "^[0-9]+")
                case "$_dsl_api" in
                    31|32) _dsl_pick=android12 ;;
                    33)    _dsl_pick=android13 ;;
                    34)    _dsl_pick=android14 ;;
                    35)    _dsl_pick=android15 ;;
                    36)    _dsl_pick=android16 ;;
                    37)    _dsl_pick=android17 ;;
                    # Some vendors write first_api_level as YYYYMM; convert with a 2009 offset
                    [0-9][0-9][0-9][0-9][0-9][0-9])
                        _dsl_pick="android$(( ${_dsl_api:0:4} - 2009 ))" ;;
                    *)     _dsl_pick="" ;;
                esac
                # Fall back to release/sdk only without a factory level
                if [ -z "$_dsl_pick" ]; then
                    _dsl_rel=$(getprop ro.build.version.release 2>/dev/null | grep -oE "^[0-9]+")
                    [ -z "$_dsl_rel" ] && _dsl_rel=$(getprop ro.build.version.sdk 2>/dev/null)
                    case "$_dsl_rel" in
                        31|32|12) _dsl_pick=android12 ;;
                        33|13)    _dsl_pick=android13 ;;
                        34|14)    _dsl_pick=android14 ;;
                        35|15)    _dsl_pick=android15 ;;
                        36|16)    _dsl_pick=android16 ;;
                        37|17)    _dsl_pick=android17 ;;
                        *)        _dsl_pick="" ;;
                    esac
                fi
                # Accept only a generation that is in the candidate set
                for _dsl_c in $_dsl_android; do
                    [ "$_dsl_c" = "$_dsl_pick" ] && { _dsl_android="$_dsl_pick"; break; }
                done
            fi
            _dsl_android=$(echo "$_dsl_android" | cut -d" " -f1)
        fi
        [ -n "$_dsl_android" ] && [ -n "$_dsl_major" ] && _dsl_kmi="$_dsl_android-$_dsl_major"
    fi

    echo "$_dsl_kmi"
}
