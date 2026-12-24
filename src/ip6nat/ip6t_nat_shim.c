// SPDX-License-Identifier: GPL-2.0
/*
 * ip6t_nat_shim.c - call 9 unexported kernel functions through runtime addresses.
 *
 * The load script reads the addresses from /proc/kallsyms and passes them as module parameters (KASLR changes each boot).
 * All wrappers are __nocfi so KCFI does not type check the indirect calls.
 * With address 0 they return a graceful failure value and never jump to 0.
 */

#include <linux/version.h>
#include <linux/module.h>
#include <linux/types.h>
#include <linux/kernel.h>
#include <linux/netdevice.h>
#include <linux/skbuff.h>
#include <linux/netfilter.h>
#include <linux/netfilter_ipv6.h>
#include <linux/netfilter/x_tables.h>
#include <linux/netfilter_ipv6/ip6_tables.h>
#include <net/net_namespace.h>
#include <net/netfilter/nf_nat.h>
#include "hk.h"

static unsigned long a_alloc_initial_table;
static unsigned long a_register_table;
static unsigned long a_unregister_table_exit;
static unsigned long a_do_table;
static unsigned long a_find_table;
static unsigned long a_register_template;
static unsigned long a_unregister_template;
static unsigned long a_nat_reg_fn;
static unsigned long a_nat_unreg_fn;

module_param_named(addr_ip6t_alloc_initial_table, a_alloc_initial_table, ulong, 0444);
module_param_named(addr_ip6t_register_table, a_register_table, ulong, 0444);
module_param_named(addr_ip6t_unregister_table_exit, a_unregister_table_exit, ulong, 0444);
module_param_named(addr_ip6t_do_table, a_do_table, ulong, 0444);
module_param_named(addr_xt_find_table, a_find_table, ulong, 0444);
module_param_named(addr_xt_register_template, a_register_template, ulong, 0444);
module_param_named(addr_xt_unregister_template, a_unregister_template, ulong, 0444);
module_param_named(addr_nf_nat_ipv6_register_fn, a_nat_reg_fn, ulong, 0444);
module_param_named(addr_nf_nat_ipv6_unregister_fn, a_nat_unreg_fn, ulong, 0444);

static bool nat_warned;

/*
 * Self-resolution: without an address parameter the module looks it up in the kernel kallsyms table in init.
 * It does not read /proc/kallsyms (with kptr_restrict=2 even kernel-side reads give 0);
 * it recovers the kernel's kallsyms_lookup_name with KallRecon and looks up by name.
 */
#ifdef DROID_COMPONENT_BUILD
/* Called from the non-__init component init when merged into droidspaces_core. */
int droid_nat_shim_resolve(void)
#else
int __init droid_nat_shim_resolve(void)
#endif
{
	static const struct {
		const char *name;
		unsigned long *slot;
		bool req;	/* symbols without which it cannot work */
	} syms[] = {
		{ "ip6t_alloc_initial_table",  &a_alloc_initial_table, true  },
		{ "ip6t_register_table",       &a_register_table,      true  },
		{ "ip6t_do_table",             &a_do_table,            true  },
		{ "xt_register_template",      &a_register_template,   true  },
		{ "nf_nat_ipv6_register_fn",   &a_nat_reg_fn,          true  },
		{ "ip6t_unregister_table_exit",&a_unregister_table_exit, false },
		{ "xt_find_table",             &a_find_table,          false },
		{ "xt_unregister_template",    &a_unregister_template, false },
		{ "nf_nat_ipv6_unregister_fn", &a_nat_unreg_fn,        false },
	};
	int i, miss = 0, hard = 0, hk_ret;

	/*
	 * No resolver: hk_resolve walks kallsyms first, then falls back to a one-shot
	 * kprobe on the symbol. No dependency on KallRecon's klp pointer any more.
	 * droidspaces_core already initialised hk at its entry; calling again returns -EALREADY
	 * (older hk returned 0 with resolve=NULL); both count as ready.
	 *
	 * No resolver: hk_resolve walks kallsyms and falls back to a one-shot
	 * kprobe on the symbol, so the KallRecon klp pointer is no longer needed.
	 */
	hk_ret = hk_init(&(struct hk_cfg){ .resolve = NULL, .write = NULL });
	if (hk_ret && hk_ret != -EALREADY)
		pr_warn("[ip6t-nat-shim] hk init failed, resolution may miss\n");

	for (i = 0; i < (int)ARRAY_SIZE(syms); i++) {
		if (!*syms[i].slot)
			*syms[i].slot = hk_resolve(syms[i].name);
		if (!*syms[i].slot) {
			pr_warn("[ip6t-nat-shim] unresolved: %s (%s)\n",
				syms[i].name, syms[i].req ? "required" : "optional");
			miss++;
			if (syms[i].req)
				hard++;
		}
	}

	pr_info("[ip6t-nat-shim] self-resolved %d/%zu symbols%s\n",
		(int)ARRAY_SIZE(syms) - miss, ARRAY_SIZE(syms),
		hard ? " (required missing)" : "");
	return hard ? -ENOENT : 0;
}

static void nat_warn_once(const char *n)
{
	if (!nat_warned) {
		nat_warned = true;
		pr_warn("[ip6t-nat-shim] missing runtime address for %s; "
			"pass addr_%s=<kallsyms addr>\n", n, n);
	}
}

void *__nocfi droid_nat_ip6t_alloc_initial_table(const struct xt_table *t)
{
	typeof(&ip6t_alloc_initial_table) fn = (void *)a_alloc_initial_table;

	if (unlikely(!fn)) {
		nat_warn_once("ip6t_alloc_initial_table");
		return NULL;
	}
	return fn(t);
}

/*
 * The shape of ip6t_register_table differs between two version ranges:
 *
 *   <=5.10: int ip6t_register_table(net, table, repl, ops,
 *                                   struct xt_table **res)
 *   5.15+ : int ip6t_register_table(net, table, repl, ops)
 *
 * core.c calls the right shape via #if, so only the definition the current kernel needs
 * is kept here: the #define above renamed the kernel header's declaration, and the definition must
 * match it exactly or the macro expansion is a type mismatch.
 */
#if LINUX_VERSION_CODE >= KERNEL_VERSION(5, 15, 0)
int __nocfi droid_nat_ip6t_register_table(struct net *net,
					  const struct xt_table *table,
					  const struct ip6t_replace *repl,
					  const struct nf_hook_ops *ops)
{
	int (*fn)(struct net *, const struct xt_table *,
		  const struct ip6t_replace *, const struct nf_hook_ops *);

	if (unlikely(!a_register_table)) {
		nat_warn_once("ip6t_register_table");
		return -ENOSYS;
	}
	fn = (int (*)(struct net *, const struct xt_table *,
		      const struct ip6t_replace *,
		      const struct nf_hook_ops *))a_register_table;
	return fn(net, table, repl, ops);
}
#else
int __nocfi droid_nat_ip6t_register_table(struct net *net,
					  const struct xt_table *table,
					  const struct ip6t_replace *repl,
					  const struct nf_hook_ops *ops,
					  struct xt_table **res)
{
	int (*fn)(struct net *, const struct xt_table *,
		  const struct ip6t_replace *, const struct nf_hook_ops *,
		  struct xt_table **);

	if (unlikely(!a_register_table)) {
		nat_warn_once("ip6t_register_table");
		return -ENOSYS;
	}
	fn = (int (*)(struct net *, const struct xt_table *,
		      const struct ip6t_replace *, const struct nf_hook_ops *,
		      struct xt_table **))a_register_table;
	return fn(net, table, repl, ops, res);
}
#endif

/*
 * The argument of ip6t_unregister_table_exit changed too:
 *   <=5.10: (struct net *, struct xt_table *)
 *   5.15+ : (struct net *, const char *)
 * on old kernels core.c passes a name, looked up into a table here before calling.
 */
#if LINUX_VERSION_CODE >= KERNEL_VERSION(5, 15, 0)
void __nocfi droid_nat_ip6t_unregister_table_exit(struct net *net,
						  const char *name)
{
	void (*fn)(struct net *, const char *);

	if (unlikely(!a_unregister_table_exit)) {
		nat_warn_once("ip6t_unregister_table_exit");
		return;
	}
	fn = (void (*)(struct net *, const char *))a_unregister_table_exit;
	fn(net, name);
}
#else
void __nocfi droid_nat_ip6t_unregister_table_exit(struct net *net,
						  const char *name)
{
	void (*fn)(struct net *, struct xt_table *);
	struct xt_table *table = net->ipv6.ip6table_nat;

	if (unlikely(!a_unregister_table_exit)) {
		nat_warn_once("ip6t_unregister_table_exit");
		return;
	}
	fn = (void (*)(struct net *, struct xt_table *))a_unregister_table_exit;
	if (table) {
		fn(net, table);
		net->ipv6.ip6table_nat = NULL;
	}
}

/*
 * 5.10 only: when core.c already holds the xt_table*, use this instead of looking up by name.
 * The name has no ip6t_ prefix, so no #define applies and no declaration clashes.
 */
void __nocfi droid_nat_ip6t_unregister_table_exit_tbl(struct net *net,
						      struct xt_table *table)
{
	void (*fn)(struct net *, struct xt_table *);

	if (unlikely(!a_unregister_table_exit)) {
		nat_warn_once("ip6t_unregister_table_exit");
		return;
	}
	if (!table)
		return;
	fn = (void (*)(struct net *, struct xt_table *))a_unregister_table_exit;
	fn(net, table);
	if (net->ipv6.ip6table_nat == table)
		net->ipv6.ip6table_nat = NULL;
}
#endif

/*
 * The signature of ip6t_do_table varies by kernel version. The #define above renamed the header declaration to
 * droid_nat_ip6t_do_table, so this definition must match the **current kernel's** signature exactly,
 * or the compiler reports a type mismatch at the macro expansion.
 *
 *   6.1+  : (void *priv, struct sk_buff *skb, const struct nf_hook_state *state)
 *   <=5.15: (struct sk_buff *skb, const struct nf_hook_state *state,
 *            struct xt_table *table)
 */
#if LINUX_VERSION_CODE >= KERNEL_VERSION(6, 1, 0)
unsigned int __nocfi droid_nat_ip6t_do_table(void *priv, struct sk_buff *skb,
					     const struct nf_hook_state *state)
{
	typeof(&ip6t_do_table) fn = (void *)a_do_table;

	if (unlikely(!fn)) {
		nat_warn_once("ip6t_do_table");
		return NF_ACCEPT;	/* cannot handle: accept, do not drop */
	}
	return fn(priv, skb, state);
}
#else
unsigned int __nocfi droid_nat_ip6t_do_table(struct sk_buff *skb,
					     const struct nf_hook_state *state,
					     struct xt_table *table)
{
	typeof(&ip6t_do_table) fn = (void *)a_do_table;

	if (unlikely(!fn)) {
		nat_warn_once("ip6t_do_table");
		return NF_ACCEPT;
	}
	return fn(skb, state, table);
}

/*
 * On old kernels nf_hookfn is already (void *priv, skb, state), but the real ip6t_do_table
 * wants (skb, state, table). priv holds that xt_table; take it out and pass it on.
 *
 * This must stay inside #else: on new kernels droid_nat_ip6t_do_table is
 * (priv, skb, state) and calling it as (skb, state, table) here is a type mismatch.
 */
unsigned int __nocfi droid_nat_ip6t_do_table_legacy(void *priv,
						    struct sk_buff *skb,
						    const struct nf_hook_state *state)
{
	/* a_do_table is a runtime address as unsigned long; convert to a function pointer first */
	unsigned int (*fn)(struct sk_buff *, const struct nf_hook_state *,
	                   struct xt_table *) =
		(unsigned int (*)(struct sk_buff *,
		                  const struct nf_hook_state *,
		                  struct xt_table *))a_do_table;

	if (unlikely(!fn)) {
		nat_warn_once("ip6t_do_table");
		return NF_ACCEPT;
	}
	return fn(skb, state, (struct xt_table *)priv);
}
#endif

/*
 * xt_find_table is also an external symbol only since 5.15 (5.10 has just xt_find_table_lock,
 * not exported). On 5.10 core.c takes the table from net->ipv6.ip6table_nat and does not use this
 * shim; the 5.10 branch of unregister reads that field too.
 */
#if LINUX_VERSION_CODE >= KERNEL_VERSION(5, 15, 0)
struct xt_table *__nocfi droid_nat_xt_find_table(struct net *net, u8 af,
						 const char *name)
{
	typeof(&xt_find_table) fn = (void *)a_find_table;

	if (unlikely(!fn)) {
		nat_warn_once("xt_find_table");
		return NULL;
	}
	return fn(net, af, name);
}
#endif

/*
 * 5.10 has no xt_register_template API pair at all (the template mechanism came in 5.15),
 * so its headers declare nothing and typeof(&xt_...)
 * cannot work here. core.c takes the old path of building the table in init_net via #if,
 * so this part is compiled only on 5.15+.
 */
#if LINUX_VERSION_CODE >= KERNEL_VERSION(5, 15, 0)
int __nocfi droid_nat_xt_register_template(const struct xt_table *t,
					   int (*table_init)(struct net *net))
{
	int (*fn)(const struct xt_table *, int (*)(struct net *));

	if (unlikely(!a_register_template)) {
		nat_warn_once("xt_register_template");
		return -ENOSYS;
	}
	fn = (int (*)(const struct xt_table *,
		      int (*)(struct net *)))a_register_template;
	return fn(t, table_init);
}

void __nocfi droid_nat_xt_unregister_template(const struct xt_table *t)
{
	void (*fn)(const struct xt_table *);

	if (unlikely(!a_unregister_template)) {
		nat_warn_once("xt_unregister_template");
		return;
	}
	fn = (void (*)(const struct xt_table *))a_unregister_template;
	fn(t);
}
#endif

int __nocfi droid_nat_nf_nat_ipv6_register_fn(struct net *net,
					      const struct nf_hook_ops *ops)
{
	typeof(&nf_nat_ipv6_register_fn) fn = (void *)a_nat_reg_fn;

	if (unlikely(!fn)) {
		nat_warn_once("nf_nat_ipv6_register_fn");
		return -ENOSYS;
	}
	return fn(net, ops);
}

void __nocfi droid_nat_nf_nat_ipv6_unregister_fn(struct net *net,
						 const struct nf_hook_ops *ops)
{
	typeof(&nf_nat_ipv6_unregister_fn) fn = (void *)a_nat_unreg_fn;

	if (unlikely(!fn)) {
		nat_warn_once("nf_nat_ipv6_unregister_fn");
		return;
	}
	fn(net, ops);
}
