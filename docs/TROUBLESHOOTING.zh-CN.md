# 排障

[返回 README](../README.zh-CN.md)

## 1. `insmod: unknown symbol in module, or unknown parameter`

这是内核把所有"装不上"的情况合并成的一句话，不区分是哪一种。模块日志会把
它们分开。

**1. KMI 选错了。** `service.sh` 每次 insmod 前先验 `vermagic`，对不上就直接
拒绝并打印两个版本号：

```
[FAIL] droidspaces_core: droidspaces_core-android14-6.1.ko 的 vermagic (6.1.166-dirty) 与内核 5.10.269-... 不匹配，跳过
```

说明装的包和设备对不上：重装对应内核的包（见[第 4 节](../README.zh-CN.md#4-支持的内核)），并确认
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

## 2. 一个模块都没加载

点 KernelSU 模块页的「操作」按钮：它会打印内核版本、识别出的 KMI、模块列表和
能力自检。另外注意开机保护：连续三次开机都没走到 `boot-completed.sh`，模块会
自动禁用自己，并把原因写进 `/data/adb/droidspaces_lkm.log` 和
`/data/adb/droidspaces_lkm.d/`。

## 3. 显示路线问题

**A. 自带合成器的桌面报 `no usable DRM render device`（或黑屏）。** 合成器要打开
`/dev/dri/renderD128`，而 Mali 不提供。把 route 设为 `desktop5` 并重启。

**B. Anland 6.x 会话报 `Failed to get pid pointer` / `eglInitialize()` 返回
`0x3001`。** 把 route 设为 `anland6`（挂上 `mali_nsfix`）并重启，然后用
`action.sh doctor` 确认。

> [!CAUTION]
> 两条路线互斥，不要同时安装 5.x 与 6.x 的宿主组件。

## 4. `BUG: scheduling while atomic` 出现在 `droidspaces_core`

v0.1.27 已修复（见[第 6 节](../README.zh-CN.md#6-安全说明)）。更早的版本在容器启动、systemd 写
`cgroup.subtree_control` 时可能 panic，升级到 v0.1.27+。合并前的构建日志里模块名
显示为 `droid_lkm_cg`。

## 5. Docker 起不来：`failed to create NAT chain DOCKER`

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

## 6. `/proc/<pid>/ns` 列表里没有 `pid`/`user`/`ipc`，也没有 `NSpid`

内核以 `CONFIG_PID_NS=n`（或 `CONFIG_USER_NS=n` / `CONFIG_IPC_NS=n`）构建时，
procfs 会把对应条目从 `ns_entries[]` 里编译掉，`fs/proc/array.c` 的
`NSpid:`/`NStgid:` 也包在 `#ifdef CONFIG_PID_NS` 里。`droidspaces_core` 会发布
真实的命名空间对象，并让这些缺失的符号链接可以按名字解析
（`stat /proc/<pid>/ns/pid` 可用，沙箱能正常启动），但不修改内核镜像就无法
把它们加进目录枚举，也无法恢复 `NSpid`。容器工具应按路径查找，不要依赖
readdir 或 `NSpid`。
