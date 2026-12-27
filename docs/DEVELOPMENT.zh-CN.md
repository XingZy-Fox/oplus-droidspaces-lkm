# 开发：构建、目录结构与测试

[English](DEVELOPMENT.md) | **简体中文**

> 从 README 移出的贡献者参考：CI 工作流、模块与源码树结构、测试套件。

## 1. 构建工作流

三个工作流，**刻意分开**：

| 工作流 | 触发 | 是否发布 |
|---|---|---|
| [`ci.yml`](../.github/workflows/ci.yml) | push 到 oplus-fix-midas、PR、手动 | 否，只留 artifact。**默认只编一个 KMI**（`android14-6.1`）；要更多传 `full_matrix: true` 或 `kmis` |
| [`release.yml`](../.github/workflows/release.yml) | 打 tag `vX.Y.Z`、手动指定 tag | 是，**只发预览版**；上传合并模块包与源码快照 |
| [`qemu.yml`](../.github/workflows/qemu.yml) | 手动 | 否，按 `kmi` 矩阵构建并在 QEMU 里逐个启动，跑 `tests/vm` 功能测试，上传串口日志与各 KMI 的 VM 日志 |

三者都调用可复用的 [`build.yml`](../.github/workflows/build.yml)，那个工作流只负责
编译打包。把"发布"从 CI 里拿掉的意义是：CI 绿灯永远不会把坏产物推到用户面前，
而每一次发布都对应某个人主动打的 tag。`qemu.yml` 的 `kmi` 接受单个 KMI 或逗号
分隔的列表（留空 = 全部七个），`module_params` 会传给 `droidspaces_core`。

发一个预览版：

```sh
git tag vX.Y.Z
git push origin vX.Y.Z
```

只想试构建、不想打 tag：在 Actions 那一次运行里下载 `ko-*` artifact。发布产物是
合并包 `droidspaces-lkm-arm64-<tag>.zip` 和 `source-<tag>.tar.gz`。

## 2. 模块目录结构

安装包按 KernelSU 模块规范组织——没有 `META-INF`，也没有 `system/` 覆盖
（这个模块不修改 `/system` 里的任何文件）：

```
module/
├── module.prop        元数据；version 就是更新器比较的那个
├── route              显示路线：auto | anland6 | desktop5（安装期写入）
├── customize.sh       安装期：架构/KMI 校验，只保留设备对应 KMI
├── service.sh         late_start：按 route 与 ko_switch 决定加载哪些 .ko
├── post-fs-data.sh    开机循环保护 + 仅崩溃时的 pstore 现场捕获
├── boot-completed.sh  真正开机成功后才清零计数器
├── uninstall.sh       清理；刻意不 rmmod
├── action.sh          「操作」按钮；另有 route / doctor 子命令
├── i18n.sh            安装/操作/服务脚本文案
├── kmi.sh             KMI 推导逻辑，customize.sh 与 service.sh 共用
├── ko.sh              vermagic 读取与等长重写，customize.sh 与 service.sh 共用
└── ko/                各 KMI 的 .ko + symcheck-*.txt
```

发布 zip 还带 `validation.json`：每个 `.ko` 的 SHA256/大小/vermagic、源码树
指纹与产出 commit，拿到包不翻 git 也能核对。脚本用 `MODDIR=${0%/*}` 取自身
目录，不硬编码 `/data/adb/modules/<id>`，所以装在别处也能正常工作。

## 3. 源码结构

所有内核源码都在 `src/` 下，一个子系统一个目录；Makefile 与
`scripts/build_modules.sh` 直接指向它们：

```
src/
├── abi/            ds_abi：BTF 解析 + 每 KMI 兜底表
├── hk/             钩子引擎：kprobe 与 inline 两条路由（自维护，源自 HooKern）
├── core/           droidspaces_core 入口 + 组件框架
├── cgroup_limits/  pids + cpu + uart_guard 组件
├── devtmpfs/       devtmpfs 组件
├── ip6nat/         ip6nat 组件（IPv6 NAT）
├── mali_nsfix/     Mali 命名空间修复
├── midas_nsfix/    一加 oplus_bsp_midas 命名空间修复
├── health/         设备端自检
├── kprobe_probe/   符号解析探针模块
├── abi_probe/      ABI 偏移探针模块
├── native/         内核派生源码，由本仓库维护与裁剪（见 native/README.md）
│   ├── lkm4ctr/    移植的 namespace/IPC/mqueue/overlayfs 源码（并入 core）
│   ├── userns/     PID/IPC 命名空间移植
│   ├── netfilter/  共用的 netfilter 辅助
│   ├── devtmpfs_port/ 移植的 devtmpfs 源码
│   └── compat/     版本兼容层
└── gki-target.h    目标头文件
```

`droidspaces_core` 由 `src/core/`、`src/native/lkm4ctr/`、`src/cgroup_limits/`、
`src/devtmpfs/`、`src/ip6nat/`、内核树的 `drivers/net/macvlan.c` 与 `src/hk/`
以 `-DDROID_COMPONENT_BUILD` 合并构建成一个模块：每个组件（`lkm4ctr`、`pids`、
`cpu`、`uart_guard`、`devtmpfs`、`ip6nat`、`macvlan`）都提供 init/exit 对，由
`core_main.c` 统一注册；`component_blacklist` 参数可在加载时跳过某个组件
（`insmod droidspaces_core.ko component_blacklist=pids`）。组件启动失败会被跳过，
只要还有一个成功，模块就保持可用。

`ds_abi`（在 `src/abi/`）加载期从 BTF 解析结构布局，不可用时退回
`src/abi/fallback.c` 的每 KMI 兜底表——详见 [KMI 覆盖](KMI-COVERAGE.zh-CN.md)。

## 4. 测试

| 路径 | 覆盖内容 | 运行方式 |
|---|---|---|
| `tests/abi/test_check.py` | 合成 BTF 上的 ABI 约束失败路径 | `scripts/ci_static_check.sh`（有 `cc` 时） |
| `tests/module/test_ko.py` | `module/ko.sh` 的 vermagic 读取/改写 | `python3 tests/module/test_ko.py` |
| `tests/vm/` | QEMU 功能测试：namespace、IPC、mqueue、pid 生命周期、devtmpfs、userns | `qemu.yml` 的 `vm-tests` job，或带 `DS_VM_KERNEL` / `DS_VM_MODULE` 跑 `sh tests/vm/run.sh` |
| `tests/device/` | 真机 user namespace 检查 | 手动，在匹配的设备上 |
