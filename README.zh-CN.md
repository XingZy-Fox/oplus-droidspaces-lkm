# Droidspaces LKM

[English](README.md) | **简体中文**

> **树外内核模块，补回厂商 GKI 内核编译掉的容器设施**——PID/IPC namespace、
> devtmpfs、macvlan、IPv6 NAT，以及配置路径被删时仿真 pids/cpu cgroup 控制器。
> 按 KMI 从对应厂商源码树构建，开机按 `uname -r` + `ro.board.first_api_level`
> 选版：一份模块覆盖 **7 个 KMI**，无需重编内核。

> [![Build](https://github.com/misaka5202/droidspaces-lkm/actions/workflows/build.yml/badge.svg)](https://github.com/misaka5202/droidspaces-lkm/actions/workflows/build.yml)

---

## 用户文档

| 文档 | 内容 |
|------|------|
| [Releases](../../releases/latest) | 预览版下载：全 KMI 合并包 + 源码快照 |
| [KMI 覆盖矩阵](docs/KMI-COVERAGE.zh-CN.md) | 每个 KMI 的构建矩阵与构建陷阱 |
| [桌面与 Anland 部署指南](docs/ANLAND-DEPLOY.zh-CN.md) | Wayland 桌面部署、失败对照表、容器 tmpfs 限制 |
| [技术说明](docs/TECHNICAL-NOTES.zh-CN.md) | 命名空间内部实现、cgroup 仿真、完整安全说明 |
| [开发文档](docs/DEVELOPMENT.zh-CN.md) | CI 工作流、模块与源码结构、测试 |
| [Mali 命名空间修复](src/mali_nsfix/README.zh-CN.md) | 机制、实测数据、干跑诊断 |
| [cgroup 限制](src/cgroup_limits/README.md) | pids/cpu 仿真的保证与限制 |
| [Changelog](docs/CHANGELOG.md) | 每个版本修了什么 |
| [新建 issue](https://github.com/misaka5202/droidspaces-lkm/issues/new/choose) | 表单会直接要够区分"构建问题"和"环境不匹配"的数据 |
| [Droidspaces](https://github.com/ravindu644/Droidspaces-OSS) | 本模块服务的容器应用 |
| [5.x RootFS 构建仓库](https://github.com/misaka5202/Droidspaces-rootfs-Desktop-builder) | 自带合成器的桌面镜像（vkms 路线） |
| [6.x Anland RootFS](https://github.com/misaka5202/droidspaces-anland6-rootfs) | anland 6.x 镜像（mali_nsfix 路线） |

> [!IMPORTANT]
> **还没有正式版本**——本仓库目前发布的每一个 tag 都是 GitHub
> **pre-release（预览版）**。请把它当作"拿来试一试、有问题反馈"的构建，而不是
> 可以依赖的版本；等钩子后端在七个 KMI 上跑完真机回归才会打第一个正式版。
> `update.json` 只在「这次发布要让 KernelSU 更新器推给用户」时才改，由发布工作流
> 重新生成。

---

## 1. 模块

| 模块 | 作用 | 补齐的 CONFIG | 开机自启 |
|------|------|---------------|:---:|
| `droidspaces_core.ko` | 全部合在一个模块里：`lkm4ctr`（PID/UTS/IPC/SYSVIPC/POSIX_MQUEUE 命名空间）、`devtmpfs`（文件系统注册）、`ip6nat`（IPv6 NAT）、`macvlan`（容器独立局域网 IP）、`pids` + `cpu`（cgroup 限额仿真）、`uart_guard`（tty 属性保护） | `PID_NS` / `UTS_NS` / `IPC_NS` / `SYSVIPC` / `POSIX_MQUEUE` / `DEVTMPFS` / `IP6_NF_NAT` / `IP6_NF_TARGET_MASQUERADE` / `MACVLAN` / `CGROUP_PIDS` / `CFS_BANDWIDTH` / 无（tty 保护） | ✅ |
| `vkms.ko` | 虚拟 DRM 设备，提供 render node | `DRM_VKMS`（含 `DRIVER_RENDER` 补丁） | ⭕ |
| `mali_nsfix.ko` | 重定向 `mali_kbase` 的 pid 查找，使 GPU context 能在 PID 命名空间内创建 | 无（补驱动的一处假设，见[它的说明](src/mali_nsfix/README.zh-CN.md)） | 🔵 |

自动加载标记：✅ 开机加载 · 🔵 仅 Mali 平台开机加载 · ⭕ 默认不加载，
需在模块目录创建 `enable_vkms` 才装。

**三个里有两个开机加载**（带平台条件，见下），`vkms` 是例外、需要显式开启。
`droidspaces_core` 把 `lkm4ctr` 与补充组件（`devtmpfs`、`ip6nat`、`macvlan`、
`pids`、`cpu`、`uart_guard`）合并成一个模块：每个组件独立初始化，单个失败只记
警告并跳过，不会拖垮其余组件。

### 1.1 按平台条件加载的模块

`mali_nsfix` 在 Mali 平台上自动加载，其余平台跳过。判断依据是设备实际报告的
状态，不是厂商名列表。

> [!IMPORTANT]
> **本表的 Android 版本说的是内核模块（KMI）那一侧**，与 anland6 用户态无关：
> anland6 的 `waylandbridge` 需要 **Android 14（API 34）+**（`ANativeWindow_readFromParcel`
> 是 API 34 才引入的符号，Android 13 上 daemon 加载失败）。
> 详见 <https://github.com/misaka5202/Droidspaces-anland6-rootfs#support-matrix>。

`vkms` / `mali_nsfix` 的加载组合由 `module/route` 决定（见[第 5 节](#5-显示路线route)）。
在 `auto` 下，`vkms` 默认不加载：它提供 `/dev/dri/renderD128`，背后没有 GPU——Mesa
只能回退到 llvmpipe（CPU 软件渲染）。它服务的是**自带标准 Wayland 合成器的桌面
镜像**（Anland 5.x 路线：KDE Plasma / KDE Plasma Mobile / GNOME / Hyprland /
Niri / Mango / Denial，镜像环境里带 `ANLAND_DRM_DEVICE=/dev/dri/renderD128`）：
Mali 厂商驱动只给 `/dev/mali0`，没有 DRM render node，这类镜像不开 `vkms`
合成器会直接拒绝启动（日志例：`kwin_backend_anland: no usable DRM render
device; cannot bring up OpenGL compositing`）。

**Anland 6.x 的 `waylandbridge` 会话不受此限制**：本机实测（OPPO PHZ110 /
MT6989 / 6.1.157）卸掉 `vkms` 后 GL 客户端照常渲染、画面照常上屏，合成器映射
`libGLES_mali.so`、打开 `/dev/mali0`，`/dev/dri/renderD128` 的 fd 数是 0；那条
链路只需要 `mali_nsfix`。一句话：**6.x 用 `mali_nsfix`，5.x / 自带合成器的
桌面用 `vkms`**。确有别的程序需要时，显式开启：

```sh
touch /data/adb/modules/droidspaces_lkm/enable_vkms
```

| 模块 | 什么时候加载 | 什么时候跳过 |
| --- | --- | --- |
| `mali_nsfix.ko` | 存在 `/dev/mali0`，或已加载 `mali_kbase` | 设备没有 Mali GPU |
| `vkms.ko` | 模块目录下存在 `enable_vkms` | 其余情况一律不加载 |

`mali_nsfix` 不是 MTK 专用的：它补的是 `mali_kbase` 的一处假设，任何 Mali 设备
都适用。不加载时，容器内进程创建 GPU context 会得到 `eglInitialize()` 返回
`0x3001`，`dmesg` 里是 `mali 13000000.mali: Failed to get pid pointer for
<comm>/<pid>`。驱动调用 `find_get_pid(current->tgid)`，而 `tgid` 永远是初始命名
空间的值、`find_get_pid()` 却经由调用者的活动命名空间解析，容器进程两者不一致，
查找失败。它正是 Mali 版 RootFS 能用的前提。实测开销（PHZ110 / MT6989 / 6.1.157）
为 **0.000008% - 0.000025% CPU**；计数不用卸载模块就能读，在
`/sys/module/mali_nsfix/parameters/` 下的 `nshf_seen` / `nshf_hits`。在没验证过的
设备上可以先不挂钩加载（`mali_nsfix_dryrun`，即 `nshf_activate=0`），读
`nshf_active` / `nshf_probe_ok` / `nshf_layout_valid` / `nshf_driver`；
`action.sh doctor` 会打印同一份状态，并给一行机器可读的 `nshf_status`。
机制与先例见 [模块说明](src/mali_nsfix/README.zh-CN.md)。

Mali 容器还需要什么（Android 侧合成器配置、`dma-buf` 处理），见 RootFS 仓库的
[桌面与 Anland 指南](https://github.com/misaka5202/Droidspaces-anland6-rootfs/blob/main/docs/zh/桌面与Anland.md)。

### 1.2 配置文件

所有配置都在 `/data/adb/modules/droidspaces_lkm/` 下，改完文件重启生效。
没有 WebUI。`action.sh doctor` 显示实际生效状态。

| 文件 | 取值 | 作用 |
|---|---|---|
| `route` | `auto` / `anland6` / `desktop5` | 显示路线（也可用 `action.sh route` 修改） |
| `ko_switch` | 每行一个 `name=0|1` | 强制开关模块：`lkm4ctr`、`droidspaces_core`、`mali_nsfix`、`vkms`（旧键会映射到组件） |
| `component_blacklist` | 逗号分隔的组件名 | 跳过 `droidspaces_core` 的组件：`lkm4ctr`、`pids`、`cpu`、`uart_guard`、`devtmpfs`、`ip6nat`、`macvlan` |
| `enable_vkms` | 文件存在 | 加载 `vkms` |
| `mali_nsfix_dryrun` | 文件存在 | 以不挂钩模式加载 `mali_nsfix`（`nshf_activate=0`） |
| `disable_mali` / `disable_pids` / `disable_cpu` / `disable_uart_guard` | 文件存在 | 旧开关，映射到模块/组件开关 |

`ko_switch` 里的显式值优先于其他所有设置；`service.sh` 按以下优先级读取（从高到低）：

1. `ko_switch` 里的显式值（`1`=加载，`0`=不加载）；
2. 旧的单文件开关（`disable_pids` / `disable_cpu` / `disable_uart_guard` /
   `disable_mali`），仅当 `ko_switch` 没有该模块这一条时生效；
3. `module/route` 路线判定与各模块默认。

`ko_switch` 缺失 / 为空 / 全畸形时，完全落到第 2、3 层 —— 一行坏数据（未知模块名、
值不是 0/1、缺少 `=`）只会被记一条警告并忽略，绝不影响其它模块。示例：

```
# 可选；'#' 开头的行与空行会被忽略
lkm4ctr=1
vkms=0
droidspaces_core=0
```

合并进同一模块的组件还能逐个关掉：把逗号分隔的组件名写进
`component_blacklist`。`service.sh` 会把它作为 `component_blacklist=` 参数传给
模块，同时把旧的 `devtmpfs_lkm=0` / `ip6table_nat=0` / `droid_lkm_cg=0` /
`macvlan=0`（以及 `lkm4ctr=0`）开关键以及 `disable_pids` / `disable_cpu` /
`disable_uart_guard` 文件映射到该黑名单。文件不存在或为空时全部组件启用。
`action.sh doctor` 会为每个模块打印
`ko_mod <name> switch=<1|0|default> loaded=<yes|no>` 行，重启后据此确认实际生效状态。

> [!WARNING]
> `lkm4ctr` 提供容器必需的 PID/IPC/UTS 命名空间。把它**关掉**会让 Droidspaces
> 容器无法启动。`service.sh` 开机时会记一条 `WARN`；除非清楚放弃了什么，不要关。

---

## 2. 它修好什么

未打补丁的厂商内核上，`droidspaces check` 的容器关键项全线失败——PID/IPC
namespace、devtmpfs、macvlan、IPv6 NAT。装上本模块后，同一次检查以
**`[✓] All required features found!`** 收尾——这是 6.1.157 厂商内核上的真实
输出，不是推测。原本"模块补不了"的三项（`CPU limit`、`Process limit`、
`Sandboxing (user namespaces)`）现在也通过，见[第 8 节](#8-全覆盖)。

> [!WARNING]
> **检查全绿只代表内核设施存在，不代表每项功能端到端可用。** GPU 渲染取决于
> 驱动栈（Mali 需要 `mali_nsfix`；`vkms` 的 render node 背后没有 GPU，Mesa 会
> 回退 llvmpipe），`--cpus` / `--pids-limit` 只有在容器同时带 `--memory` 启动时
> 才生效（[第 7 节](#7-cgroup-限制)），而 `Sandboxing (user namespaces)` 是
> `lkm4ctr` vendor 出来的 `user_namespace`，不是内核原生的：已验证的路径可用，
> 但真 `CONFIG_USER_NS=y` 内核能处理的边角情形可能不同（见
> [技术说明](docs/TECHNICAL-NOTES.zh-CN.md)）。把 `droidspaces check` 当
> **前置条件探测**，用完再验证你真正要用的链路（[第 10 节](#10-排障)）。

---

## 3. 安装

### 3.1 KernelSU / Magisk 模块（推荐）

从 [Releases](../../releases/latest) 下载 `droidspaces-lkm-arm64-<version>.zip`，
在管理器里刷入，重启。

模块会按 `/proc/sys/kernel/osrelease` 自动选择匹配当前 KMI 的 `.ko`。

MediaTek 设备在**没有旧配置**时，安装/更新会用音量键提示选择显示路线
（上 = Anland 6.x，下 = 标准桌面 5.x；读不到键则用 `auto`）。升级默认保留原
选择；之后要改路线见[第 5 节](#5-显示路线route)。

包内带 `updateJson`，后续版本管理器会直接提示更新。如果所在网络访问不了
`raw.githubusercontent.com`，把 `updateJson` 换成 jsDelivr 镜像：

```
updateJson=https://cdn.jsdelivr.net/gh/misaka5202/droidspaces-lkm@master/update.json
```

### 3.2 手动 insmod

从发布 zip 的 `ko/` 目录里取你的 KMI 对应的 `.ko`：

```sh
insmod droidspaces_core-<kmi>.ko devtmpfs_probe=2
insmod vkms-<kmi>.ko
```

`vkms` 只在需要给 Wayland 合成器提供 render node 时才有意义，其他模块不依赖它。

> [!CAUTION]
> **`devtmpfs_probe=2` 很重要。** 它只注册文件系统，不启动 kthread、不装设备
> hook。Droidspaces 只看 `/proc/filesystems` 里有没有 `devtmpfs`；默认路径
> （`probe=0`）会装 inline hook，在非目标版本内核上风险更高。

### 3.3 验证

```sh
cat /proc/filesystems | grep devtmpfs      # 应出现 devtmpfs
unshare -pf true && echo "PID ns OK"
droidspaces check                          # 应显示 All required features found!

# 显示路线与显示链路状态
cat /data/adb/modules/droidspaces_lkm/route            # auto | anland6 | desktop5
sh /data/adb/modules/droidspaces_lkm/action.sh doctor  # 一屏式状态
```

---

## 4. 支持的内核

| 文件 | Android / 内核 |
|---|---|
| `droidspaces-lkm-arm64-<version>.zip` | Android 12 - 16 / 5.10、5.15、6.1、6.6、6.12（7 个 KMI） |

`droidspaces-lkm-arm64-<version>.zip` 是**合并包**，里面包含全部 7 个 KMI 的
产物，开机按内核版本 + `ro.board.first_api_level` 自动选对应那一份。`vkms` 也在
其中，但安装时在非 Mali 平台（例如高通，Adreno 有原生 render node）会直接跳过；
Mali 平台仍可用 `enable_vkms` 文件手动启用。安装后 `ko/` 只保留设备对应的 KMI。
每个 Release 还附带 `source-<tag>.tar.gz`，即编出这些模块的完整源码树。

> [!CAUTION]
> **仅 arm64。** 非 GKI 内核、非 ARM64 设备不受支持。

每个模块都为每个 KMI 从 DDK 镜像里**该 KMI 自己的内核源码树**构建；
完整矩阵与各 KMI 的构建陷阱见 [KMI-COVERAGE.zh-CN.md](docs/KMI-COVERAGE.zh-CN.md)。

> [!WARNING]
> 同一 KMI 标签的厂商内核 ABI 仍可能有差异。装之前先确认 `uname -r` 里的
> KMI 标签，装完看 `/data/adb/droidspaces_lkm.log`。

---

## 5. 显示路线（route）

`module/route` 决定 Mali 上走哪条渲染路径，三档：

| route | 含义 | Mali 行为 |
|---|---|---|
| `auto`（默认） | 保持现状 | 自动装 `mali_nsfix`；`vkms` 仅在 `enable_vkms` 存在时装 |
| `anland6` | Anland 6.x / waylandbridge | 装 `mali_nsfix`；**强制不装 vkms** |
| `desktop5` | 自带标准合成器的桌面（Anland 5.x 路线） | **强制装 vkms**；不装 `mali_nsfix` |

非 MTK 设备上安装器固定写入 `auto`（路线只对 Mali 有意义）。随时可用
`action.sh route auto|anland6|desktop5` 修改，或把值写入
`/data/adb/modules/droidspaces_lkm/route`；重启生效。`action.sh doctor` 打印当前
路线、已加载模块、`/dev/mali0`、`mali_kbase`、`nshf_*`、render node 与近期日志。

---

## 6. 配合它跑 Linux 桌面（Anland 6.x）

这个模块只负责「让容器能跑」。想在手机上看到真正的 Linux 窗口，还需要
**Anland 6.x** 那一套。Mali 设备上这条链路走 libhybris + `/dev/mali0`，宿主侧
的 `mali_nsfix` 是它的前提；**不需要 `vkms`**（`vkms` 是给 5.x / 自带标准
Wayland 合成器的桌面镜像准备的，见上一节）。

```
droidspaces-lkm（本项目）
  └─ mali_nsfix.ko → 容器内可用 /dev/mali0 建 GPU context
Droidspaces-anland6-rootfs（镜像）
  └─ 容器内的 anlandx 会话（wayland 链接 + rootless Xwayland + mini-wm）
Anland 6.x 宿主三件套
  ├─ anland-awl 模块（waylandbridge 守护进程）
  ├─ com.anlandnext（显示端，每个窗口一个 Activity）
  └─ com.anland.shell（启动器）
```

> [!IMPORTANT]
> **用改版，不要装上游 6.2。** 上游有输入缺陷（软键盘文本到不了应用、应用窗口
> 起不来、X11 应用读不到剪贴板、重装模块还会让 socket 路径失效）。当前发布：
> [`misaka5202/anland`](https://github.com/misaka5202/anland/releases/latest) 与
> [`misaka5202/anland-shell`](https://github.com/misaka5202/anland-shell/releases/latest)。

[Droidspaces-anland6-rootfs](https://github.com/misaka5202/Droidspaces-anland6-rootfs)
里的安装与诊断脚本会把宿主侧（模块、APK、绑定挂载、守护进程配置）一次配好，
再按「宿主 → 容器 → 应用」三层逐项检查。Mali 上还要确认 `mali_nsfix` 已加载并
挂钩——没挂钩时容器内 `eglInitialize()` 会返回 `0x3001`；用 `action.sh doctor`
或干跑模式确认。

完整的宿主侧步骤、常见断点和排错表见
[桌面与 Anland](https://github.com/misaka5202/Droidspaces-anland6-rootfs/blob/main/docs/zh/桌面与Anland.md)。

> [!CAUTION]
> **不要装 Anland 5.x 那一套**（`virtual-drm-daemon.zip` / `app-debug.apk` /
> `/run/display.sock` 绑定）。5.x 用私有显示协议 + 自带合成器（KWin/GNOME 等），
> Mali 上那条路必须开 `vkms` 才有 render node；6.x 用 Wayland 本身做帧交换，
> 两条路由同时存在会互相打断。

---

## 7. cgroup 限制

`--cpus` 和 `--pids-limit` 无法靠开关配置补上：`CONFIG_CFS_BANDWIDTH=n` 和
`CONFIG_CGROUP_PIDS=n` 时代码路径在编译期就被删掉。这两个组件（`cpu` 与 `pids`）
随 `droidspaces_core.ko` 一起加载并**模拟语义**。只测试它们时用黑名单把其余组件
跳掉：

```sh
insmod droidspaces_core-<kmi>.ko devtmpfs_probe=2 component_blacklist=devtmpfs,ip6nat,uart_guard
```

然后按需要带限制启动容器：

```sh
droidspaces --name=box --rootfs=<rootfs> \
    --memory=512M --cpus=0.5 --pids-limit=64 start
```

**`--memory` 是另外两项生效的前提**：仿真的 `pids.max` 与 `cpu.max` 挂在
memory 控制器上，而 Droidspaces 只在配置了内存限制时才启用 memory。
在容器 cgroup 里验证：

```sh
CG=/sys/fs/cgroup/droidspaces/<name>
cat $CG/pids.max          # 64
cat $CG/cpu.max           # 50000
cat $CG/pids.stats        # refused=N, layout=1
```

**控制钩子。** `pids` / `cpu` 组件 hook `cgroup_can_fork` / `cgroup_post_fork` /
`cgroup_exit` 时优先走 inline，装不上就退回 kprobe（`route=0`，默认）。
`route=1` 强制 inline、`route=2` 强制 kprobe，同一台设备可以随时对比和回退，
不用重编。

实现细节、保证与限制：[src/cgroup_limits/README.md](src/cgroup_limits/README.md)。

---

## 8. 全覆盖

Droidspaces 的每一项检查现在都通过，包括三项看起来模块补不了的：

| 检查 | 做法 |
|------|------|
| `CPU limit support` | `droidspaces_core` 仿真 `cpu.max` + 补注册 `sched_cfs_bandwidth_slice_us` sysctl |
| `Process limit support` | `droidspaces_core` 仿真 pids 控制器，hook `cgroup_can_fork`/`cgroup_post_fork`/`cgroup_exit`，inline 优先、kprobe 兜底 |
| `Sandboxing (user namespaces)` | `lkm4ctr` 暴露 `/proc/<pid>/ns/user`（源码在 `src/native/lkm4ctr`） |

背后的机制、user namespace 需要的三处修复，以及 `NET_NS` / `CGROUP_NS` 的来龙
去脉，都在[技术说明](docs/TECHNICAL-NOTES.zh-CN.md)。

---

## 9. 安全说明

这些模块是在给内核补能力，所以它可能出错的地方值得写清楚：

- `mount_capable` 只对带 `FS_USERNS_MOUNT` 的文件系统做补正。内核刻意排除在
  user namespace 之外的文件系统仍然要求全局 `CAP_SYS_ADMIN`，容器内 root 挂不了。
- `lkm4ctr` 靠改写函数入口的 inline 跳转来重定向，不再用 kprobe 陷阱；被覆盖的
  指令搬到目标附近的 trampoline 执行，kprobe 只是兜底。
- `devtmpfs` 组件会改写内核文本里的 `device_add`/`device_del`。它的 inline hook
  引擎拒绝跨函数边界或无法重定位的窗口，卸载时还原 BTI 守卫属性。合并构建默认
  使用 `devtmpfs_probe=2`（不装钩子），`service.sh` 仍显式传这个值。
- 模块参数全部是 `0444`，运行期不可写。
- `mali_nsfix` 装钩子前会自校验 `struct module` 布局，校验不过直接拒绝加载。

完整清单（cgroup 引用、旧 pids 构建的 BUG 等）见
[技术说明第 4 节](docs/TECHNICAL-NOTES.zh-CN.md#4-安全说明)。

---

## 10. 排障

### 10.1 `insmod: unknown symbol in module, or unknown parameter`

这是内核把所有"装不上"的情况合并成的一句话，不区分是哪一种。模块日志会把
它们分开。

**1. KMI 选错了。** `service.sh` 每次 insmod 前先验 `vermagic`，对不上就直接
拒绝并打印两个版本号：

```
[FAIL] droidspaces_core: droidspaces_core-android14-6.1.ko 的 vermagic (6.1.166-dirty) 与内核 5.10.269-... 不匹配，跳过
```

说明装的包和设备对不上：重装对应内核的包（见[第 4 节](#4-支持的内核)），并确认
管理器里没有旧副本。

**2. 内核没导出某个符号。** 同版本的厂商内核可能裁掉了通用内核有的导出符号。
日志会直接抄下内核那句原文，给出符号名：

```
[FAIL] droidspaces_core: insmod: failed to load ...: unknown symbol in module
             [  12.345] droidspaces_core: Unknown symbol some_helper (err -2)
```

带着那个符号名开 issue，就能直接定位。

**3. `unknown parameter`** 表示传了模块没声明的参数。`service.sh` 会先用 `.ko`
校验参数，不支持的记一条警告再忽略：

```
[WARN] droidspaces_core 不支持参数 foo，已忽略
```

### 10.2 一个模块都没加载

点 KernelSU 模块页的「操作」按钮：它会打印内核版本、识别出的 KMI、模块列表和
能力自检。另外注意开机保护：连续三次开机都没走到 `boot-completed.sh`，模块会
自动禁用自己，并把原因写进 `/data/adb/droidspaces_lkm.log` 和
`/data/adb/droidspaces_lkm.d/`。

### 10.3 显示路线问题

**A. 自带合成器的桌面报 `no usable DRM render device`（或黑屏）。** 合成器要打开
`/dev/dri/renderD128`，而 Mali 不提供。把 route 设为 `desktop5` 并重启。

**B. Anland 6.x 会话报 `Failed to get pid pointer` / `eglInitialize()` 返回
`0x3001`。** 把 route 设为 `anland6`（挂上 `mali_nsfix`）并重启，然后用
`action.sh doctor` 确认。

> [!CAUTION]
> 两条路线互斥，不要同时安装 5.x 与 6.x 的宿主组件。

### 10.4 `BUG: scheduling while atomic` 出现在 `droidspaces_core`

v0.1.27 已修复（见[第 9 节](#9-安全说明)）。更早的版本在容器启动、systemd 写
`cgroup.subtree_control` 时可能 panic，升级到 v0.1.27+。合并前的构建日志里模块名
显示为 `droid_lkm_cg`。

### 10.5 Docker 起不来：`failed to create NAT chain DOCKER`

```
failed to start daemon: Error initializing network controller: ...
failed to create NAT chain DOCKER: iptables failed: ... (nf_tables):
Could not fetch rule set generation id: Invalid argument
```

**根因是两项编译期内核配置，任何内核模块都补不齐。** 所有 GKI 内核都带
`CONFIG_IP_NF_IPTABLES=y`、`CONFIG_NETFILTER_XTABLES_COMPAT=y`、
`CONFIG_IP_NF_NAT=y`，但**没有 `CONFIG_NF_TABLES`**（也没有
`CONFIG_BRIDGE_NETFILTER`），所以 `iptables-nft` 和 Docker 默认的 bridge NAT
都拿不到可用的 netfilter ABI。「操作」按钮会从 `/proc/config.gz` 把这两项报出来。

**修法 A —— 宿主网络（GKI 上唯一可行的路子）：**

```sh
# 宿主上
sudo dockerd --config-file="$PREFIX/etc/docker/daemon.json" --bridge=none --experimental
# 容器里
sudo docker run --network=host --rm -it docker.io/library/alpine:latest /bin/sh
```

**修法 B —— 切 legacy iptables（daemon 能起来，bridge 上仍没有 NAT）：**

```sh
update-alternatives --set iptables  /usr/sbin/iptables-legacy
update-alternatives --set ip6tables /usr/sbin/ip6tables-legacy
```

也可以用 `--iptables=false` 启动 daemon。

> [!NOTE]
> `droidspaces check` 全绿不代表 Docker 能跑：它证明的是内核设施存在，不是
> 每个使用这些设施的功能都可用。

### 10.6 `/proc/<pid>/ns` 列表里没有 `pid`/`user`/`ipc`，也没有 `NSpid`

内核以 `CONFIG_PID_NS=n`（或 `CONFIG_USER_NS=n` / `CONFIG_IPC_NS=n`）构建时，
procfs 会把对应条目从 `ns_entries[]` 里编译掉，`fs/proc/array.c` 的
`NSpid:`/`NStgid:` 也包在 `#ifdef CONFIG_PID_NS` 里。`droidspaces_core` 会发布
真实的命名空间对象，并让这些缺失的符号链接可以按名字解析
（`stat /proc/<pid>/ns/pid` 可用，沙箱能正常启动），但不修改内核镜像就无法
把它们加进目录枚举，也无法恢复 `NSpid`。容器工具应按路径查找，不要依赖
readdir 或 `NSpid`。

---

## 11. 重要提醒

### 11.1 vermagic 不匹配也可能加载成功

内核真正校验的是 `struct module` 的布局（`.gnu.linkonce.this_module` 段大小），
不只是 vermagic 字符串。本项目所有 ko 的 `this_module` 都是 **1088 字节**，
与厂商模块一致，所以 DDK 编出的 ko 在 kernel release 不同的设备上也能加载。

### 11.2 `droidspaces_core` 千万不要用默认参数开机自启

> [!CAUTION]
> 开机早期加载 `devtmpfs_probe=0` 会**卡开机**：devtmpfs 组件会改写内核只读
> 代码段，而早期启动环境不稳定。**始终传 `devtmpfs_probe=2`。** 合并模块自身默认
> 已是 2，`service.sh` 也会显式传。

---

## 12. 构建与开发

CI 只做构建和测试，发布由单独的打 tag 触发的工作流负责，所以 CI 绿灯不可能把
坏产物推出去。工作流对照表、模块与源码结构、测试套件见
[开发文档](docs/DEVELOPMENT.zh-CN.md)。

发一个预览版：

```sh
git tag vX.Y.Z
git push origin vX.Y.Z
```

## 13. 源码与许可证

本项目**不重新实现**内核功能，全部为移植与适配：

| 组件 | 来源 | 许可证 |
|------|------|--------|
| `lkm4ctr`（`src/native/lkm4ctr/vendor/` + `glue/`，在 `droidspaces_core` 内） | [cyanmint/lkm4ctr](https://github.com/cyanmint/lkm4ctr) | 见其 `copying.txt`；`vendor/kernel/` 源自 Linux，**GPL-2.0-only** |
| `devtmpfs_lkm` / `ip6table_nat` / `macvlan`（在 `droidspaces_core` 内） | [ai-luo2006/droidspaces-6.12-pmb110](https://github.com/ai-luo2006/droidspaces-6.12-pmb110) | GPL-2.0 |
| `droidspaces_core`（`pids` / `cpu` / `uart_guard`） | pids 控制器的同项目 Plan B 移植 + 原创的时间片 CPU 配额 | GPL-2.0 |
| `src/hk/` | [Dere3046/HooKern](https://github.com/Dere3046/HooKern) —— 内核 hook 库，做了适配 | GPL-2.0 |
| `uart_guard` | 原创 | GPL-2.0 |
| `mali_nsfix` | 原创（kprobe ARM Mali DDK，见 `src/mali_nsfix/ORIGIN`） | GPL-2.0 |

> [!IMPORTANT]
> **GPL-2.0 要求分发二进制时提供对应源码。** 每个 Release 附带的
> `source-<tag>.tar.gz` 就是编出该版本 ko 的完整源码快照。

`vendor/kernel/user_namespace.c`、`vendor/kernel/nsproxy.c`、
`vendor/kernel/pid_namespace.c`、`vendor/ipc/*` 直接来自 Linux
（6.1.124 / android14-6.1），仅做了符号重命名以支持树外构建。

---

## 14. 参考

- [Droidspaces](https://github.com/ravindu644/Droidspaces-OSS)
- [lkm4ctr](https://github.com/cyanmint/lkm4ctr) — 命名空间模块
- [droidspaces-6.12-pmb110](https://github.com/ai-luo2006/droidspaces-6.12-pmb110) — devtmpfs / macvlan / ip6nat / pids 实现
- [susfs4ksu-lkm](https://github.com/inforcqb/susfs4ksu-lkm) — 发布模式参考

> [!CAUTION]
> **免责声明**：加载内核模块等同于以最高权限执行内核代码。仅在你能接受设备
> 无法开机风险的前提下使用，并确保有恢复手段（fastboot / recovery）。
