# 使用指南：显示路线、Linux 桌面、cgroup 限制

[返回 README](../README.zh-CN.md)

## 1. 显示路线（route）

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

## 2. 配合它跑 Linux 桌面（Anland 6.x）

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

## 3. cgroup 限制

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

实现细节、保证与限制：[src/cgroup_limits/README.md](../src/cgroup_limits/README.md)。
