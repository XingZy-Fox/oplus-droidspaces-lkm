# Troubleshooting

[Back to README](../README.md)

## 1. `insmod: unknown symbol in module, or unknown parameter`

This message is the kernel's catch-all for unrelated problems. The module log
separates them.

**1. Wrong KMI.** `service.sh` checks `vermagic` before every insmod and refuses
with a message naming both versions:

```
[FAIL] droidspaces_core: droidspaces_core-android14-6.1.ko vermagic (6.1.166-dirty) does not match kernel 5.10.269-..., skipped
```

Reinstall the build for your kernel (see [section 4](../README.md#4-supported-kernels)) and
make sure the manager is not holding an old copy.

**2. A symbol the kernel does not export.** A vendor kernel of the same version
can trim exports the generic one has. The log quotes the kernel's own line:

```
[FAIL] droidspaces_core: insmod: failed to load ...: unknown symbol in module
             [  12.345] droidspaces_core: Unknown symbol some_helper (err -2)
```

Report that symbol name in an issue.

**3. `unknown parameter`** means a `param=value` was passed that the module does
not declare. `service.sh` filters parameters against the `.ko` and logs what it
dropped:

```
[WARN] droidspaces_core does not support parameter foo, ignored
```

## 2. Nothing loads at all

Run the Action button in the module page: it prints the kernel, the resolved
KMI, the module list and a capability check. Also check the boot guard: if three
consecutive boots never reach `boot-completed.sh`, the module disables itself
and writes the reason to `/data/adb/droidspaces_lkm.log` and
`/data/adb/droidspaces_lkm.d/`.

## 3. Display route problems

**A. Self-composited desktop shows `no usable DRM render device` (or a black
screen).** The compositor opens `/dev/dri/renderD128`, which Mali does not
provide. Set the route to `desktop5` and reboot.

**B. Anland 6.x session fails with `Failed to get pid pointer` /
`eglInitialize()` returning `0x3001`.** Set the route to `anland6` so
`mali_nsfix` is armed, then reboot; confirm with `action.sh doctor`.

> [!CAUTION]
> The two routes are mutually exclusive on purpose; do not install the 5.x host
> set and the 6.x host set at the same time.

## 4. `BUG: scheduling while atomic` in `droidspaces_core`

Fixed in v0.1.27 (see [section 6](../README.md#6-security-notes)). Older builds could panic
when systemd wrote `cgroup.subtree_control` during container startup; upgrade to
v0.1.27+. Builds from before the merge logged the module name as `droid_lkm_cg`.

## 5. Docker fails to start: `failed to create NAT chain DOCKER`

```
failed to start daemon: Error initializing network controller: ...
failed to create NAT chain DOCKER: iptables failed: ... (nf_tables):
Could not fetch rule set generation id: Invalid argument
```

**Cause: two compile-time kernel options, neither of which a module can
supply.** Every GKI kernel ships `CONFIG_IP_NF_IPTABLES=y`,
`CONFIG_NETFILTER_XTABLES_COMPAT=y` and `CONFIG_IP_NF_NAT=y`, but **no
`CONFIG_NF_TABLES`** (and no `CONFIG_BRIDGE_NETFILTER`), so `iptables-nft` and
Docker's default bridge NAT have no netfilter ABI to use. The Action button
reports both from `/proc/config.gz`.

**Fix A — host networking (the only route that works on GKI):**

```sh
# on the host
sudo dockerd --config-file="$PREFIX/etc/docker/daemon.json" --bridge=none --experimental
# in the container
sudo docker run --network=host --rm -it docker.io/library/alpine:latest /bin/sh
```

**Fix B — legacy iptables (the daemon starts, the bridge keeps no NAT):**

```sh
update-alternatives --set iptables  /usr/sbin/iptables-legacy
update-alternatives --set ip6tables /usr/sbin/ip6tables-legacy
```

Or start the daemon with `--iptables=false`.

> [!NOTE]
> A green `droidspaces check` does not mean Docker works: the check proves the
> kernel facilities are present, not that every consumer of them works.

## 6. `/proc/<pid>/ns` lacks `pid`/`user`/`ipc` in listings and `NSpid` is absent

On kernels built with `CONFIG_PID_NS=n` (or `CONFIG_USER_NS=n` /
`CONFIG_IPC_NS=n`), procfs compiles those entries out of its `ns_entries[]`
table, and `fs/proc/array.c` guards the `NSpid:`/`NStgid:` lines with
`#ifdef CONFIG_PID_NS`. `droidspaces_core` publishes real namespace objects and
makes the missing symlinks resolvable by name (`stat /proc/<pid>/ns/pid` works,
and sandboxes start), but it cannot add them to directory listings or restore
`NSpid` without patching the kernel image. Container tooling must look the
paths up instead of relying on readdir or `NSpid`.
