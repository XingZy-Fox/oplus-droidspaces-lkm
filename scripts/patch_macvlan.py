#!/usr/bin/env python3
"""
Add a source rewrite of macvlan.c in build_modules.sh that removes dependencies on three symbols
not exported by some vendor kernels.

Basis (linux v6.1 drivers/net/macvlan.c):

  L1173  .ndo_fdb_dump = ndo_dflt_fdb_dump,
         -> delete the line. rtnl_fdb_dump() already falls back to ndo_dflt_fdb_dump when
           ops->ndo_fdb_dump is NULL: identical behaviour with no static import.

  L413   ret = __netif_rx(nskb);
  L473   __netif_rx(skb);
         -> use netif_rx(). Same signature (struct sk_buff * -> int), semantically another entry to the same
           receive path; netif_rx is the name every kernel exports.

  L458   skb = ip_check_defrag(dev_net(skb->dev), skb, IP_DEFRAG_MACVLAN);
         -> use an identity inline and skip fragment reassembly. The only replacement with a semantic loss: macvlan
           source mode no longer reassembles IP fragments. Fragmented traffic is rare in containers, while the price
           would be the whole module failing to load on some vendor kernels: keep the module usable.

  Second group (for vendor kernels exporting only some net symbols, e.g. Qualcomm SM7675 6.1.138):

    L234   return __dev_forward_skb(dev, skb);
           -> dev_forward_skb(dev, skb). The exported one is __dev_forward_skb plus
             an rx accounting wrapper, same arguments and return value, no semantic difference.

    L1014  err = dev_uc_add_excl(dev, addr);
    L1016  err = dev_mc_add_excl(dev, addr);
           -> dev_uc_add() / dev_mc_add(). The only difference: _excl returns -EEXIST
             for an existing address, the other returns 0. The path is rtnl_fdb_add(), i.e.
             "ip link set ... fdb ..."; adding the same FDB entry twice does no harm,
             and idempotence is more lenient. Observable difference on a device: a duplicate fdb add no longer
             "File exists"。

All replacements use string matching, not line numbers, because the 7 KMI kernel trees differ.
"""
import sys
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
from i18n import t  # noqa: E402

p = Path(sys.argv[1])
s = p.read_text(encoding="utf-8", errors="surrogateescape")
orig = s
done = []

# ---- 1. remove the ndo_fdb_dump assignment ----
lines = s.split("\n")
out = []
removed = 0
for ln in lines:
    if "ndo_fdb_dump" in ln and "ndo_dflt_fdb_dump" in ln and "=" in ln:
        removed += 1
        continue
    out.append(ln)
if removed:
    s = "\n".join(out)
    done.append(f"删除 .ndo_fdb_dump 赋值 {removed} 处")

# ---- 2. __netif_rx → netif_rx ----
if "__netif_rx(" in s:
    n = s.count("__netif_rx(")
    s = s.replace("__netif_rx(", "netif_rx(")
    done.append(f"__netif_rx → netif_rx {n} 处")

# ---- 3. ip_check_defrag -> identity inline ----
if "ip_check_defrag(" in s and "macvlan_skip_defrag" not in s:
    n = s.count("ip_check_defrag(")
    s = s.replace("ip_check_defrag(", "macvlan_skip_defrag(")
    # insert the identity inline after the first #include
    marker = s.find("\n", s.find("#include"))
    helper = """
/*
 * [TRIM] ip_check_defrag has no EXPORT_SYMBOL on some vendor kernels; static linking would stop
 * all of macvlan from loading. Degrade to no fragment reassembly: return the skb as is.
 */
static inline struct sk_buff *macvlan_skip_defrag(struct net *net,
						  struct sk_buff *skb,
						  unsigned int user)
{
	return skb;
}
"""
    # find the last #include and insert after it
    last = 0
    pos = 0
    while True:
        pos = s.find("#include", pos)
        if pos < 0:
            break
        last = pos
        pos += 1
    eol = s.find("\n", last)
    s = s[:eol + 1] + helper + s[eol + 1:]
    done.append(f"ip_check_defrag → 恒等内联 {n} 处")

# ---- 4. __dev_forward_skb -> dev_forward_skb (exported wrapper, same semantics) ----
if "__dev_forward_skb(" in s:
    n = s.count("__dev_forward_skb(")
    s = s.replace("__dev_forward_skb(", "dev_forward_skb(")
    done.append(f"__dev_forward_skb -> dev_forward_skb {n} 处")

# ---- 5. dev_uc_add_excl / dev_mc_add_excl -> dev_uc_add / dev_mc_add ----
# Only affects rtnl_fdb_add(): adding the same FDB twice turns from -EEXIST into idempotent success
for old_name, new_name in (("dev_uc_add_excl(", "dev_uc_add("),
                           ("dev_mc_add_excl(", "dev_mc_add(")):
    if old_name in s:
        n = s.count(old_name)
        s = s.replace(old_name, new_name)
        done.append(f"{old_name[:-1]} -> {new_name[:-1]} {n} 处")

# ---------------------------------------------------------------------------
# 6. inject same-name forwarding functions (only the three where "swap A for B" is not reliable either)
#
# issue #3 (K90PM) / #4 (OnePlus 15) are 6.12.23-android16-5; these three kernels trim
# **both** __dev_forward_skb and dev_forward_skb, so step 4's
# "__dev_forward_skb -> dev_forward_skb" fixes nothing on them.
#
# eth_header_cache / eth_header_cache_update are also used by **address**
# (.cache = eth_header_cache), and #define to (*ptr) is not a compile-time constant.
#
# Turn them all into same-name forwarding functions:
#     * every in-module reference (call / address-of) links here, creating no static import
#     * the body does a second fallback on the runtime-resolved pointer
#     * if unresolved: int returns -EINVAL, void just returns, call sites degrade safely
# ---------------------------------------------------------------------------
if "MACVLAN_SYMRES" not in s:
    shim = r"""
/* ---- MACVLAN_SYMRES begin ---------------------------------------------
 *
 * Some vendor kernels trimmed EXPORT_SYMBOL from the net helpers below (the functions are still
 * in kallsyms). Static linking would stop all of macvlan from loading:
 *
 *   Qualcomm SM7675 / 6.1.138   __dev_forward_skb dev_mc_add_excl dev_uc_add_excl
 *     Meizu 6.1.25                the above + some others besides eth_header_cache*
 *     6.12.23-android16-5         the previous set + dev_forward_skb eth_header_cache
 *                               eth_header_cache_update（issue #3 / #4）
 *
 * These three use **same-name forwarding functions** instead of #define:
 *     - eth_header_cache / eth_header_cache_update have their address taken in the struct header_ops
 *         initialiser, and (*ptr) is not a compile-time constant;
 *     - dev_forward_skb is a normal call in macvlan_broadcast(), but the step 4 replacement
 *         also moves macvlan_forward_source_one() onto it, so both uses must work.
 *
 * Every in-module reference links here with no static import; the bodies forward to runtime-resolved addresses.
 * Resolution works like extra/compat/zram_symres.h of zram-lkm: get
 * kallsyms_lookup_name with a kprobe, then look up each symbol.
 */
#include <linux/kprobes.h>
#include <linux/etherdevice.h>
#include <linux/netdevice.h>

#ifndef __nocfi
#define __nocfi
#endif

static int  (*mv_p_dev_forward_skb)(struct net_device *, struct sk_buff *);
static int  (*mv_p___dev_forward_skb)(struct net_device *, struct sk_buff *);
static int  (*mv_p_eth_header_cache)(const struct neighbour *, struct hh_cache *,
				     __be16);
static void (*mv_p_eth_header_cache_update)(struct hh_cache *,
					    const struct net_device *,
					    const unsigned char *);
static int  (*mv_p_dev_mc_add)(struct net_device *, const unsigned char *);
static int  (*mv_p_dev_mc_del)(struct net_device *, const unsigned char *);
static bool (*mv_p_netdev_is_rx_handler_busy)(struct net_device *);

/* __nocfi: kln() is a runtime-resolved pointer, KCFI would reject the call */
static __nocfi unsigned long mv_lookup(const char *name)
{
	static unsigned long (*kln)(const char *);
	struct kprobe kp;
	unsigned long addr;

	if (!kln) {
		memset(&kp, 0, sizeof(kp));
		kp.symbol_name = "kallsyms_lookup_name";
		if (!register_kprobe(&kp)) {
			kln = (void *)kp.addr;
			unregister_kprobe(&kp);
		}
	}
	if (kln)
		return kln(name);

	memset(&kp, 0, sizeof(kp));
	kp.symbol_name = name;
	if (register_kprobe(&kp))
		return 0;
	addr = (unsigned long)kp.addr;
	unregister_kprobe(&kp);
	return addr;
}

static void mv_resolve_syms(void)
{
	mv_p_dev_forward_skb     = (void *)mv_lookup("dev_forward_skb");
	mv_p___dev_forward_skb   = (void *)mv_lookup("__dev_forward_skb");
	mv_p_eth_header_cache    = (void *)mv_lookup("eth_header_cache");
	mv_p_eth_header_cache_update =
		(void *)mv_lookup("eth_header_cache_update");
	mv_p_dev_mc_add           = (void *)mv_lookup("dev_mc_add");
	mv_p_dev_mc_del           = (void *)mv_lookup("dev_mc_del");
	mv_p_netdev_is_rx_handler_busy =
		(void *)mv_lookup("netdev_is_rx_handler_busy");
}

/*
 * dev_forward_skb - same-name forwarder.
 * Prefer dev_forward_skb (the exported one, with rx accounting); otherwise fall back to
 * __dev_forward_skb (equivalent, without that accounting).
 */
int __nocfi dev_forward_skb(struct net_device *dev, struct sk_buff *skb)
{
	if (mv_p_dev_forward_skb)
		return mv_p_dev_forward_skb(dev, skb);
	if (mv_p___dev_forward_skb)
		return mv_p___dev_forward_skb(dev, skb);
	kfree_skb(skb);
	return -EINVAL;
}

/* eth_header_cache - same-name forwarder (address taken by .cache = eth_header_cache). */
int __nocfi eth_header_cache(const struct neighbour *neigh, struct hh_cache *hh,
			     __be16 type)
{
	if (!mv_p_eth_header_cache)
		return -EINVAL;
	return mv_p_eth_header_cache(neigh, hh, type);
}

/* eth_header_cache_update - same-name forwarder (likewise, address taken by .cache_update). */
void __nocfi eth_header_cache_update(struct hh_cache *hh,
				     const struct net_device *dev,
				     const unsigned char *haddr)
{
	if (mv_p_eth_header_cache_update)
		mv_p_eth_header_cache_update(hh, dev, haddr);
}

/*
 * dev_mc_add / dev_mc_del: the 6.1.25 Meizu kernel does not even export these two
 * (measured against the boot.img export table of issue #2), so step 5's
 * "dev_mc_add_excl -> dev_mc_add" replacement fixes nothing there.
 * Add same-name forwarders so the replaced call sites reach runtime resolution.
 */
int __nocfi dev_mc_add(struct net_device *dev, const unsigned char *addr)
{
	if (!mv_p_dev_mc_add)
		return -EINVAL;
	return mv_p_dev_mc_add(dev, addr);
}

int __nocfi dev_mc_del(struct net_device *dev, const unsigned char *addr)
{
	if (!mv_p_dev_mc_del)
		return -EINVAL;
	return mv_p_dev_mc_del(dev, addr);
}

/*
 * netdev_is_rx_handler_busy: the check macvlan makes before registering rx_handler.
 * Not exported, resolved at runtime too. If not found return false (treated as not busy)
 * and let registration go on; at worst register_netdevice itself refuses.
 */
bool __nocfi netdev_is_rx_handler_busy(struct net_device *dev)
{
	if (!mv_p_netdev_is_rx_handler_busy)
		return false;
	return mv_p_netdev_is_rx_handler_busy(dev);
}

/* ---- MACVLAN_SYMRES end ----------------------------------------------- */
"""
    # Insert after the last #include (no clash with the helper of step 2, which is inline)
    last = 0
    pos = 0
    while True:
        pos = s.find("#include", pos)
        if pos < 0:
            break
        last = pos
        pos += 1
    eol = s.find("\n", last)
    if eol < 0:
        eol = len(s)
    s = s[:eol + 1] + shim + s[eol + 1:]
    done.append("注入 MACVLAN_SYMRES 同名转发 shim（6 个符号）")

    # call the resolver from module_init
    import re as _re
    m = _re.search(r"static int __init macvlan_init_module\(void\)\s*\{", s)
    if m and "mv_resolve_syms();" not in s:
        # Insert before the first statement of the function body, but skip the variable declarations.
        #
        # Inserting right after { triggers -Wdeclaration-after-statement,
        # a hard error on 5.10 / 5.15 (CI #78 failed this way):
        #   error: mixing declarations and code is a C99 extension
        #   [-Werror,-Wdeclaration-after-statement]
        brace = s.find("{", m.start())
        j = brace + 1
        while True:
            eol = s.find("\n", j)
            if eol < 0:
                break
            st = s[j:eol].strip()
            if not st:
                j = eol + 1
                continue
            _DECL = ("int ", "unsigned ", "struct ", "long ", "void *",
                     "u8 ", "u16 ", "u32 ", "u64 ", "bool ", "char *",
                     "const ")
            if st.endswith(";") and "(" not in st and st.startswith(_DECL):
                j = eol + 1
                continue
            break
        s = s[:j] + "\tmv_resolve_syms();\n" + s[j:]
        done.append("module_init 里调用 mv_resolve_syms()（跳过变量声明）")
    elif not m:
        done.append("⚠ 找不到 macvlan_init_module")

# ---------------------------------------------------------------------------
# 7. droidspaces_core component build support
#
# In the merged module macvlan.c is one object of droidspaces_core.ko:
#   - drop __init/__exit so the component table can call the init/exit pair
#     from .text (modpost rejects .text -> .init.text references);
#   - hide module_init/module_exit behind the standalone branch and expose
#     droid_macvlan_component_init/exit instead;
#   - core_main.c owns MODULE_LICENSE/DESCRIPTION/AUTHOR.
# The real names are macvlan_init_module / macvlan_cleanup_module; match them
# exactly rather than assuming an _exit suffix.
# ---------------------------------------------------------------------------
if "DROID_COMPONENT_BUILD" not in s:
    import re as _re
    _changed = 0
    for _old, _mid in (
        ("static int __init macvlan_init_module(void)",
         "int macvlan_init_module(void)"),
        ("static void __exit macvlan_cleanup_module(void)",
         "void macvlan_cleanup_module(void)"),
    ):
        if _old in s:
            s = s.replace(
                _old,
                "#ifdef DROID_COMPONENT_BUILD\n" + _mid +
                "\n#else\n" + _old + "\n#endif", 1)
            _changed += 1

    _outl = []
    _wrapped = 0
    for _ln in s.split("\n"):
        if (_re.match(r"^module_init\(macvlan_init_module\);", _ln) or
                _re.match(r"^module_exit\(macvlan_cleanup_module\);", _ln)):
            _outl.append("#ifndef DROID_COMPONENT_BUILD")
            _outl.append(_ln)
            _outl.append("#endif")
            _wrapped += 1
            if _ln.startswith("module_exit"):
                _outl += [
                    "",
                    "#ifdef DROID_COMPONENT_BUILD",
                    "int droid_macvlan_component_init(void)",
                    "{",
                    "\treturn macvlan_init_module();",
                    "}",
                    "",
                    "void droid_macvlan_component_exit(void)",
                    "{",
                    "\tmacvlan_cleanup_module();",
                    "}",
                    "#endif",
                ]
        else:
            _outl.append(_ln)
    s = "\n".join(_outl)
    if _wrapped != 2:
        done.append(f"\u26a0 expected 2 module_init/exit lines, wrapped {_wrapped}")

    _outl = []
    _in_meta = False
    for _ln in s.split("\n"):
        _is_meta = bool(_re.match(r"^MODULE_(LICENSE|DESCRIPTION|AUTHOR)\(", _ln))
        if _is_meta and not _in_meta:
            _outl.append("#ifndef DROID_COMPONENT_BUILD")
            _in_meta = True
        elif not _is_meta and _in_meta:
            _outl.append("#endif")
            _in_meta = False
        _outl.append(_ln)
    if _in_meta:
        _outl.append("#endif")
    s = "\n".join(_outl)
    if _changed:
        done.append("DROID_COMPONENT_BUILD 组件入口与模块宏隔离")

if s != orig:
    p.write_text(s, encoding="utf-8", errors="surrogateescape")

print(t("macvlan_rewrites"))
for d in done:
    print("    -", d)
if not done:
    print(t("macvlan_no_change"))