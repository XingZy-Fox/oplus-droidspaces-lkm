## v0.1.30 - 2026-12-21

### 新增

- `hk_kprobe_lookup()`：第三条解析路径，用一次性 kprobe 借内核自己的符号表解析；
  `hk_resolve()` 在消费者解析器和 kallsyms 遍历都失败时使用它。
- `hk_resolve_data()`：通过 kprobe 解析数据符号（或函数引用的数据地址），
  内核拒绝 kprobe 时回退到指令解码。
- `scripts/symcheck.allow`：所有模块的未定义内核符号都要对照这份白名单，未登记的
  符号直接让构建失败。
- `.github/workflows/qemu.yml`：编一个 KMI 的模块，用 DDK 的 `vmlinux` 取出可启动的
  `Image`，在 QEMU 里带着 initramfs 启动并逐个加载模块，同时报告哪些钩子目标
  能挂 kprobe（`kprobe-coverage.txt`）。只跑测试，从不发布。
- `module/kmi.sh`：`customize.sh` 与 `service.sh` 共用的一份 KMI 推导逻辑。
- `module/ko.sh`：读取 `.ko` 的完整 vermagic，并把 release 原地等长改写成本机内核的，
  一个二进制可服务多个 KMI；目标串放不进固定的 `.modinfo` 字段时拒绝改写，保留打包值。
- `src/abi/`：`ds_abi`，BTF 优先的结构布局解析器，带每 KMI 的兜底表。没有 BTF 且表
  不完整时拒绝启用而不是猜偏移；加载摘要行是
  `ABI ... btf=present|absent types=N match=N mismatch=N fallback=<kmi> missing=N`，
  判据是 `mismatch=0`。
- `src/abi_probe/`：打印 `ABI-OFFSET` 的 ABI 探测模块，新 KMI 的兜底表由
  `scripts/abi/make-fallback.py` 从一次可信运行生成。
- `src/cgrouplimits/component.{c,h}`：组件框架。`component_blacklist`（逗号分隔）
  在加载时跳过组件，组件启动失败只跳过、不致命，只要还有一个组件运行模块就保持加载。
- `src/core/`：`droidspaces_core.ko`，由 `src/core/`、`src/cgrouplimits/`、
  `src/devtmpfs_lkm/`、`src/net_ip6nat/` 以 `-DDROID_COMPONENT_BUILD` 合并构建。
  它把 `lkm4ctr`、`pids`、`cpu`、`uart_guard`、`devtmpfs`、`ip6nat` 与
  `macvlan`（从内核树复制、由 `scripts/patch_macvlan.py` 改写）作为可独立降级的
  组件，共用一份在 `core_main.c` 初始化的 `hk` 引擎。`vkms`、`mali_nsfix`
  仍为独立模块（P7 第 3 步）。
- `qemu.yml` 增加 ABI 摘要行、kprobe 数据解析（`KPROBE-DATA`）和指令解码回退的校验。

### 修复

- `module/post-fs-data.sh`：只有带 panic 标记的 pstore 记录才保存。厂商内核在普通
  重启时也会把 console 写进 ramoops，之前每次开机都会误报「上次启动是内核崩溃退出」
  并多存一份 262 KB 文件；现在按内容去重，只保留 `panic-latest.txt` /
  `panic-prev.txt`。
- `module/service.sh`：卡死快照在取 dmesg 尾部前过滤厂商 watchdog 刷屏
  （`[wdk-c]`、`wdt_dump_cntcv`）。
- `src/hk/hk_kprobe.c`：直接调用 `register_kprobe()` / `unregister_kprobe()`，
  不再通过 `__symbol_get()` 解析。高通 6.1.138 等厂商内核不导出
  `__symbol_get` / `__symbol_put`，导致 `droidspaces_core` 加载时报
  `Unknown symbol __symbol_get`。
- `src/native/lkm4ctr/`：`unshare(CLONE_NEWUSER)` 与带 `CLONE_NEWUSER` 的
  clone 现在会把任务的 `RLIMIT_NPROC` 计数转移到新 vendored user namespace
  对应的 ucounts 上。之前随后的 exec 会把凭证指到一个计数为 0 的表项，
  进程回收时 `dec_rlimit_ucounts` 下溢，内核在 `kernel/ucount.c` 报警。
- `src/native/lkm4ctr/glue/vendor_kernel_procfs.c`：对模块加载前已创建的
  `/proc/<pid>/ns` inode（如 `/proc/1/ns`）恢复对应任务，使容器状态检查在没有
  `CONFIG_PID_NS` 的内核上也能解析 `/proc/1/ns/pid`。移植自 PR #12（作者
  TwinbornPlate75）。

### 变更

- 安装器把 `ko/` 裁剪到设备对应的 KMI，全 KMI 包安装后只留一份。
- 只发一个包：`vkms`、`mali_nsfix` 都在主全 KMI zip 里，安装器在非 Mali 平台跳过
  `vkms`（Mali 平台仍可用 `enable_vkms` 启用）。release 只发布这个包和 GPL 源码快照，
  每模块的 zip 只留在 Actions artifact。
- `service.sh` 与 `customize.sh` 在加载前先改写 vermagic。
- 安装器按本机 KMI 把候选放进 `lkm/`，直接用 `droidspaces_core-<kmi>.ko` 依次试
  `ksud insmod` → `lkm/lkmloader` → `insmod`；失败只提示，不阻断安装，开机由
  `service.sh` 重试。
- `service.sh` 带 `devtmpfs_probe=2` 加载 `droidspaces_core`，并把旧的
  `devtmpfs_lkm` / `ip6table_nat` / `droid_lkm_cg` / `macvlan` 开关键、
  `lkm4ctr=0` 与 `disable_pids` / `disable_cpu` / `disable_uart_guard` 文件映射到
  `component_blacklist`。QEMU 必需模块集是 `droidspaces_core`。
- 所有内核源码都在 `src/` 下（`hk`、`cgrouplimits`、`net_ip6nat`、`devtmpfs_lkm`、
  `abi` 等）；`scripts/build_modules.sh` 与模块 Makefile 直接指向那里。
- 打包增加体积门槛：单个 KMI 的压缩包 ≤ 2 MB，合并包 ≤ 15 MB。
- **只出一个全 KMI 模块包，并去掉调试信息。** 每个 `.ko` 构建后都跑
  `llvm-strip -g`，保留 `.symtab` 以便 `nm -u` / `readelf` 审计
  （`LKM_KEEP_DBG=1` 会另存 `.ko.debug`）。合并包
  `droidspaces-lkm-arm64-v0.1.30.zip` 从数十 MB 降到约 1 MB
  （`devtmpfs_lkm.ko`：1,294,032 B → 186,536 B），因此取消按 KMI 拆分的单包：
  一个 zip 内含全部 KMI，开机由 `service.sh` 按 `osrelease` 选择。
  CI 新增体积门禁：任一 `.ko` 超过 4 MiB 即判失败，说明 strip 没有执行。

### 移除

- `lkm4ctr-lite` 与 `VNS_LITE` 构建变体。它只在 `droidspaces_core` 整体加载失败时
  才尝试，而组件框架本来就会让单个组件降级，且 QEMU 从未测试过它。去掉后全 KMI
  主包约 3.1 MiB。
- KernelSU WebUI（`module/webroot/`，含 19 个 locale）及其显示路线页与页签。
  配置改为直接编辑模块目录里的文件（`ko_switch`、`component_blacklist`、`route`、
  `enable_vkms` 等）；路线仍可在安装时（音量键）、`module/route` 或
  `action.sh route` 选择，`action.sh` 继续作为诊断入口。
- `extra/kallrecon/`（由 `src/hk` 取代）、无人引用的 `src/port*` 目录树、
  `scripts/gen_makefile.sh` 与 `scripts/phase7_eval.py`。
- `prebuilt/devtmpfs_lkm.ko`：最后一份签入的 `.ko`，现在所有模块都由构建产生。
- 独立的 `uart_guard`、`macvlan`、`lkm4ctr`、`devtmpfs_lkm`、`ip6table_nat`、
  `droid_lkm_cg` 模块与 Makefile：源码现在都是 `droidspaces_core` 的组件
  （`droid_lkm_cg` 之前已合并 `pids`、`cpu`、`uart_guard`）。旧开关键映射到
  `component_blacklist`，对应 `src/` 目录保留为组件源码。

### 文档

- 英文文档统一为 `*.md`，中文文档统一为 `*.zh-CN.md`，配对文件标题结构一致，
  并在开头带语言切换。
- `docs/KMI-COVERAGE.md` 现在描述每 KMI 单二进制加兜底表的模型，两份 README 都新增了
  `12.2 Source layout` 一节。
- Workflow：统一格式与中英对照注释，行为不变。

### 重构记录（2026-12-19）

- issue 里反复出现的类型：内核缺导出（#2/#3/#4）、KMI 代际装错（#1）、运行期解析
  指针的 CFI 间接调用、proc visibility（#11）、网络栈差异（#8）。
- 最终拓扑是 3 个模块：`droidspaces_core`（lkm4ctr、devtmpfs、ip6nat、macvlan、
  pids/cpu、uart_guard）、`vkms`、`mali_nsfix`。core 内部组件化取代继续拆分。
- `.ko` 是整体加载的，所以「至少可用」只对缺符号成立：所有非 GKI 符号都要运行期
  解析，且组件 init 互不阻断。任何拓扑都挡不住 panic。
- 跨 KMI 的 QEMU 暴露了运行期解析调用的 CFI 失败（`vfs_kern_mount`、
  `register_filesystem`、`kallsyms_lookup_name`），这类调用必须标 `__nocfi`。
- 运行期符号解析有三条路径：kallsyms 遍历、安装期 `/proc/kallsyms` 地址、
  对目标符号下一次一次性 kprobe。
- QEMU 在全部 7 个 KMI 上启动验证：必需模块全部加载，钩子目标解析或干净降级，
  `ABI-SUMMARY` 每项 `mismatch=0`。

---

## 0.1.30 - 2026-12-21

### Added

- `hk_kprobe_lookup()`: a third resolution path that asks the kernel's own
  table walker through a throw-away kprobe, used by `hk_resolve()` when the
  consumer's resolver and the kallsyms walk both fail.
- `hk_resolve_data()`: resolves a data symbol - or a function's data reference -
  through a kprobe, with an instruction-decoding fallback for kernels that
  refuse the kprobe.
- `scripts/symcheck.allow`: the undefined kernel symbols of every module are
  checked against this allowlist, and an unlisted symbol fails the build.
- `.github/workflows/qemu.yml`: builds the modules for one KMI, derives a
  bootable `Image` from the DDK `vmlinux` and boots it under QEMU with the
  modules in the initramfs; it also reports which hook targets a kprobe can
  attach to (`kprobe-coverage.txt`). CI-only, never publishes.
- `module/kmi.sh`: one shared KMI detection routine used by `customize.sh`
  and `service.sh` alike.
- `module/ko.sh`: reads a `.ko`'s full vermagic and rewrites its release in
  place to the running kernel's, so one binary can serve several KMIs. A
  target string that does not fit the fixed `.modinfo` field is refused and
  the packaged value is kept.
- `src/abi/`: `ds_abi`, a BTF-first structure-layout resolver with a per-KMI
  fallback table. When BTF is unavailable an incomplete table refuses
  activation instead of guessing an offset; the load summary line is
  `ABI ... btf=present|absent types=N match=N mismatch=N fallback=<kmi> missing=N`
  and `mismatch=0` is the criterion.
- `src/abi_probe/`: the ABI probe module that prints `ABI-OFFSET` lines, so a
  new KMI's fallback table is generated by `scripts/abi/make-fallback.py` from
  a verified run.
- `src/cgrouplimits/component.{c,h}`: the component framework.
  `component_blacklist` (comma-separated names) skips a component at load
  time, a component that fails to start is skipped rather than fatal, and the
  module stays up while at least one component runs.
- `src/core/`: `droidspaces_core.ko`, one module built from `src/core/`,
  `src/cgrouplimits/`, `src/devtmpfs_lkm/` and `src/net_ip6nat/` with
  `-DDROID_COMPONENT_BUILD`. It carries `lkm4ctr`, `pids`, `cpu`,
  `uart_guard`, `devtmpfs`, `ip6nat` and `macvlan` (copied from the kernel
  tree and rewritten by `scripts/patch_macvlan.py`) as independently
  degrading components; the shared `hk` engine is initialized once in
  `core_main.c`. `vkms` and `mali_nsfix` remain separate modules (P7 step 3).
- `qemu.yml` gates for the ABI summary line, the kprobe data resolution
  (`KPROBE-DATA`) and the instruction-decoding fallback.

### Fixed

- `module/post-fs-data.sh`: a pstore record is only saved when it carries a
  panic marker. Vendor kernels write the console into ramoops on normal
  reboots too, so every boot used to produce a fake "previous boot crashed"
  report plus another 262 KB copy; the copies now rotate as
  `panic-latest.txt` / `panic-prev.txt` and unchanged content is dropped.
- `module/service.sh`: the hang snapshot filters vendor watchdog spam
  (`[wdk-c]`, `wdt_dump_cntcv`) before taking the dmesg tail.
- `src/hk/hk_kprobe.c`: call `register_kprobe()` / `unregister_kprobe()`
  directly instead of resolving them through `__symbol_get()`. Vendor kernels
  such as Qualcomm 6.1.138 do not export `__symbol_get` / `__symbol_put`, so
  `droidspaces_core` failed to load on them with `Unknown symbol __symbol_get`.
- `src/native/lkm4ctr/`: `unshare(CLONE_NEWUSER)` and clone with
  `CLONE_NEWUSER` now move the task's `RLIMIT_NPROC` charge onto the ucounts of
  the new vendored user namespace. A later exec used to repoint the
  credentials at a zero-count entry, so `release_task()` underflowed it and
  the kernel warned at `kernel/ucount.c` `dec_rlimit_ucounts`.
- `src/native/lkm4ctr/glue/vendor_kernel_procfs.c`: recover a `/proc/<pid>/ns`
  directory's task for inodes created before the module loaded (e.g.
  `/proc/1/ns`), so the container-status check can resolve `/proc/1/ns/pid` on
  kernels without `CONFIG_PID_NS`. Ported from PR #12 by TwinbornPlate75.

### Changed

- The installer prunes `ko/` to the device KMI, so an all-KMI package leaves
  only one set installed.
- One package: `vkms` and `mali_nsfix` ship in the main all-KMI zip, and the
  installer skips `vkms` on non-Mali platforms (Mali users can still enable it
  with `enable_vkms`). A release publishes only that package plus the GPL
  source snapshot; the per-module zips stay in the Actions artifact.
- `service.sh` and `customize.sh` rewrite vermagic right before loading.
- The installer stages this device's KMI candidates into `lkm/`, tries
  `droidspaces_core-<kmi>.ko` directly through `ksud insmod`, then
  `lkm/lkmloader`, then `insmod`. A failure is reported but never fatal:
  `service.sh` retries at boot.
- `service.sh` loads `droidspaces_core` with `devtmpfs_probe=2` and maps the
  legacy `devtmpfs_lkm` / `ip6table_nat` / `droid_lkm_cg` / `macvlan` switch
  keys, `lkm4ctr=0` and the `disable_pids` / `disable_cpu` /
  `disable_uart_guard` files onto `component_blacklist`. QEMU's required
  module set is `droidspaces_core`.
- All kernel sources live under `src/` (`hk`, `cgrouplimits`, `net_ip6nat`,
  `devtmpfs_lkm`, `abi`, ...); `scripts/build_modules.sh` and the module
  Makefiles point there.
- Packaging enforces the size gates: one KMI's compressed set ≤ 2 MB and the
  combined package ≤ 15 MB.
- **One module zip for every KMI, with debug info stripped.** `llvm-strip -g`
  now runs on every built `.ko`, keeping `.symtab` so `nm -u` / `readelf`
  audits still work (`LKM_KEEP_DBG=1` saves `.ko.debug` copies). The combined
  `droidspaces-lkm-arm64-v0.1.30.zip` dropped from tens of MB to roughly 1 MB
  (`devtmpfs_lkm.ko`: 1,294,032 B -> 186,536 B), so the per-KMI split zips are
  gone: one zip contains every KMI and `service.sh` picks by `osrelease` at
  boot. CI now fails a KMI whose `.ko` exceeds 4 MiB, which means stripping did
  not run.

### Removed

- `lkm4ctr-lite` and the `VNS_LITE` build variant. It was only tried when
  `droidspaces_core` failed to load as a whole, which the component framework
  already covers by degrading single components, and it was never exercised by
  QEMU. The main all-KMI package is about 3.1 MiB without it.
- The KernelSU WebUI (`module/webroot/`, including its 19 locales) and its
  display-route page and tab. Configuration is by files in the module
  directory now (`ko_switch`, `component_blacklist`, `route`, `enable_vkms`,
  ...); the route is still chosen at install time (volume keys), by
  `module/route`, or with `action.sh route`, and `action.sh` stays as the
  diagnostics surface.
- `extra/kallrecon/` (superseded by `src/hk`), the unreferenced `src/port*`
  trees, `scripts/gen_makefile.sh` and `scripts/phase7_eval.py`.
- `prebuilt/devtmpfs_lkm.ko`: the last checked-in `.ko`; every module now comes
  from the build.
- The standalone `uart_guard`, `macvlan`, `lkm4ctr`, `devtmpfs_lkm`,
  `ip6table_nat` and `droid_lkm_cg` modules and Makefiles: their sources are
  components of `droidspaces_core` now (`droid_lkm_cg` had already merged
  `pids`, `cpu` and `uart_guard`). The legacy switch keys map onto
  `component_blacklist`, and the `src/` directories remain as component
  sources.

### Docs

- English docs are `*.md`, Chinese docs are `*.zh-CN.md`, each pair with a
  matching heading structure and a language switcher at the top.
- `docs/KMI-COVERAGE.md` now describes the one-binary-per-KMI plus
  fallback-table model, and both READMEs gained a `12.2 Source layout` section.
- Workflows: unified formatting and bilingual comments; no behaviour change.

### Refactor notes (2026-12-19)

- Recurring issue classes: missing kernel exports (#2/#3/#4), a wrong KMI
  generation (#1), CFI on runtime-resolved indirect calls, proc visibility
  (#11) and netfilter gaps (#8).
- The final topology is 3 modules: `droidspaces_core` (lkm4ctr, devtmpfs,
  ip6nat, macvlan, pids/cpu, uart_guard), `vkms` and `mali_nsfix`.
  Componentization inside core replaces further splitting.
- A `.ko` loads as a whole, so "at least usable" only holds for missing
  symbols when every non-GKI symbol is resolved at runtime and component init
  cannot block the others. No topology protects against a panic.
- Cross-KMI QEMU exposed CFI failures on runtime-resolved calls
  (`vfs_kern_mount`, `register_filesystem`, `kallsyms_lookup_name`); every
  such call needs `__nocfi`.
- Runtime symbol resolution has three paths: a kallsyms walk, an install-time
  `/proc/kallsyms` address, and a throw-away kprobe on the symbol.
- QEMU boot verified on all seven KMIs: every required module loads, hook
  targets resolve or degrade cleanly, and `ABI-SUMMARY` reports `mismatch=0`.
