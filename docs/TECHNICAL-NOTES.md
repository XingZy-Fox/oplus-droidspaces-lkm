# Technical notes: namespaces, hooks and security

**English** | [简体中文](TECHNICAL-NOTES.zh-CN.md)

> Background for [section 8](../README.md#8-full-coverage) and
> [section 9](../README.md#9-security-notes) of the README: why the namespace
> and cgroup checks pass on `CONFIG_USER_NS=n` vendor kernels, and how the
> hooks can fail.

## 1. User namespaces (`CONFIG_USER_NS=n`)

`lkm4ctr` vendors a `user_namespace` implementation, and three separate fixes
are needed; any one alone yields a namespace that passes `droidspaces check`
but does not work:

1. **Publish `/proc/<pid>/ns/user`** (`src/native/lkm4ctr/glue/vendor_kernel_procfs.c`).
   Publishing the symlink is only half the job: `nsfs_evict()` dereferences
   `ns->ns.ops` unconditionally, and the kernel's static `init_user_ns` has no
   ops initializer when `CONFIG_USER_NS=n`. A patch that only adds the procfs
   entry crashes the kernel the first time that namespace is torn down. The
   patch installs `vns_userns_operations` on the init namespace first, the same
   way `kernel/pid_namespace.c` handles `init_pid_ns`.

2. **Fix mount namespace ownership** (`src/native/lkm4ctr/glue/vendor_kernel_syscalls.c`).
   Under `CONFIG_USER_NS=n`, `get_user_ns()` compiles to `return &init_user_ns`
   and ignores its argument. `copy_mnt_ns()` uses it to pin the new mount
   namespace's owner, so a namespace created from a child userns still belonged
   to init — and `may_mount()` then rejected every mount with EPERM.

3. **Fix `mount_capable()`** (same file). The same `get_user_ns()` bug makes
   `alloc_fs_context()` set `fc->user_ns = init`. tmpfs, proc and ramfs all
   carry `FS_USERNS_MOUNT`, so they take the `ns_capable(fc->user_ns, ...)`
   branch and fail. Bind mounts skip that check, which is why they started
   working after fix 2 while tmpfs still did not.

With all three, on a 6.1.157 vendor kernel: `unshare -Ur` maps root,
`uid_map`/`gid_map` accept ranges up to 65536, and tmpfs, proc and bind mounts
all succeed — on the host and inside a Droidspaces container.

> [!NOTE]
> `/proc/<pid>/ns/user` answers a name lookup, not a directory listing:
> `ls /proc/self/ns/` does not show it, but `stat`/`access` succeed. That is
> what Droidspaces probes.

## 2. NET_NS and CGROUP_NS

Two other namespaces had the opposite problem: the kernel supports them
natively and lkm4ctr was stubbing them out.

| Namespace | Before | After |
|---|---|---|
| `NET_NS` | `unshare -n` silently kept the caller's namespace; `--net=macvlan` failed with "could not create eth0" | real netns, `--net=macvlan` works |
| `CGROUP_NS` | `unshare -C` kept the caller's namespace | real cgroup namespace |

`copy_net_ns` was called with `flags & ~CLONE_NEWNET`, and
`vns_copy_cgroup_ns` ignored its flags entirely. Both were deliberate: the real
`copy_net_ns` path once corrupted the percpu_counters list. Both functions
start with `inc_ucount(user_ns)`, which walks `ns->ucounts` and edits a global
hashtable — accounting a vendored user_namespace does not take part in, which
is also what the `dec_rlimit_ucounts` underflow warnings in dmesg were. Passing
the real `init_user_ns` (what a `CONFIG_USER_NS=n` kernel substitutes at these
call sites) removes the vendored namespace from that code entirely, and the
native implementation then does the right thing.

## 3. cgroup limits

`--cpus` and `--pids-limit` are the two knobs that cannot be fixed by toggling
a config: with `CONFIG_CFS_BANDWIDTH=n` and `CONFIG_CGROUP_PIDS=n` the code
paths are deleted at compile time, so there is nothing to enable. The `cpu` and
`pids` components emulate the semantics instead.

Droidspaces also requires `/proc/sys/kernel/sched_cfs_bandwidth_slice_us` to
exist, and that sysctl is registered from `kernel/sched/fair.c` inside
`#ifdef CONFIG_CFS_BANDWIDTH`, so a kernel with the config off never creates
the file. The module registers a real table with `register_sysctl()` in the
same shape fair.c uses (0644, `proc_dointvec_minmax`, default 5000), so the path
is readable and writable rather than faked.

## 4. Security notes

- `mount_capable` is corrected only for filesystems carrying `FS_USERNS_MOUNT`.
  Filesystems the kernel deliberately keeps out of user namespaces still require
  global `CAP_SYS_ADMIN`, so a container root cannot mount them.
- The cgroup limit modules hold a reference on every cgroup they track, so a
  cgroup cannot be freed underneath them. Their `cgroup_rmdir` kprobe only marks
  an entry for reaping; the teardown runs on a workqueue where `synchronize_rcu()`
  is legal.
- `lkm4ctr` redirects kernel functions by rewriting their entry with an
  inline jump, not a kprobe trap. The displaced instructions run from a
  trampoline placed next to the target so a 4-byte `b` reaches it; the
  kprobe path remains only as a fallback when that allocation fails.
- The `droidspaces_core` devtmpfs component can rewrite `device_add`/`device_del`
  in kernel text. Its inline hook engine refuses a window that crosses a function
  boundary, refuses an instruction it cannot relocate, and clears the BTI guarded
  attribute only on the pages holding resumption points, restoring it on unload.
  Device nodes it creates default to `0600` owned by root when the driver sets no
  mode. The merged module defaults to `devtmpfs_probe=2` (no hooks), and
  `service.sh` still passes that value explicitly.
- Module parameters are all `0444`; nothing is runtime-writable.
- The `droidspaces_core` pids-component kprobe handlers run in atomic context, so
  they must never sleep. v0.1.27 removed the last sleeping call
  (`kernfs_find_and_get()` on the subtree-control path); the memory-enabled
  check now uses an atomic observation table guarded by `spin_lock_irqsave`. If
  an older build panics with `BUG: scheduling while atomic ... ctl_subtree_pre
  [droidspaces_core]`, upgrade.
- `mali_nsfix` validates `struct module` before arming anything (a shifted layout
  would misattribute callers and silently redirect unrelated `find_get_pid`
  calls) and resolves no symbols at runtime; a failed check refuses to load.
