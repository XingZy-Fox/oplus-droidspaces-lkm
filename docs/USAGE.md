# Usage: display route, Linux desktop, cgroup limits

[Back to README](../README.md)

## 1. Display route

`module/route` picks the rendering path on Mali, three values:

| route | Meaning | Mali behaviour |
|---|---|---|
| `auto` (default) | Current behaviour | Loads `mali_nsfix`; loads `vkms` only when `enable_vkms` exists |
| `anland6` | Anland 6.x / waylandbridge | Loads `mali_nsfix`; **never loads vkms** |
| `desktop5` | Self-composited desktops (Anland 5.x route) | **Loads vkms**; does not load `mali_nsfix` |

On non-MTK devices the installer always sets `auto` (the route only matters on
Mali). Change it with `action.sh route auto|anland6|desktop5`, or write the value
to `/data/adb/modules/droidspaces_lkm/route`; it takes effect after reboot.
`action.sh doctor` prints the current route, loaded modules, `/dev/mali0`,
`mali_kbase`, `nshf_*`, the render node and recent logs.

---

## 2. Running a Linux desktop (Anland 6.x)

This project only makes containers *work*. To see Linux windows on the phone you
need **Anland 6.x**. On Mali that chain goes through libhybris + `/dev/mali0`,
and the host-side `mali_nsfix` is its prerequisite; **`vkms` is not needed**
(it is for the 5.x / self-composited desktop images, see
[section 1](#1-display-route)).

```
droidspaces-lkm (this project)
  └─ mali_nsfix.ko → GPU contexts in-container via /dev/mali0
Droidspaces-anland6-rootfs (image)
  └─ anlandx session in the container (wayland link + rootless Xwayland + mini-wm)
Anland 6.x host trio
  ├─ anland-awl module (waylandbridge daemon)
  ├─ com.anlandnext (display side, one Activity per window)
  └─ com.anland.shell (launcher)
```

> [!IMPORTANT]
> **Use the fork, not upstream 6.2.** Upstream has input defects (soft-keyboard
> text never reaches apps, windows never appear, X11 apps cannot read the
> clipboard, reinstall breaks the socket path). Current releases:
> [`misaka5202/anland`](https://github.com/misaka5202/anland/releases/latest) and
> [`misaka5202/anland-shell`](https://github.com/misaka5202/anland-shell/releases/latest).

The setup and verify scripts in
[Droidspaces-anland6-rootfs](https://github.com/misaka5202/Droidspaces-anland6-rootfs)
wire the host side (module, APKs, bind mount, daemon config) and then check the
host, container and app layers in turn. On Mali, also confirm `mali_nsfix` is
loaded and armed — without it `eglInitialize()` inside the container returns
`0x3001`; use `action.sh doctor` or dry-run mode.

Full host-side steps, failure table and troubleshooting:
[Desktop and Anland](https://github.com/misaka5202/Droidspaces-anland6-rootfs/blob/main/docs/en/desktop-and-anland.md).

> [!CAUTION]
> **Do not install the Anland 5.x set** (`virtual-drm-daemon.zip` /
> `app-debug.apk` / the `/run/display.sock` bind mount). 5.x exchanges frames
> over a private display protocol with its own compositors; on Mali that route
> needs `vkms` for a render node. 6.x makes Wayland itself the protocol. Both
> routes at once break each other.

---

## 3. cgroup limits

`--cpus` and `--pids-limit` cannot be fixed by toggling a config: with
`CONFIG_CFS_BANDWIDTH=n` and `CONFIG_CGROUP_PIDS=n` the code paths are deleted at
compile time. The `cpu` and `pids` components ship inside `droidspaces_core.ko`
and emulate the semantics instead. To test them in isolation, load the module
with the other components blacklisted:

```sh
insmod droidspaces_core-<kmi>.ko devtmpfs_probe=2 component_blacklist=devtmpfs,ip6nat,uart_guard
```

Then start the container with the limits you want:

```sh
droidspaces --name=box --rootfs=<rootfs> \
    --memory=512M --cpus=0.5 --pids-limit=64 start
```

`--memory` is required for the other two to land: the emulated `pids.max` and
`cpu.max` hang off the memory controller, and Droidspaces only enables memory
when a memory limit is configured. Verify inside the container cgroup:

```sh
CG=/sys/fs/cgroup/droidspaces/<name>
cat $CG/pids.max          # 64
cat $CG/cpu.max           # 50000
cat $CG/pids.stats        # refused=N, layout=1
```

**Controlling the hooks.** The `pids` / `cpu` components hook
`cgroup_can_fork` / `cgroup_post_fork` / `cgroup_exit` on the inline route first
and fall back to kprobe when inline cannot be installed (`route=0`, the
default). `route=1` forces inline and `route=2` forces kprobe, so a device can be
compared and rolled back without recompiling.

Details, guarantees and limitations: [src/cgroup_limits/README.md](../src/cgroup_limits/README.md).
