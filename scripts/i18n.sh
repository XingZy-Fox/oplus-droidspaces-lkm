#!/bin/sh
# i18n.sh - message catalogue of the build scripts
#
# Separate from module/i18n.sh: that one runs on the device and picks the language via getprop;
# this one runs on the build machine / CI container, has no getprop and can only look at LANG / LC_ALL.
#
# Order of precedence:
#     LKM4CTR_LANG (explicit, preferred) -> LC_ALL -> LANG -> English
#
# Same constraint as on the module side: **markers and data are not translated**.
#     [OK] [FAIL] [WARN] [SYM] [MISS]    markers
#     KMI labels, module names, symbol names, paths      data
# Only the human-readable description after the marker is translated.
#
# Note: the messages here are **printf format strings**, not finished sentences.
# Variables ($KMI, module and symbol names) are substituted at the call site: they do not exist
# yet when i18n.sh is sourced, so writing them into the strings would expand to nothing.
# How to call:
#   printf "$B_MISSING\n" "$KMI" "$missing"

if [ -z "${LKM4CTR_LANG:-}" ]; then
    _loc="${LC_ALL:-${LANG:-}}"
    case "$_loc" in
        zh*|*CN*|*Hans*) LKM4CTR_LANG=zh ;;
        *)               LKM4CTR_LANG=en ;;
    esac
fi
BUILD_LANG="$LKM4CTR_LANG"

# ---------------------------------------------------------------------------
# English defaults. Language branches only override the keys they translate.
# See the comment at the end of each line for the %s positions.
# ---------------------------------------------------------------------------
B_HAVE='present'
B_ABSENT='absent'
B_NONE='none'

# %s=GUARD_MODE  %s=GUARD_CFLAGS or none
B_STACK_PROBE='stack protector: tree=%s extra flags=[%s]'
# %s=KDIR
B_NO_CONFIG='cannot locate %s/.config; stack protector mode undetermined, symbol check runs after the build'
B_SRC_TREE='source tree'
B_NO_KSRC='kernel source tree not found, falling back to the in-repo copy'

# %s=module file name
B_RELOC_C='%s issues a CALL26 to a data symbol (declared with the wrong type):'

# %s=KMI
B_VKMS_DR_PATCH='vkms @ %s (DRIVER_RENDER patch failed)'
B_VKMS_NO_DR='vkms @ %s (driver_features has no DRIVER_RENDER, not shipping)'
B_VKMS_DEBUGFS='vkms @ %s (DEBUG_FS compat patch failed, not shipping)'
B_VKMS_PATCH_NOEFF='vkms @ %s (patch had no effect, not building)'
B_VKMS_NO_SRC='vkms @ %s (no source in kernel tree)'
B_MACVLAN_REWRITE='macvlan @ %s (source rewrite failed, symbol dependencies remain)'
B_MACVLAN_NO_SRC='macvlan @ %s (no source in kernel tree)'
# %s=module name  %s=KMI
B_DLM_AUDIT='%s @ %s failed symbol type check, artifact removed'
B_DLM_NOPROD='%s @ %s (no artifact)'
B_MALI_NOPROD='mali_nsfix @ %s (no artifact)'
B_MALI_FAIL='mali_nsfix @ %s (build failed, experimental module, not fatal)'
B_MALI_NOSRC='mali_nsfix @ %s (src/mali_nsfix missing)'
B_MIDAS_NOPROD='midas_nsfix @ %s (no artifact)'
B_MIDAS_FAIL='midas_nsfix @ %s (build failed, experimental module, not fatal)'
B_MIDAS_NOSRC='midas_nsfix @ %s (src/midas_nsfix missing)'

# %s=KMI
B_SYMCHECK_HEAD='=== %s symbol check ==='
# %s=module file name  %s=symbol name
B_SYM_BAD='%s imports %s -- not exported by some kernels'
B_SYM_OK='no known non-portable symbols'
# %s=count
B_SYM_WARN='%s found; confirm the target kernel export table before shipping'
# %s=KMI
B_PROD_HEAD='=== %s artifacts ==='
# %s=count
B_FAIL_HEAD='=== failures for this KMI (%s) ==='
# %s=KMI  %s=list of missing modules
B_MISSING='[FAIL] %s missing modules:%s'
B_INCOMPLETE='a partial package must not be published'
B_ALL_PRESENT='all required modules present'
B_NO_NM='no nm/llvm-nm found; the symbol manifest will be empty and devices cannot report which symbol is missing'
# %s=tool name
B_NM_TOOL='symbol extraction tool: %s'
# %s=file name  %s=number of entries
B_MANIFEST='symbol manifest: %s (%s entries)'

# ---------------------------------------------------------------------------
# language overrides
# ---------------------------------------------------------------------------
case "$BUILD_LANG" in
zh)
    B_HAVE='有'
    B_ABSENT='无'
    B_NONE='无'

    B_STACK_PROBE='栈保护: 树=%s 额外参数=[%s]'
    B_NO_CONFIG='找不到 %s/.config，栈保护模式无法判定；构建后再做符号校验'
    B_SRC_TREE='源码树'
    B_NO_KSRC='找不到内核源码树，退回仓库内副本'

    B_RELOC_C='%s 对数据符号发起了函数调用（声明类型写错）:'

    B_VKMS_DR_PATCH='vkms @ %s (DRIVER_RENDER 补丁失败)'
    B_VKMS_NO_DR='vkms @ %s (driver_features 里没有 DRIVER_RENDER，跳过出货)'
    B_VKMS_DEBUGFS='vkms @ %s (DEBUG_FS 兼容补丁失败，跳过出货)'
    B_VKMS_PATCH_NOEFF='vkms @ %s (补丁未生效，不编译)'
    B_VKMS_NO_SRC='vkms @ %s (内核树无源码)'
    B_MACVLAN_REWRITE='macvlan @ %s (源码改写失败，仍有符号依赖)'
    B_MACVLAN_NO_SRC='macvlan @ %s (内核树无源码)'
    B_DLM_AUDIT='%s @ %s 符号类型自检失败，已删除产物'
    B_DLM_NOPROD='%s @ %s (没有产物)'
    B_MALI_NOPROD='mali_nsfix @ %s (没有产物)'
    B_MALI_FAIL='mali_nsfix @ %s (编译失败，实验模块，不阻断)'
    B_MALI_NOSRC='mali_nsfix @ %s (缺少 src/mali_nsfix)'
    B_MIDAS_NOPROD='midas_nsfix @ %s (没有产物)'
    B_MIDAS_FAIL='midas_nsfix @ %s (编译失败，实验模块，不阻断)'
    B_MIDAS_NOSRC='midas_nsfix @ %s (缺少 src/midas_nsfix)'

    B_SYMCHECK_HEAD='=== %s 符号自检 ==='
    B_SYM_BAD='%s 依赖 %s —— 部分内核不导出'
    B_SYM_OK='无已知不可移植符号'
    B_SYM_WARN='共 %s 处，装机前请确认目标内核的导出表'
    B_PROD_HEAD='=== %s 产物 ==='
    B_FAIL_HEAD='=== 本 KMI 失败项 (%s) ==='
    B_MISSING='[FAIL] %s 缺少模块:%s'
    B_INCOMPLETE='残缺的模块包不能发布'
    B_ALL_PRESENT='必需模块齐全'
    B_NO_NM='找不到 nm/llvm-nm，符号依赖清单会是空的（装机时无法报出缺哪个符号）'
    B_NM_TOOL='符号提取工具: %s'
    B_MANIFEST='符号依赖清单: %s（%s 条）'
    ;;
esac
