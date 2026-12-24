/* SPDX-License-Identifier: GPL-2.0-only */
/*
 * component - several optional components in one module
 *
 * droidspaces_core puts all container components into one .ko, and a failure in any of them
 * should not stop the whole module from loading. The component table gives each feature an init/exit pair:
 * started in order, failures are logged and skipped; unload releases the started ones in reverse order.
 *
 * The component_blacklist parameter (e.g. "pids,cpu" or "devtmpfs,ip6nat") lets the user or
 * service.sh skip components at load time without repackaging.
 */
#ifndef _DROID_COMPONENT_H
#define _DROID_COMPONENT_H

#include <linux/types.h>

struct droid_component {
	const char *name;
	int (*init)(void);
	void (*exit)(void);
};

/* Start list in order, skipping blacklisted and failed items; 0 if at least one started, else -ENODEV. */
int droid_component_start(const struct droid_component *list, int n);
/* Release started components in reverse start order. */
void droid_component_stop(const struct droid_component *list, int n);
/* Whether name is in component_blacklist (comma separated, exact match). */
bool droid_component_blacklisted(const char *name);

#endif /* _DROID_COMPONENT_H */
