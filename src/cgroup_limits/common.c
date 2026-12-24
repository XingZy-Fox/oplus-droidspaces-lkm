// SPDX-License-Identifier: GPL-2.0
/*
 * Implementation of the shared infrastructure of droid_lkm_pids / droid_lkm_cpu.
 * See common.h.
 */

#include <linux/kernel.h>
#include <linux/module.h>
#include <linux/sched.h>
#include <linux/cgroup.h>
#include <linux/kernfs.h>
#include <linux/uaccess.h>
#include "hk.h"
#include <linux/errno.h>
#include <asm/rwonce.h>

#include "common.h"

bool __nocfi ctl_read_ptr(unsigned long addr, unsigned long *out)
{
	if (!addr || !out)
		return false;
	return copy_from_kernel_nofault(out, (void *)addr, sizeof(*out)) == 0;
}

bool ctl_is_kptr(unsigned long v)
{
	if (!v)
		return false;
	/* the top 16 bits of an arm64 kernel virtual address are all 1 */
	return (v & 0xffff000000000000UL) == 0xffff000000000000UL;
}

/* ------------------------------------------------ optional kprobe ---
 *
 * See common.h. All four function pointers are resolved at runtime and are NULL if not found;
 * the wrappers then return -ENOSYS or just return, and callers skip on a best-effort basis.
 */
static int (*ctl_reg_kprobe)(struct kprobe *p);
static void (*ctl_unreg_kprobe)(struct kprobe *p);
static int (*ctl_reg_kretprobe)(struct kretprobe *rp);
static void (*ctl_unreg_kretprobe)(struct kretprobe *rp);
static bool ctl_probe_tried;

static void ctl_probe_resolve(void)
{
	unsigned long a;

	if (ctl_probe_tried)
		return;
	ctl_probe_tried = true;

	/*
	 * Function addresses use hk_resolve, which has three lookup paths (consumer callback,
	 * kallsyms walk, one-shot kprobe). Data anchors use hk_resolve_data,
	 * which does not follow trampolines (see ctl_anchors_resolve).
	 *
	 * Function addresses go through hk_resolve (three resolution paths);
	 * data anchors go through hk_resolve_data, which does not follow
	 * stubs (see ctl_anchors_resolve).
	 */
	a = hk_resolve("register_kprobe");
	if (a && ctl_is_kptr(a))
		ctl_reg_kprobe = (void *)a;
	a = hk_resolve("unregister_kprobe");
	if (a && ctl_is_kptr(a))
		ctl_unreg_kprobe = (void *)a;
	a = hk_resolve("register_kretprobe");
	if (a && ctl_is_kptr(a))
		ctl_reg_kretprobe = (void *)a;
	a = hk_resolve("unregister_kretprobe");
	if (a && ctl_is_kptr(a))
		ctl_unreg_kretprobe = (void *)a;
}

int __nocfi ctl_probe_register(struct kprobe *p)
{
	ctl_probe_resolve();
	if (!ctl_reg_kprobe)
		return -ENOSYS;
	return ctl_reg_kprobe(p);
}

void __nocfi ctl_probe_unregister(struct kprobe *p)
{
	if (ctl_unreg_kprobe)
		ctl_unreg_kprobe(p);
}

int __nocfi ctl_kretprobe_register(struct kretprobe *rp)
{
	ctl_probe_resolve();
	if (!ctl_reg_kretprobe)
		return -ENOSYS;
	return ctl_reg_kretprobe(rp);
}

void __nocfi ctl_kretprobe_unregister(struct kretprobe *rp)
{
	if (ctl_unreg_kretprobe)
		ctl_unreg_kretprobe(rp);
}

int __nocfi ctl_anchors_resolve(struct ctl_anchors *a)
{
	if (!a)
		return -EINVAL;

	/*
	 * Data addresses must not be resolved by following trampolines, so use hk_resolve_data.
	 * Data addresses must not follow stubs, hence hk_resolve_data.
	 */
	a->subsys = hk_resolve_data("cgroup_subsys");
	a->init_css = hk_resolve_data("init_css_set");
	a->dfl_root = hk_resolve_data("cgrp_dfl_root");
	a->init_task = hk_resolve_data("init_task");

	if (!a->subsys || !a->init_css || !a->dfl_root || !a->init_task)
		return -EOPNOTSUPP;
	return 0;
}

int __nocfi ctl_subsys_count(unsigned long subsys)
{
	unsigned long v;
	int i, n = 0;

	if (!subsys)
		return -1;

	/*
	 * The tail of cgroup_subsys[] is empty, but some kernels leave padding or gaps,
	 * so besides being readable it must look like a kernel pointer, or garbage is counted as a controller.
	 */
	for (i = 0; i < 64; i++) {
		if (!ctl_read_ptr(subsys + (unsigned long)i * 8, &v))
			break;
		if (!ctl_is_kptr(v))
			break;
		n++;
	}
	return n > 0 ? n : -1;
}

int __nocfi ctl_layout_probe(struct ctl_layout *out, const char *warn_tag)
{
	struct ctl_anchors a;
	unsigned long expect_root, v, off;
	int controllers, ret;

	if (!out)
		return -EINVAL;
	memset(out, 0, sizeof(*out));
	out->built_against = (int)CGROUP_SUBSYS_COUNT;

	ret = ctl_anchors_resolve(&a);
	if (ret) {
		pr_warn("[%s] layout anchors missing (subsys=%d init_css=%d "
			"dfl_root=%d init_task=%d)\n",
			warn_tag ? warn_tag : "cgrouplimits",
			!!a.subsys, !!a.init_css, !!a.dfl_root, !!a.init_task);
		return ret;
	}

	controllers = ctl_subsys_count(a.subsys);
	if (controllers < 0) {
		pr_warn("[%s] cannot count cgroup_subsys[]\n",
			warn_tag ? warn_tag : "cgrouplimits");
		return -EOPNOTSUPP;
	}

	out->controllers = controllers;
	out->delta_bytes = (long)(controllers - out->built_against) * 8;
	out->css_dfl_cgrp_off = offsetof(struct css_set, dfl_cgrp) +
				(unsigned long)out->delta_bytes;
	out->task_cgroups_off = offsetof(struct task_struct, cgroups);
	out->kn_priv_off = offsetof(struct kernfs_node, priv);

	/* Check 1: init_css_set.dfl_cgrp must equal &cgrp_dfl_root.cgrp */
	expect_root = a.dfl_root + offsetof(struct cgroup_root, cgrp);
	off = out->css_dfl_cgrp_off;
	if (!ctl_read_ptr(a.init_css + off, &v) || v != expect_root) {
		pr_warn("[%s] css_set.dfl_cgrp unverified: controllers=%d "
			"off=%lu got=0x%lx want=0x%lx\n",
			warn_tag ? warn_tag : "cgrouplimits",
			controllers, off, v, expect_root);
		return -EINVAL;
	}
	out->css_verified = true;

	/* Check 2: init_task.cgroups must equal &init_css_set */
	off = out->task_cgroups_off;
	if (!ctl_read_ptr(a.init_task + off, &v) || v != a.init_css) {
		pr_warn("[%s] task_struct.cgroups unverified: off=%lu "
			"got=0x%lx want=0x%lx\n",
			warn_tag ? warn_tag : "cgrouplimits",
			off, v, a.init_css);
		return -EINVAL;
	}
	out->task_verified = true;

	return 0;
}

static void (*ctl_iter_start)(struct cgroup_subsys_state *css,
			      unsigned int flags, struct css_task_iter *it);
static struct task_struct *(*ctl_iter_next)(struct css_task_iter *it);
static void (*ctl_iter_end)(struct css_task_iter *it);

int __nocfi ctl_walk_tasks(struct cgroup *cgrp,
			   void (*cb)(struct task_struct *tsk, void *arg),
			   void *arg)
{
	struct cgroup *queue[CTL_WALK_MAX];
	struct css_task_iter it;
	struct task_struct *tsk;
	void (*iter_start)(struct cgroup_subsys_state *, unsigned int,
			   struct css_task_iter *);
	struct task_struct *(*iter_next)(struct css_task_iter *);
	void (*iter_end)(struct css_task_iter *);
	int head = 0, tail = 1, n = 0;
	bool truncated = false;

	/*
	 * Lazy resolution: publish the three pointers with release semantics so
	 * concurrent walkers either see all of them or none.
	 */
	iter_start = smp_load_acquire(&ctl_iter_start);
	if (!iter_start) {
		iter_next = (void *)hk_resolve("css_task_iter_next");
		iter_end = (void *)hk_resolve("css_task_iter_end");
		iter_start = (void *)hk_resolve("css_task_iter_start");
		if (!iter_start || !iter_next || !iter_end)
			return -ENOSYS;
		WRITE_ONCE(ctl_iter_next, iter_next);
		WRITE_ONCE(ctl_iter_end, iter_end);
		smp_store_release(&ctl_iter_start, iter_start);
	} else {
		iter_next = READ_ONCE(ctl_iter_next);
		iter_end = READ_ONCE(ctl_iter_end);
	}
	if (!iter_next || !iter_end)
		return -ENOSYS;

	queue[0] = cgrp;
	while (head < tail) {
		struct cgroup *c = queue[head++];
		struct cgroup_subsys_state *child;

		/* flags 0: every thread, not only thread group leaders */
		iter_start(&c->self, 0, &it);
		while ((tsk = iter_next(&it))) {
			if (cb)
				cb(tsk, arg);
			n++;
		}
		iter_end(&it);

		rcu_read_lock();
		list_for_each_entry_rcu(child, &c->self.children, sibling) {
			if (tail >= CTL_WALK_MAX) {
				truncated = true;
				break;
			}
			if (!(child->flags & CSS_NO_REF) &&
			    !percpu_ref_tryget(&child->refcnt))
				continue;
			queue[tail++] = child->cgroup;
		}
		rcu_read_unlock();

		if (c != cgrp && !(c->self.flags & CSS_NO_REF))
			percpu_ref_put(&c->self.refcnt);
	}
	return truncated ? -E2BIG : n;
}
