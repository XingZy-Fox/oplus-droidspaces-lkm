// SPDX-License-Identifier: GPL-2.0-only
/*
 * droidspaces_core - this repository's own container components merged into one module
 *
 * One load, one hk engine, one vermagic. Features go through the component table (component.c):
 *
 *   - each component initialises independently; a failure only degrades, the rest keep working;
 *   - unload releases them in reverse order;
 *   - component_blacklist=pids,cpu skips components at load time.
 *
 * This file initialises the hk engine once before starting components; -EALREADY from a
 * component's own hk_init counts as success. Teardown happens after all components are released.
 */
#include <linux/init.h>
#include <linux/module.h>

#include "common.h"
#include "component.h"

int droid_lkm4ctr_component_init(void);
void droid_lkm4ctr_component_exit(void);
int droid_devtmpfs_component_init(void);
void droid_devtmpfs_component_exit(void);
int droid_ip6nat_component_init(void);
void droid_ip6nat_component_exit(void);
int droid_macvlan_component_init(void);
void droid_macvlan_component_exit(void);
int droid_pids_component_init(void);
void droid_pids_component_exit(void);
int droid_cpu_component_init(void);
void droid_cpu_component_exit(void);
int droid_uart_guard_component_init(void);
void droid_uart_guard_component_exit(void);

static const struct droid_component droid_core_components[] = {
	{ "lkm4ctr",    droid_lkm4ctr_component_init,    droid_lkm4ctr_component_exit    },
	{ "pids",       droid_pids_component_init,       droid_pids_component_exit       },
	{ "cpu",        droid_cpu_component_init,        droid_cpu_component_exit        },
	{ "uart_guard", droid_uart_guard_component_init, droid_uart_guard_component_exit },
	{ "devtmpfs",   droid_devtmpfs_component_init,   droid_devtmpfs_component_exit   },
	{ "ip6nat",     droid_ip6nat_component_init,     droid_ip6nat_component_exit     },
	{ "macvlan",    droid_macvlan_component_init,    droid_macvlan_component_exit    },
};

static int __init droid_core_init(void)
{
	ctl_hk_init();
	return droid_component_start(droid_core_components,
				     ARRAY_SIZE(droid_core_components));
}

static void __exit droid_core_exit(void)
{
	droid_component_stop(droid_core_components,
			     ARRAY_SIZE(droid_core_components));
	ctl_hk_exit();
}

module_init(droid_core_init);
module_exit(droid_core_exit);

MODULE_LICENSE("GPL");
MODULE_DESCRIPTION("Droidspaces core components: lkm4ctr, pids, cpu, uart_guard, devtmpfs, ip6nat, macvlan");
MODULE_AUTHOR("misaka5202");
