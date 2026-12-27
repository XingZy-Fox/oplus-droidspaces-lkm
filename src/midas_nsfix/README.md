# midas_nsfix

**English** | [简体中文](README.zh-CN.md)

Stop the OnePlus `oplus_bsp_midas` cpufreq accounting hook from dereferencing
the NULL returned by `find_task_by_vpid()` when a container process is
accounted from a non-initial PID namespace.

## Problem

`oplus_bsp_midas` registers `midas_record_task_times()` on the
`android_vh_cpufreq_acct_update_power` vendor hook. The hook is called from the
scheduler/cpufreq accounting path (the timer tick). For a process that is not
yet in its table, both known implementations of the module do, roughly:

```c
entry->id[ID_PID]  = task_pid_nr(p);
entry->id[ID_TGID] = task_tgid_nr(p);     /* initial-PID-namespace value */

rcu_read_lock();
task = find_task_by_vpid(entry->id[ID_TGID]);  /* resolved in current's ns */
rcu_read_unlock();
strncpy(entry->tgid_name, task->comm, TASK_COMM_LEN);   /* NULL dereference */
```

- `vendor/oplus/kernel/cpu/midas/v1_gki/midas_ioctl.c`,
  `update_or_create_entry_locked()`.
- `vendor/oplus/kernel/cpu/midas/v2/midas_cpu.c`, `update_entry_locked()`.

`task_tgid_nr(p)` is always the pid in the **initial** PID namespace, while
`find_task_by_vpid()` resolves its argument through
`task_active_pid_ns(current)`. When the tick accounts a Droidspaces container
process, `current` lives in a non-initial PID namespace: the global tgid is not
the pid this namespace knows the task by, the lookup returns NULL, and the next
line dereferences it. On a OnePlus device with this module loaded, starting a
container process is enough to reach the path. Android's own processes are
unaffected because for them both values name the same task.

## Fix

A wrapper on the `android_vh_cpufreq_acct_update_power` vendor hook tracepoint.
At load time the module locates the callback whose function address lies in
the `oplus_bsp_midas*` module, unregisters it with the exported tracepoint API,
and registers `mnsf_cpufreq_wrapper` in its place. The wrapper skips the vendor
callback when `current` or the accounted task `p` is in a non-initial PID
namespace; otherwise it invokes the original callback with its original data
pointer.

A kprobe on `find_task_by_vpid()` was tried first, but the kernel's reentrant
kprobe path skips its pre_handler when a timer tick interrupts a kretprobe
trampoline: lkm4ctr installs kretprobes on every shadow-hook replacement, and
their return handler sets the per-CPU `current_kprobe` marker. A tracepoint
callback is invoked directly by the iterator and is not affected by that
state.

Caller attribution uses `within_module()`, a `static inline` in `module.h`
that resolves `struct module` layout at compile time. `mnsf_layout_ok()` checks
the layout against two addresses in this module and a plausible text size
before arming; if the check fails the module refuses to load instead of risking
misattributed callbacks. See [Risks and limits](#risks-and-limits).

## Dry run (first-install preflight)

`mnsf_activate=0` loads the module **without replacing the callback**:

```sh
insmod midas_nsfix.ko mnsf_activate=0
```

It still validates `struct module`, resolves `oplus_bsp_midas` if it is
present, checks that its callback is registered on the cpufreq vendor hook,
and exports what it found. Nothing is changed, so this is the safe way to
answer "would this work here?" on an unverified device. The module stays
resident and removable.

State is readable without unloading:

```sh
P=/sys/module/midas_nsfix/parameters
cat $P/mnsf_active       # 1 = wrapper installed, 0 = dry-run / not active
cat $P/mnsf_probe_ok     # 1 = oplus_bsp_midas callback found on the tracepoint
cat $P/mnsf_layout_valid # 1 = struct module layout self-check passed
cat $P/mnsf_driver       # bound module name, "(none)" if not loaded yet
cat $P/mnsf_hits         # callbacks skipped for container tasks (approximate)
cat $P/midas_prefix      # callback module-name prefix (default oplus_bsp_midas)
cat $P/mnsf_resolve_left # unused compatibility parameter (always 0)
```

The module package wires this up: `touch <module dir>/midas_nsfix_dryrun`
before boot loads `mnsf_activate=0`; `action.sh doctor` prints the same state
plus a machine-readable `mnsf_status ...` line. Default
(`mnsf_activate=1`) is unchanged behaviour.

## Why not rebuild `oplus_bsp_midas.ko`

That path needs the vendor module source, symbol CRC matching against the
running kernel, and either replacing the module in `vendor_dlkm` or
`rmmod`-ing a vendor module the running system may be using. A tracepoint
wrapper needs none of that and survives an OTA. The source-level fix is the
right long-term answer: [OnePlusOSS/android_kernel_modules_and_devicetree_oneplus_sm8750
PR #11](https://github.com/OnePlusOSS/android_kernel_modules_and_devicetree_oneplus_sm8750/pull/11)
guards the returned task and moves the `task->comm` copy under the same
`rcu_read_lock()`. This module applies the null-deref protection to already
built vendor modules.

## Why skip only non-initial PID namespace tasks

The prebuilt vendor callback cannot be made safe from outside without
changing its pid lookup, so the wrapper skips it for tasks in non-initial PID
namespaces and keeps the original callback for host tasks. Host accounting is
unchanged; container tasks lose the vendor cpufreq statistics until the
source-level fix is present. Skipping the callback for every task would also
stop the panic, but would discard host statistics and is not necessary.

## Risks and limits

### `struct module` layout mismatch

`within_module()` is a static inline reading `struct module` layout fields. The
module is built against the DDK headers while the device runs the vendor's
build; vendor additions (for example `CONFIG_MODULE_SCMVERSION=y` on some
devices) can shift those offsets.

Wrong offsets mean wrong callback classification. A false negative leaves the
vendor callback in place (the crash remains). A false positive could
unregister another tracepoint callback whose address is misclassified as
belonging to the midas module. `mnsf_layout_ok()` guards this before the
callback is replaced. It cannot prove the layout is byte-exact - a partially
shifted struct could still pass - so it is a tripwire, not a proof. It is
recorded in `mnsf_layout_valid`.

The size read follows whichever layout the build headers use: `core_layout`
before 6.4, `mem[MOD_TEXT]` from 6.4 on. The guard therefore compiles on every
supported KMI; the runtime tripwire decides whether it holds.

### `oplus_bsp_midas` built into vmlinux

`mnsf_resolve_midas()` walks the module list. A kernel with the driver built in
rather than as a module has no entry to find, so the lookup fails, the module
loads, and nothing is redirected. There is no error - the crash keeps happening
exactly as before. Built-in midas cannot be handled from a module without
knowing its text range by other means. Check `/proc/modules` for
`oplus_bsp_midas`; the shipped OnePlus builds load it as a module.

### Tracepoint APIs not exported

The module needs `__tracepoint_android_vh_cpufreq_acct_update_power`,
`tracepoint_probe_register` and `tracepoint_probe_unregister`. If a vendor
kernel lacks any of them, the module fails to load with an unknown-symbol
error; there is no kprobe fallback because a kprobe would be skipped in the
reentrancy window anyway.

### Vendor call sites

The wrapper skips the vendor callback whenever `current` or `p` is outside the
initial PID namespace, so it does not depend on which task the vendor looks
up. On the host both are in the initial namespace and the original callback
runs unchanged. Keep the module's `midas_prefix` narrow and re-read the README
after an OTA that changes `oplus_bsp_midas`.

### The vendor's unlocked `task->comm` read remains

The source-level fix also moves the `strncpy()` under `rcu_read_lock()`; the
vendor code releases RCU before using the returned task. This module cannot fix
that ordering from outside. Container tasks skip the callback entirely, but
the host path still has the vendor's lock ordering issue; the source-level fix
remains the clean long-term answer.

### Counter is approximate

`mnsf_hits` is a plain `unsigned long` incremented from every CPU without
serialisation. Concurrent hits can be lost. Use it to judge order of magnitude,
not to account exactly.

### Not yet measured on hardware

This module was written against the published OnePlus sources and the
reproducer described above; it has not been measured on a OnePlus Ace 6
(SM8750) here. Do the dry run first, check `mnsf_probe_ok` /
`mnsf_layout_valid` / `mnsf_driver`, then arm it and start a container while
watching `dmesg`. The expected change is that the tick no longer panics in
`midas_record_task_times()`; report the `mnsf_status` line and the relevant
`dmesg` if it does not.

## Build

Built in-tree against a DDK kernel tree like the other modules in `src/`:

```sh
make -C "$KDIR" M="$PWD" modules
```

## Test

On the device, first unarmed:

```sh
insmod midas_nsfix.ko mnsf_activate=0
cat /sys/module/midas_nsfix/parameters/mnsf_probe_ok
cat /sys/module/midas_nsfix/parameters/mnsf_layout_valid
cat /sys/module/midas_nsfix/parameters/mnsf_driver
rmmod midas_nsfix
```

Then armed, with a container running under Droidspaces:

```sh
insmod midas_nsfix.ko
cat /sys/module/midas_nsfix/parameters/mnsf_hits
dmesg | grep -E 'midas|BUG|Oops|Unable to handle' | tail
```

If the crash reproduces with the module unloaded and not with it loaded, the
wrapper is doing its job. `mnsf_hits` should grow while a container process is
being ticked.

## Prior art

- [OnePlusOSS/android_kernel_modules_and_devicetree_oneplus_sm8750 PR #11](https://github.com/OnePlusOSS/android_kernel_modules_and_devicetree_oneplus_sm8750/pull/11):
  source-level fix (NULL guard + read under RCU).
- [mali_nsfix](../mali_nsfix/README.md): same delivery model for the Mali
  `find_get_pid()` bug, including the layout tripwire and dry-run convention.
