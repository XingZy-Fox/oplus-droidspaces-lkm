# Development: build, layout and tests

**English** | [简体中文](DEVELOPMENT.zh-CN.md)

> Contributor reference moved out of the README: CI workflows, the module and
> source tree layout, and the test suites.

## 1. Build workflows

Three workflows, deliberately separate:

| Workflow | Trigger | Publishes? |
|---|---|---|
| [`ci.yml`](../.github/workflows/ci.yml) | push to `oplus-fix-midas`, pull request, manual | No — artifacts only. Builds **one** KMI by default (`android14-6.1`); pass `full_matrix: true` or `kmis` for more |
| [`release.yml`](../.github/workflows/release.yml) | tag `vX.Y.Z`, manual with a tag | Yes — **pre-release only**; uploads the combined module zip and the source snapshot |
| [`qemu.yml`](../.github/workflows/qemu.yml) | manual | No — builds the `kmi` matrix, boots each KMI under QEMU, runs the functional `tests/vm` suite, uploads console logs and per-KMI VM logs |

All three call the reusable [`build.yml`](../.github/workflows/build.yml), which
only compiles and packages. Keeping publishing out of CI means a green check can
never put a broken artifact in front of users, and a release always corresponds
to a tag somebody chose. `qemu.yml` takes `kmi` (one KMI or a comma-separated
list; empty = all seven) and `module_params` (passed to `droidspaces_core`).

To cut a preview:

```sh
git tag vX.Y.Z
git push origin vX.Y.Z
```

To try a CI build without tagging, download the `ko-*` artifacts from the run.
Release assets are the combined `droidspaces-lkm-arm64-<tag>.zip` and
`source-<tag>.tar.gz`.

## 2. Module layout

The installable module follows the KernelSU module guide — no `META-INF`, no
`system/` overlay (nothing here modifies `/system`):

```
module/
├── module.prop        metadata; version is what the updater compares
├── route              display route: auto | anland6 | desktop5 (written at install)
├── customize.sh       install-time: arch/KMI checks, keeps only the device KMI
├── service.sh         late_start: insmod the per-KMI .ko files by route + ko_switch
├── post-fs-data.sh    boot-loop guard + crash-only pstore capture
├── boot-completed.sh  clears the boot counter only after a real successful boot
├── uninstall.sh       cleans up; deliberately does not rmmod
├── action.sh          Action button; `route` and `doctor` subcommands
├── i18n.sh            install/action/service strings
├── kmi.sh             one KMI detection routine, shared by customize.sh and service.sh
├── ko.sh              vermagic read + in-place rewrite, shared by customize.sh and service.sh
└── ko/                per-KMI .ko + symcheck-*.txt
```

Release zips additionally carry `validation.json` (SHA-256/size/vermagic of every
`.ko`, the source-tree fingerprint and the commit that produced them), so a
package can be checked against the build without reading git. Scripts take their
own directory with `MODDIR=${0%/*}` rather than hardcoding
`/data/adb/modules/<id>`, so the module survives being installed elsewhere.

## 3. Source layout

All kernel sources live under `src/`, one directory per subsystem; the
Makefiles and `scripts/build_modules.sh` point at them directly:

```
src/
├── abi/            ds_abi: BTF reader + the per-KMI fallback table
├── hk/             hook engine: kprobe and inline backends (ours, adapted from HooKern)
├── core/           droidspaces_core entry + component framework
├── cgroup_limits/  pids + cpu + uart_guard components
├── devtmpfs/       the devtmpfs component
├── ip6nat/         the ip6nat component (IPv6 NAT)
├── mali_nsfix/     Mali namespace fix
├── midas_nsfix/    OnePlus oplus_bsp_midas namespace fix
├── health/         on-device checks
├── kprobe_probe/   symbol-resolution probe module
├── abi_probe/      ABI offset probe module
├── native/         kernel-derived sources we maintain and trim (see native/README.md)
│   ├── lkm4ctr/    namespace/IPC/mqueue/overlayfs sources (merged into core)
│   ├── userns/     PID/IPC namespace ports
│   ├── netfilter/  shared netfilter helpers
│   ├── devtmpfs_port/  ported devtmpfs source
│   └── compat/     version shims
└── gki-target.h    the target header
```

`droidspaces_core` is one module built from `src/core/`, `src/native/lkm4ctr/`,
`src/cgroup_limits/`, `src/devtmpfs/`, `src/ip6nat/`, the kernel tree's
`drivers/net/macvlan.c` and `src/hk/` with `-DDROID_COMPONENT_BUILD`: every
component (`lkm4ctr`, `pids`, `cpu`, `uart_guard`, `devtmpfs`, `ip6nat`,
`macvlan`) exposes an init/exit pair that `core_main.c` registers, and the
`component_blacklist` parameter skips one at load time
(`insmod droidspaces_core.ko component_blacklist=pids`). A component that fails
to start is skipped; the module stays up while at least one succeeded.

`ds_abi` (in `src/abi/`) resolves struct layouts from BTF at load time and
falls back to the per-KMI table in `src/abi/fallback.c` — see
[KMI coverage](KMI-COVERAGE.md).

## 4. Tests

| Path | What it covers | How it runs |
|---|---|---|
| `tests/abi/test_check.py` | ABI constraint failures on synthetic BTF | `scripts/ci_static_check.sh` (when `cc` exists) |
| `tests/module/test_ko.py` | `module/ko.sh` vermagic read/rewrite | `python3 tests/module/test_ko.py` |
| `tests/vm/` | functional QEMU tests: namespaces, IPC, mqueue, pid lifetimes, devtmpfs, userns | `qemu.yml`'s `vm-tests` job, or `sh tests/vm/run.sh` with `DS_VM_KERNEL` / `DS_VM_MODULE` |
| `tests/device/` | on-device user namespace checks | manual, on a matching device |
