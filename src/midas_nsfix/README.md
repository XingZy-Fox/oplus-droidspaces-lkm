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

A kprobe on `find_task_by_vpid()`. When the return address lies inside a module
whose name starts with `oplus_bsp_midas`, the call is redirected to a
replacement that returns `current->group_leader`:

```c
return current->group_leader;
```

The cpufreq accounting hook runs for the task the local CPU's tick accounts -
`current` - and the vendor passes `task_tgid_nr(p)`. That tgid denotes the group
leader of `current`, which is exactly the task the module would have found on
the host. Redirecting unconditionally for midas callers therefore needs no
namespace test: it is a no-op for Android and the fix for containers. The
returned pointer is referenced by the running task and cannot be NULL, so the
vendor's dereference no longer depends on a pid lookup succeeding or on the
RCU window it closes before reading `task->comm`.

No symbol from the vendor module is referenced; only its module name. Function
renames inside the vendor module (an OTA) do not break the redirect. No new
kernel symbol is imported either: `current` and `group_leader` are part of the
scheduler state the module already uses.

Caller attribution uses `within_module()`, a `static inline` in `module.h` that
resolves `struct module` layout at compile time. `mnsf_layout_ok()` checks the
layout against two addresses in this module and a plausible text size before
arming; if the check fails the module refuses to load instead of risking
misattributed callers. See [Risks and limits](#risks-and-limits).

## Dry run (first-install preflight)

`mnsf_activate=0` loads the module **without arming anything**:

```sh
insmod midas_nsfix.ko mnsf_activate=0
```

It still validates `struct module`, proves the hook point exists by
registering and immediately unregistering a kprobe on `find_task_by_vpid()`,
resolves `oplus_bsp_midas` if it is present, and exports what it found. Nothing
is redirected, so this is the safe way to answer "would this work here?" on an
unverified device. The module stays resident and removable.

State is readable without unloading:

```sh
P=/sys/module/midas_nsfix/parameters
cat $P/mnsf_active       # 1 = kprobe armed, 0 = dry-run / not armed
cat $P/mnsf_probe_ok     # 1 = find_task_by_vpid probe registration succeeded
cat $P/mnsf_layout_valid # 1 = struct module layout self-check passed
cat $P/mnsf_driver       # bound module name, "(none)" if not loaded yet
cat $P/mnsf_hits         # redirected calls since load (approximate)
cat $P/midas_prefix      # caller module-name prefix (default oplus_bsp_midas)
cat $P/mnsf_resolve_left # lazy driver lookups left (0 = gave up)
```

The module package wires this up: `touch <module dir>/midas_nsfix_dryrun`
before boot loads `mnsf_activate=0`; `action.sh doctor` prints the same state
plus a machine-readable `mnsf_status ...` line. Default
(`mnsf_activate=1`) is unchanged behaviour.

## Why not rebuild `oplus_bsp_midas.ko`

That path needs the vendor module source, symbol CRC matching against the
running kernel, and either replacing the module in `vendor_dlkm` or
`rmmod`-ing a vendor module the running system may be using. A kprobe needs
none of that and survives an OTA. The source-level fix is the right long-term
answer: [OnePlusOSS/android_kernel_modules_and_devicetree_oneplus_sm8750
PR #11](https://github.com/OnePlusOSS/android_kernel_modules_and_devicetree_oneplus_sm8750/pull/11)
guards the returned task and moves the `task->comm` copy under the same
`rcu_read_lock()`. This module applies the null-deref protection to already
built vendor modules.

## Why not disable the vendor hook

Skipping `midas_record_task_times()` entirely (or returning early when the
current task is in a non-initial namespace) would also stop the panic, but:

- the hook is called from the accounting hot path, so a probe on it would trap
  on every tick/accounting event rather than only on pid lookups;
- it would silently drop the vendor's stats for every container process.

Redirecting `find_task_by_vpid()` keeps the accounting behaviour and only pays
for the rarer pid lookups. Redirected calls are counted in `mnsf_hits`, so the
added kprobe activity can be compared with `find_task_by_vpid` traffic on the
device.

## Risks and limits

### `struct module` layout mismatch

`within_module()` is a static inline reading `struct module` layout fields. The
module is built against the DDK headers while the device runs the vendor's
build; vendor additions (for example `CONFIG_MODULE_SCMVERSION=y` on some
devices) can shift those offsets.

Wrong offsets mean wrong caller classification. A false negative just leaves
the redirect off (the crash remains). A false positive is dangerous: an
unrelated `find_task_by_vpid(nr)` gets `current->group_leader` instead of the
task the caller asked for, so `kill`, `waitid`, `pidfd_open` and similar calls
act on the wrong task. `mnsf_layout_ok()` guards this before the probe is
armed. It cannot prove the layout is byte-exact - a partially shifted struct
could still pass - so it is a tripwire, not a proof. It is recorded in
`mnsf_layout_valid`.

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

### CONFIG_KPROBES not set

`register_kprobe` would not exist and the module fails to load with
`Unknown symbol register_kprobe`. That one is at least visible.

### Vendor call sites that look up another task

The redirect assumes midas queries the tgid of the task the hook accounted,
which is what both inspected implementations (`v1_gki` and `v2`) do. The GKI
configuration keeps tick-based accounting (`CONFIG_VIRT_CPU_ACCOUNTING_GEN` is
not set), so the accounting task is `current`; on a vendor kernel that enabled
full vtime accounting, a context-switch flush of the previous task could call
the hook with `p != current`, in which case the redirect would record current's
name instead of that task's (still no crash). A future vendor release that
calls `find_task_by_vpid()` for some other pid would receive `current`'s group
leader rather than that task. Keep the module's `midas_prefix` narrow and
re-read the README after an OTA that changes `oplus_bsp_midas`.

### The vendor's unlocked `task->comm` read remains

The source-level fix also moves the `strncpy()` under `rcu_read_lock()`; the
vendor code releases RCU before using the returned task. This module cannot fix
that ordering from outside. With this redirect the pointer is the live group
leader (referenced by the accounting task), not an RCU lookup result, so the
redirected path does not rely on the lookup surviving `rcu_read_unlock()`; the
vendor's lock ordering is still wrong in principle and the source-level fix is
the clean long-term answer.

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
redirect is doing its job. `mnsf_hits` should grow as the container creates new
processes.

## Prior art

- [OnePlusOSS/android_kernel_modules_and_devicetree_oneplus_sm8750 PR #11](https://github.com/OnePlusOSS/android_kernel_modules_and_devicetree_oneplus_sm8750/pull/11):
  source-level fix (NULL guard + read under RCU).
- [mali_nsfix](../mali_nsfix/README.md): same delivery model for the Mali
  `find_get_pid()` bug, including the layout tripwire and dry-run convention.
