/* SPDX-License-Identifier: GPL-2.0 */
/*
 * ip6t_nat_shim.h - redirect 9 unexported kernel symbols to shims in this module.
 *
 * This kernel has CONFIG_IP6_NF_NAT=n + CONFIG_TRIM_UNUSED_KSYMS=y: the functions exist
 * (visible in kallsyms) but are not exported. Macros rename calls/address-of to the shims, which call
 * the real functions through runtime addresses passed at load time.
 *
 * Force-included with -include ahead of every include in ip6table_nat.c, so extern declarations in
 * kernel headers are renamed too and the compiler checks signatures (no forward declarations needed here).
 */
#ifndef IP6T_NAT_SHIM_H
#define IP6T_NAT_SHIM_H

#define ip6t_alloc_initial_table	droid_nat_ip6t_alloc_initial_table
#define ip6t_register_table		droid_nat_ip6t_register_table
#define ip6t_unregister_table_exit	droid_nat_ip6t_unregister_table_exit
#define ip6t_do_table			droid_nat_ip6t_do_table
#define xt_find_table			droid_nat_xt_find_table
#define xt_register_template		droid_nat_xt_register_template
#define xt_unregister_template		droid_nat_xt_unregister_template
#define nf_nat_ipv6_register_fn		droid_nat_nf_nat_ipv6_register_fn
#define nf_nat_ipv6_unregister_fn	droid_nat_nf_nat_ipv6_unregister_fn

#endif /* IP6T_NAT_SHIM_H */
