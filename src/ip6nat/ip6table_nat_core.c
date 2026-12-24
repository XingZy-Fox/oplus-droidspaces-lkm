// SPDX-License-Identifier: GPL-2.0-only
/*
 * Copyright (c) 2011 Patrick McHardy <kaber@trash.net>
 *
 * Based on Rusty Russell's IPv4 NAT code. Development of IPv6 NAT
 * funded by Astaro.
 */

#include <linux/version.h>
#include <linux/module.h>
#include <linux/netfilter.h>
#include <linux/netfilter_ipv6.h>
#include <linux/netfilter_ipv6/ip6_tables.h>
#include <linux/ipv6.h>
#include <net/ipv6.h>

#include <net/netfilter/nf_nat.h>

/*
 * Headers of old kernels (5.10/5.15) have no public declaration of xt_find_table, so calling it is
 * an implicit declaration and fails with -Werror. Declare it here: all kernel headers are included by now and u8 etc.
 * are available. __nocfi must match the definition in shim.c, or the types differ.
 */
extern struct xt_table *__nocfi droid_nat_xt_find_table(struct net *net, u8 af,
                                                        const char *name);

#if LINUX_VERSION_CODE < KERNEL_VERSION(5, 15, 0)
/* 5.10 only: unregister entry that takes an xt_table* directly */
extern void __nocfi droid_nat_ip6t_unregister_table_exit_tbl(
                                struct net *net, struct xt_table *table);
#endif

#if LINUX_VERSION_CODE < KERNEL_VERSION(6, 1, 0)
/* hook entry for old kernels: priv carries the xt_table, forwarded to the old-signature do_table */
extern unsigned int __nocfi droid_nat_ip6t_do_table_legacy(
                                void *priv, struct sk_buff *skb,
                                const struct nf_hook_state *state);
#endif

struct ip6table_nat_pernet {
	struct nf_hook_ops *nf_nat_ops;
};

static unsigned int ip6table_nat_net_id __read_mostly;

static const struct xt_table nf_nat_ipv6_table = {
	.name		= "nat",
	.valid_hooks	= (1 << NF_INET_PRE_ROUTING) |
			  (1 << NF_INET_POST_ROUTING) |
			  (1 << NF_INET_LOCAL_OUT) |
			  (1 << NF_INET_LOCAL_IN),
	.me		= THIS_MODULE,
	.af		= NFPROTO_IPV6,
};

/*
 * The signature of ip6t_do_table changed in 6.1:
 *
 *   5.15 and earlier: unsigned int ip6t_do_table(struct sk_buff *skb,
 *                                          const struct nf_hook_state *state,
 *                                          struct xt_table *table)
 *   6.1 and newer:    unsigned int ip6t_do_table(void *priv, struct sk_buff *skb,
 *                                          const struct nf_hook_state *state)
 *
 * while nf_hookfn has been (void *priv, sk_buff*, state*) since 5.15.
 * Assigning it directly to .hook on old kernels puts a 3-argument pointer into a 3-argument slot
 * with mismatched types (the old third argument is xt_table*, not nf_hook_state*).
 *
 * A thin wrapper connects the two: new versions forward directly; old ones take
 * xt_table back from priv and call with the old signature.
 */
static unsigned int __nocfi droid_nat_hook_entry(void *priv,
                                                 struct sk_buff *skb,
                                                 const struct nf_hook_state *state)
{
#if LINUX_VERSION_CODE >= KERNEL_VERSION(6, 1, 0)
    return droid_nat_ip6t_do_table(priv, skb, state);
#else
    return droid_nat_ip6t_do_table_legacy(priv, skb, state);
#endif
}

static const struct nf_hook_ops nf_nat_ipv6_ops[] = {
	{
		.hook		= droid_nat_hook_entry,
		.pf		= NFPROTO_IPV6,
		.hooknum	= NF_INET_PRE_ROUTING,
		.priority	= NF_IP6_PRI_NAT_DST,
	},
	{
		.hook		= droid_nat_hook_entry,
		.pf		= NFPROTO_IPV6,
		.hooknum	= NF_INET_POST_ROUTING,
		.priority	= NF_IP6_PRI_NAT_SRC,
	},
	{
		.hook		= droid_nat_hook_entry,
		.pf		= NFPROTO_IPV6,
		.hooknum	= NF_INET_LOCAL_OUT,
		.priority	= NF_IP6_PRI_NAT_DST,
	},
	{
		.hook		= droid_nat_hook_entry,
		.pf		= NFPROTO_IPV6,
		.hooknum	= NF_INET_LOCAL_IN,
		.priority	= NF_IP6_PRI_NAT_SRC,
	},
};

static int ip6t_nat_register_lookups(struct net *net)
{
	struct ip6table_nat_pernet *xt_nat_net;
	struct nf_hook_ops *ops;
	struct xt_table *table;
	int i, ret;

#if LINUX_VERSION_CODE >= KERNEL_VERSION(5, 15, 0)
	table = xt_find_table(net, NFPROTO_IPV6, "nat");
#else
	/* 5.10 has no external symbol xt_find_table; the kernel keeps the registered table
	 * in net->ipv6.ip6table_nat, so just take it. */
	table = net->ipv6.ip6table_nat;
#endif
	if (WARN_ON_ONCE(!table))
		return -ENOENT;

	xt_nat_net = net_generic(net, ip6table_nat_net_id);
	ops = kmemdup(nf_nat_ipv6_ops, sizeof(nf_nat_ipv6_ops), GFP_KERNEL);
	if (!ops)
		return -ENOMEM;

	for (i = 0; i < ARRAY_SIZE(nf_nat_ipv6_ops); i++) {
		ops[i].priv = table;
		ret = nf_nat_ipv6_register_fn(net, &ops[i]);
		if (ret) {
			while (i)
				nf_nat_ipv6_unregister_fn(net, &ops[--i]);

			kfree(ops);
			return ret;
		}
	}

	xt_nat_net->nf_nat_ops = ops;
	return 0;
}

static void ip6t_nat_unregister_lookups(struct net *net)
{
	struct ip6table_nat_pernet *xt_nat_net = net_generic(net, ip6table_nat_net_id);
	struct nf_hook_ops *ops = xt_nat_net->nf_nat_ops;
	int i;

	if (!ops)
		return;

	for (i = 0; i < ARRAY_SIZE(nf_nat_ipv6_ops); i++)
		nf_nat_ipv6_unregister_fn(net, &ops[i]);

	kfree(ops);
}

static int ip6table_nat_table_init(struct net *net)
{
	struct ip6t_replace *repl;
	int ret;

	repl = ip6t_alloc_initial_table(&nf_nat_ipv6_table);
	if (repl == NULL)
		return -ENOMEM;
#if LINUX_VERSION_CODE >= KERNEL_VERSION(5, 15, 0)
	ret = ip6t_register_table(net, &nf_nat_ipv6_table, repl, NULL);
#else
	/* ip6t_register_table on 5.10 has one more output argument; the registered table must be stored back into
	 * net->ipv6.ip6table_nat: later lookups and exit rely on it to find the table. */
	if (net->ipv6.ip6table_nat) {
		kfree(repl);
		return 0;
	}
	ret = ip6t_register_table(net, &nf_nat_ipv6_table, repl, NULL,
				  &net->ipv6.ip6table_nat);
#endif
	if (ret < 0) {
		kfree(repl);
		return ret;
	}

	ret = ip6t_nat_register_lookups(net);
#if LINUX_VERSION_CODE < KERNEL_VERSION(5, 15, 0)
	/* ip6t_unregister_table_exit on 5.10 takes an xt_table*, and the
	 * #define renamed the call to the shim, so pass the table pointer in that shape. */
	if (ret < 0 && net->ipv6.ip6table_nat)
		droid_nat_ip6t_unregister_table_exit_tbl(net,
						net->ipv6.ip6table_nat);
#else
	if (ret < 0)
		ip6t_unregister_table_exit(net, "nat");
#endif

	kfree(repl);
	return ret;
}

static void __net_exit ip6table_nat_net_pre_exit(struct net *net)
{
	ip6t_nat_unregister_lookups(net);
}

static void __net_exit ip6table_nat_net_exit(struct net *net)
{
#if LINUX_VERSION_CODE < KERNEL_VERSION(5, 15, 0)
	if (net->ipv6.ip6table_nat)
		droid_nat_ip6t_unregister_table_exit_tbl(net,
						net->ipv6.ip6table_nat);
#else
	ip6t_unregister_table_exit(net, "nat");
#endif
}

static struct pernet_operations ip6table_nat_net_ops = {
	.pre_exit = ip6table_nat_net_pre_exit,
	.exit	= ip6table_nat_net_exit,
	.id	= &ip6table_nat_net_id,
	.size	= sizeof(struct ip6table_nat_pernet),
};

#ifdef DROID_COMPONENT_BUILD
int droid_nat_shim_resolve(void);
#else
int __init droid_nat_shim_resolve(void);
#endif

#ifdef DROID_COMPONENT_BUILD
int droid_ip6nat_component_init(void)
#else
static int __init ip6table_nat_init(void)
#endif
{
	int ret;

	ret = droid_nat_shim_resolve();
	if (ret)
		return ret;

	/* net->gen->ptr[ip6table_nat_net_id] must be allocated
	 * before calling ip6t_nat_register_lookups().
	 */
	ret = register_pernet_subsys(&ip6table_nat_net_ops);
	if (ret < 0)
		return ret;

#if LINUX_VERSION_CODE >= KERNEL_VERSION(5, 15, 0)
	/* 5.15+ uses templates: register a "table template"; for each netns
	 * ip6table_nat_table_init builds the actual xt_table. */
	ret = xt_register_template(&nf_nat_ipv6_table,
				   ip6table_nat_table_init);
	if (ret)
		unregister_pernet_subsys(&ip6table_nat_net_ops);
#else
	/* 5.10 has no xt_register_template; build the table once in init_net only. */
	ret = ip6table_nat_table_init(&init_net);
	if (ret)
		unregister_pernet_subsys(&ip6table_nat_net_ops);
#endif

	return ret;
}

#ifdef DROID_COMPONENT_BUILD
void droid_ip6nat_component_exit(void)
#else
static void __exit ip6table_nat_exit(void)
#endif
{
#if LINUX_VERSION_CODE >= KERNEL_VERSION(5, 15, 0)
	xt_unregister_template(&nf_nat_ipv6_table);
#endif
	unregister_pernet_subsys(&ip6table_nat_net_ops);
}

#ifndef DROID_COMPONENT_BUILD
module_init(ip6table_nat_init);
module_exit(ip6table_nat_exit);

MODULE_LICENSE("GPL");
MODULE_DESCRIPTION("Ip6tables legacy nat table");
#endif
