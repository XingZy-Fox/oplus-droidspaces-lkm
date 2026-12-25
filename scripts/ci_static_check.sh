#!/bin/sh
# CI static checks: what can be verified without a device or kernel headers.
#
# Covers three kinds of change:
#     1) syntax of module/*.sh and scripts/*.sh (mksh/bash differences only show on real devices;
#           here at least POSIX sh parsing is guaranteed);
#     2) the mali_nsfix and midas_nsfix state parameters are documented in both the English and Chinese READMEs;
#     3) gen_validation.py produces valid JSON on an empty artifact set.
#
# Non-zero exit means failure, for direct use by GitHub Actions.

set -u
fail=0

die() {
    printf 'static-check FAIL: %s\n' "$*" >&2
    fail=1
}

# 1) shell syntax. Pick the interpreter by shebang: module/*.sh is /system/bin/sh
#     (POSIX) while scripts/build_modules.sh uses bash features; sh -n would false-positive.
for f in module/*.sh scripts/*.sh; do
    [ -f "$f" ] || continue
    shebang=$(head -n 1 "$f" 2>/dev/null)
    shell=sh
    case "$shebang" in
        *bash*) shell=bash ;;
    esac
    command -v "$shell" >/dev/null 2>&1 || shell=sh
    if ! "$shell" -n "$f"; then
        die "shell 语法错误 ($shell): $f"
    fi
done

# 2) mali_nsfix parameter docs are complete (including the dry-run parameters)
for p in activate active probe_ok layout_valid driver seen hits prefix resolve_left; do
    grep -q "nshf_$p" src/mali_nsfix/README.md          || die "README.md 未记录 nshf_$p"
    grep -q "nshf_$p" src/mali_nsfix/README.zh-CN.md    || die "README.zh-CN.md 未记录 nshf_$p"
done

# 2b) midas_nsfix parameter docs are complete too (same dry-run convention).
for p in activate active probe_ok layout_valid driver hits resolve_left; do
    grep -q "mnsf_$p" src/midas_nsfix/README.md          || die "midas README.md 未记录 mnsf_$p"
    grep -q "mnsf_$p" src/midas_nsfix/README.zh-CN.md    || die "midas README.zh-CN.md 未记录 mnsf_$p"
done
grep -q "midas_prefix" src/midas_nsfix/README.md          || die "midas README.md 未记录 midas_prefix"
grep -q "midas_prefix" src/midas_nsfix/README.zh-CN.md    || die "midas README.zh-CN.md 未记录 midas_prefix"

# 3) provenance and prior-art files
[ -f src/mali_nsfix/ORIGIN ] || die "缺少 src/mali_nsfix/ORIGIN"
[ -f src/midas_nsfix/ORIGIN ] || die "缺少 src/midas_nsfix/ORIGIN"

# 4) the verification evidence generator runs and outputs valid JSON (also for an empty artifact set)
tmp=$(mktemp -d 2>/dev/null) || die "mktemp 不可用"
if command -v python3 >/dev/null 2>&1; then
    PY=python3
else
    PY=python
fi
"$PY" scripts/gen_validation.py --ko-dir "$tmp" --out "$tmp/v.json" >/dev/null \
    || die "gen_validation.py 运行失败"
"$PY" -c 'import json,sys; json.load(open(sys.argv[1]))' "$tmp/v.json" \
    || die "validation.json 不是合法 JSON"
rm -rf "$tmp"

# 5) presence of doctor and the machine-readable status line
grep -q 'nshf_status' module/action.sh || die "action.sh 缺少 nshf_status 输出"
grep -q 'mali_nsfix_dryrun' module/service.sh || die "service.sh 缺少干跑开关接线"
grep -q 'mnsf_status' module/action.sh || die "action.sh 缺少 mnsf_status 输出"
grep -q 'midas_nsfix_dryrun' module/service.sh || die "service.sh 缺少 midas_nsfix 干跑开关接线"
grep -q 'load_mod_retry' module/service.sh || die "service.sh 缺少有界重试 helper"

# 6) pids component of droidspaces_core: no sleeping kernfs lookup in the kprobe pre-handler.
#       The 2026-11-18 panic (BUG: scheduling while atomic) was kernfs_find_and_get
#       doing down_read in atomic context; this static check prevents regression.
#       Only code lines are matched: comments may mention the name (to explain why it cannot be used).
_bad_kernfs=$(grep -n 'kernfs_find_and_get' src/cgroup_limits/pids_mod.c 2>/dev/null |
              grep -vE '^[0-9]+:[[:space:]]*(\*|/\*|//)')
[ -z "$_bad_kernfs" ] || die "pids_mod.c 又出现了 kernfs_find_and_get() 调用（kprobe 原子上下文禁止睡眠）"
grep -q 'ctl_memory_seen' src/cgroup_limits/pids_mod.c \
    || die "pids_mod.c 缺少观测表判定 ctl_memory_seen"
grep -q 'ctl_obs_lock' src/cgroup_limits/pids_mod.c \
    || die "pids_mod.c 缺少观测表锁 ctl_obs_lock"

# 7) the display route chain is complete: installer, loader, action page, README
[ -f module/route ] || die "缺少 module/route"
grep -q 'auto' module/route || die "module/route 默认值应为 auto"
grep -q 'route_keytest' module/customize.sh \
    || die "customize.sh 缺少安装期音量键选择 route_keytest"
grep -q 'ROUTE=$(cat' module/service.sh \
    || die "service.sh 缺少 route 解析"
# The former route literals moved into i18n keys (dlog "$M_VKMS_ANLAND6" in service.sh),
# so verify that service.sh really references the two keys instead of grepping literals that are gone.
grep -q 'M_VKMS_ANLAND6' module/service.sh \
    || die "service.sh 缺少 anland6 路线分支"
grep -q 'M_VKMS_FORCE\|M_VKMS_ADRENO' module/service.sh \
    || die "service.sh 缺少 desktop5 路线分支"
grep -q 'route)' module/action.sh || die "action.sh 缺少 route 子命令"
grep -q 'Droidspaces-rootfs-Desktop-builder' README.md \
    || die "README.md 缺少 5.x 懒人包链接"
grep -q 'droidspaces-anland6-rootfs' README.md \
    || die "README.md 缺少 6.x 懒人包链接"

# 8) Docker / iptables diagnostics (issue #5) and tmpfs ACL/xattr diagnostics (issue #6)
#
# Both are **compile-time kernel config** that no module can supply; the module can only report them.
# Verify here: (a) the decision code and message keys exist; (b) the logic gives the right answer
# for both fixtures: grepping code shape would not catch =y judged as =n.
for k in M_CAP_NF_NFT M_CAP_NF_NFT_MOD M_CAP_NF_NFT_NO M_CAP_NF_LEGACY \
         M_CAP_NF_LEGACY_NO M_CAP_NF_BRIDGE M_CAP_NF_BRIDGE_NO M_CAP_NF_NA; do
    grep -q "\b$k=" module/i18n.sh || die "i18n.sh 缺少 $k"
    grep -q "$k" module/action.sh    || die "action.sh 未引用 $k"
done
for c in CONFIG_NF_TABLES CONFIG_BRIDGE_NETFILTER CONFIG_IP_NF_IPTABLES \
         CONFIG_NETFILTER_XTABLES_COMPAT CONFIG_IP_NF_NAT; do
    grep -q "$c" module/action.sh || die "action.sh 未检查 $c"
done
grep -q 'nft_status' module/action.sh || die "action.sh 缺少机器可读的 nft_status 行"
grep -q 'CONFIG_TMPFS_XATTR' module/action.sh || die "action.sh 未检查 CONFIG_TMPFS_XATTR"
grep -q 'M_CAP_TMPFS' module/action.sh || die "action.sh 缺少 tmpfs ACL/xattr 诊断"

# Truth test of the decision logic: fixtures cover the kernel config path.
# DSL_KERNEL_CONFIG is the override in action.sh, used by CI to feed a fake config.
_fx=$(mktemp -d 2>/dev/null) || die "mktemp 不可用"
cat > "$_fx/gki.config" <<'EOF'
CONFIG_NETFILTER_XTABLES_COMPAT=y
CONFIG_IP_NF_IPTABLES=y
CONFIG_IP_NF_NAT=y
CONFIG_BRIDGE=y
CONFIG_TMPFS=y
EOF
cat > "$_fx/nft.config" <<'EOF'
CONFIG_NF_TABLES=y
CONFIG_BRIDGE_NETFILTER=y
CONFIG_IP_NF_IPTABLES=y
CONFIG_NETFILTER_XTABLES_COMPAT=y
CONFIG_IP_NF_NAT=y
CONFIG_TMPFS_XATTR=y
CONFIG_TMPFS_POSIX_ACL=y
EOF

_out=$(DSL_KERNEL_CONFIG="$_fx/gki.config" sh module/action.sh 2>/dev/null)
printf '%s\n' "$_out" | grep -q 'nft_status nf_tables=no legacy=yes .*bridge_netfilter=no' \
    || die "GKI 形状的 config 判定不对（应为 nf_tables=no legacy=yes bridge_netfilter=no）"
printf '%s\n' "$_out" | grep -q 'CONFIG_TMPFS_XATTR' \
    && die "action.sh 把配置行原样打印出来了"

_out=$(DSL_KERNEL_CONFIG="$_fx/nft.config" sh module/action.sh 2>/dev/null)
printf '%s\n' "$_out" | grep -q 'nft_status nf_tables=yes legacy=yes .*bridge_netfilter=yes' \
    || die "有 nf_tables 的 config 判定不对（应为 nf_tables=yes bridge_netfilter=yes）"

# Without a config it must report NA, never guess
_out=$(DSL_KERNEL_CONFIG="$_fx/does-not-exist" sh module/action.sh 2>/dev/null)
printf '%s\n' "$_out" | grep -q 'nft_status nf_tables=unknown' \
    || die "读不到内核 config 时应报 nft_status nf_tables=unknown"
rm -rf "$_fx"

# 9) per-module load switches (hand-written config file + service.sh ko_switch)
#
# Grepping code shape would not catch "1 judged as 0" or "a malformed line breaks everything after it".
# So (a) statically confirm the wiring; (b) extract the helper section of service.sh, source it alone
# and run truth tests with fixtures: missing file / explicit 0|1 / malformed lines / old switch compatibility.
for s in ko_switch DSL_KO_SWITCH ko_switch_val ko_known ko_gate; do
    grep -q "$s" module/service.sh || die "service.sh 缺少 $s"
done
for k in M_KO_OFF_SWITCH M_KO_ON_SWITCH M_KO_OFF_LEGACY M_KO_LKM4CTR_WARN \
         M_KO_OV_ROUTE M_KO_UNKNOWN M_KO_BADVAL M_KO_NOEQ; do
    grep -q "\b$k=" module/i18n.sh || die "i18n.sh 缺少 $k"
    grep -q "$k"    module/service.sh || die "service.sh 未引用 $k"
done
# action.sh also flattens the switch state into one machine-readable line
grep -q 'ko_mod' module/action.sh || die "action.sh 缺少 ko_mod 机器可读输出"

# Helper truth test: extract the BEGIN/END_KO_SWITCH_HELPERS section of service.sh,
# source it in an isolated sh, inject a stub dlog and verify decisions with fixtures.
_koh=$(mktemp 2>/dev/null) || die "mktemp 不可用"
awk '/^# BEGIN_KO_SWITCH_HELPERS/{f=1;next} /^# END_KO_SWITCH_HELPERS/{f=0} f' \
    module/service.sh > "$_koh"
[ -s "$_koh" ] || die "抽不出 ko_switch helper（BEGIN/END 标记丢失？）"

_kot=$(mktemp -d 2>/dev/null) || die "mktemp -d 不可用"
# Stubs: dlog swallows, M_KO_* are placeholders, basename from coreutils
_dlog_stub='dlog(){ :; }; M_KO_OFF_SWITCH=x; M_KO_ON_SWITCH=x; M_KO_OFF_LEGACY=x; M_KO_OV_ROUTE=x; M_KO_UNKNOWN=x; M_KO_BADVAL=x; M_KO_NOEQ=x'

# 9a) file missing -> all modules take defaults (ko_switch_val empty, ko_gate returns 0 = load)
_r=$(DSL_KO_SWITCH="$_kot/absent" sh -c "$_dlog_stub; . '$_koh'; printf '[%s]' \"\$(ko_switch_val vkms)\"; ko_gate vkms '' >/dev/null && echo GATE=load || echo GATE=skip" 2>&1)
printf '%s\n' "$_r" | grep -q '\[\]GATE=load' \
    || die "ko_switch 文件缺失时应走默认加载（期望 []GATE=load，得到: $_r）"

# 9b) explicit 0 -> ko_gate skips; explicit 1 -> load
printf '%s\n' 'vkms=0' 'mali_nsfix=1' > "$_kot/switch"
_r=$(DSL_KO_SWITCH="$_kot/switch" sh -c "$_dlog_stub; . '$_koh'; printf 'vk=%s ' \"\$(ko_switch_val vkms)\"; printf 'mn=%s ' \"\$(ko_switch_val mali_nsfix)\"; ko_gate vkms '' >/dev/null && printf 'A=load ' || printf 'A=skip '; ko_gate mali_nsfix '' >/dev/null && printf 'B=load' || printf 'B=skip'" 2>&1)
printf '%s\n' "$_r" | grep -q 'vk=0 mn=1 A=skip B=load' \
    || die "显式 0/1 判定不对（期望 vk=0 mn=1 A=skip B=load，得到: $_r）"

# 9c) malformed lines: no =, bad value, unknown module name -> ignored, valid keys still correct
printf '%s\n' 'oops-no-equals' 'vkms=maybe' 'frobnicate=1' 'mali_nsfix=1' > "$_kot/switch"
_r=$(DSL_KO_SWITCH="$_kot/switch" sh -c "$_dlog_stub; . '$_koh'; printf 'vk=%s mn=%s' \"\$(ko_switch_val vkms)\" \"\$(ko_switch_val mali_nsfix)\"" 2>&1)
printf '%s\n' "$_r" | grep -q 'vk= mn=1' \
    || die "畸形行处理不对：非法 vkms 值应忽略(空)、合法 mali_nsfix=1 应生效（期望 vk= mn=1，得到: $_r）"

# 9c2) macvlan is now a component of droidspaces_core: the old key macvlan=0 is still read,
#           folded into component_blacklist by service.sh; no longer a separate module and not reported as unknown.
printf '%s\n' 'macvlan=0' > "$_kot/legacy-mv"
_r=$(DSL_KO_SWITCH="$_kot/legacy-mv" sh -c "$_dlog_stub; . '$_koh'; printf 'mv=%s' \"\$(ko_switch_val macvlan)\"" 2>&1)
printf '%s\n' "$_r" | grep -q 'mv=0' \
    || die "旧键 macvlan=0 应仍可读（期望 mv=0，得到: $_r）"

# 9d) old disable_* file compatibility: key absent in ko_switch and old file exists -> skip;
#         explicit 1 in ko_switch with old file present -> still load (ko_switch wins)
: > "$_kot/legacy_off"
: > "$_kot/switch"
_r=$(DSL_KO_SWITCH="$_kot/switch" sh -c "$_dlog_stub; . '$_koh'; ko_gate droidspaces_core '$_kot/legacy_off' >/dev/null && printf 'A=load' || printf 'A=skip'" 2>&1)
printf '%s\n' 'droidspaces_core=1' > "$_kot/switch"
_r2=$(DSL_KO_SWITCH="$_kot/switch" sh -c "$_dlog_stub; . '$_koh'; ko_gate droidspaces_core '$_kot/legacy_off' >/dev/null && printf 'B=load' || printf 'B=skip'" 2>&1)
[ "$_r" = A=skip ] && [ "$_r2" = B=load ] \
    || die "旧开关兼容不对：缺键+旧文件应跳过(A=skip)，显式=1应覆盖旧文件(B=load)（得到: $_r $_r2）"

# 9e) comments and blank lines are ignored and do not affect valid keys
printf '%s\n' '# a comment' '' 'mali_nsfix=0' > "$_kot/switch"
_r=$(DSL_KO_SWITCH="$_kot/switch" sh -c "$_dlog_stub; . '$_koh'; printf '[%s]' \"\$(ko_switch_val mali_nsfix)\"" 2>&1)
printf '%s\n' "$_r" | grep -q '\[0\]' \
    || die "注释/空行应被忽略且不影响合法键（期望 [0]，得到: $_r）"

rm -f "$_koh"
rm -rf "$_kot"

# 10) heading levels of EN/ZH doc pairs must match (a # inside a code block is not a heading).
#         CHANGELOG is exempt: the Chinese one also carries version numbering notes and pre-0.1 history.
#
# The EN/ZH doc pairs must have the same heading levels (a # inside a code
# fence does not count). CHANGELOG is exempt: the Chinese file also carries
# the version-numbering rationale and the pre-0.1 history.
_hl() {
    awk '/^```/{f=!f; next} !f && /^#+ /{print length($1)}' "$1" | tr '
' ' '
}
for _pair in "README.md README.zh-CN.md"              "docs/ANLAND-DEPLOY.md docs/ANLAND-DEPLOY.zh-CN.md"              "docs/KMI-COVERAGE.md docs/KMI-COVERAGE.zh-CN.md"              "docs/USAGE.md docs/USAGE.zh-CN.md" "docs/TROUBLESHOOTING.md docs/TROUBLESHOOTING.zh-CN.md"              "docs/TECHNICAL-NOTES.md docs/TECHNICAL-NOTES.zh-CN.md"              "docs/DEVELOPMENT.md docs/DEVELOPMENT.zh-CN.md"; do
    set -- $_pair
    [ -f "$1" ] && [ -f "$2" ] || continue
    [ "$(_hl "$1")" = "$(_hl "$2")" ]         || die "标题结构不一致 / heading structure differs: $1 vs $2"
done

# 11) ABI tools: scripts must parse, and host tests must pass where cc exists.
#     ABI tools: scripts must parse, host tests must pass where cc exists.
for _s in scripts/abi/*.py; do
    python3 -c 'import ast, sys; ast.parse(open(sys.argv[1], encoding="utf-8").read(), sys.argv[1])' "$_s" \
        || die "ABI 脚本语法错误 / ABI script does not parse: $_s"
done
if command -v cc >/dev/null 2>&1; then
    python3 tests/abi/test_check.py >/dev/null \
        || die "ABI host 测试失败 / ABI host tests failed"
fi

# 12) the README module table must list every product module under src/ (probes excluded).
#     The README module table must list every product module under src/
#     (the coverage probes are not products).
_mods=$(grep -hoE 'obj-m :?= .*' src/*/Makefile | sed -E 's/obj-m :?= //' \
    | tr ' ' '\n' | sed -E 's/\.o$/.ko/' | grep -v '_probe\.ko$' | sort -u)
for _doc in README.md README.zh-CN.md; do
    [ -f "$_doc" ] || continue
    for _m in $_mods; do
        grep -qF "\`$_m\`" "$_doc" \
            || die "README 缺少模块 / README misses module: $_m ($_doc)"
    done
done

[ "$fail" -eq 0 ] && echo "static-check: all checks passed"
exit "$fail"
