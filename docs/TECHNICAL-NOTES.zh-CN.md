# 技术说明：命名空间、钩子与安全

[English](TECHNICAL-NOTES.md) | **简体中文**

> README [第 8 节](../README.zh-CN.md#8-全覆盖)与[第 9 节](../README.zh-CN.md#9-安全说明)
> 的背景细节：为什么在 `CONFIG_USER_NS=n` 的厂商内核上命名空间与 cgroup 检查
> 都能通过，以及钩子可能以什么方式出错。

## 1. user namespace（`CONFIG_USER_NS=n`）

`lkm4ctr` 自己带了一份 `user_namespace` 实现，要让它真正可用需要**三个修复
叠加**，少任何一个都只会得到一个"检查全绿但用不了"的半成品：

1. **暴露 `/proc/<pid>/ns/user`**（`src/native/lkm4ctr/glue/vendor_kernel_procfs.c`）。
   发布符号链接只是做了一半：`nsfs_evict()` 会无条件解引用 `ns->ns.ops`，而内核
   静态的 `init_user_ns` 在 `CONFIG_USER_NS=n` 时没有 ops 初始化器。只加 procfs
   条目的补丁会在该命名空间第一次被销毁时把内核打崩。所以补丁先照
   `kernel/pid_namespace.c` 处理 `init_pid_ns` 的方式给 init 命名空间装上
   `vns_userns_operations`。

2. **修正 mount namespace 的归属**（`src/native/lkm4ctr/glue/vendor_kernel_syscalls.c`）。
   `CONFIG_USER_NS=n` 时 `get_user_ns()` 被编成 `return &init_user_ns`，忽略参数。
   `copy_mnt_ns()` 用它来钉住新 mount namespace 的属主，于是在子 userns 里创建出来
   的 mount namespace 仍然"属于" init —— `may_mount()` 随即对所有挂载返回 EPERM。

3. **修正 `mount_capable()`**（同一个文件）。同一个 `get_user_ns()` bug 让
   `alloc_fs_context()` 把 `fc->user_ns` 设成了 init。tmpfs / proc / ramfs 都带
   `FS_USERNS_MOUNT`，于是走 `ns_capable(fc->user_ns, ...)` 分支失败。bind mount
   不经过这个检查 —— 这也正是修完第 2 项后 bind 能用、tmpfs 还不行的原因。

三项都到位后，6.1.157 厂商内核上：`unshare -Ur` 能映射 root，`uid_map`/`gid_map`
接受 65536 的范围，tmpfs / proc / bind 挂载全部成功 —— 宿主机和 Droidspaces
容器内都一样。

> [!NOTE]
> `/proc/<pid>/ns/user` 响应的是**按名查找**而不是目录枚举：`ls /proc/self/ns/`
> 看不到它，但 `stat` / `access` 会成功。这正是 Droidspaces 实际使用的探测方式。

## 2. NET_NS 与 CGROUP_NS

另外两个 namespace 是**相反**的问题：内核本来就支持，是 lkm4ctr 把它们 stub 掉了。

| namespace | 修复前 | 修复后 |
|-----------|--------|--------|
| `NET_NS` | `unshare -n` 静默保持调用方的 ns；`--net=macvlan` 报 "could not create eth0" | 真实 netns，`--net=macvlan` 可用 |
| `CGROUP_NS` | `unshare -C` 保持调用方的 ns | 真实 cgroup namespace |

原实现给 `copy_net_ns` 传 `flags & ~CLONE_NEWNET`，而 `vns_copy_cgroup_ns` 直接忽略
flags。这两处都是**刻意的**：真实 `copy_net_ns` 路径曾导致 percpu_counters 链表
损坏。这两个函数开头都是 `inc_ucount(user_ns)`，它会沿 `ns->ucounts` 走并改全局
哈希表 —— 而 vendored user_namespace 不参与那套记账，dmesg 里的
`dec_rlimit_ucounts` 下溢警告正是同一个错配。改传真实 `init_user_ns`
（`CONFIG_USER_NS=n` 的内核自己在这些调用点用的就是它），就把 vendored ns 完全
排除在外，原生实现随即正常工作。

## 3. cgroup 限制

`--cpus` 和 `--pids-limit` 是两项无法靠开关配置补上的能力：`CONFIG_CFS_BANDWIDTH=n`
和 `CONFIG_CGROUP_PIDS=n` 时代码路径在编译期就被删掉，没有可"打开"的东西。
`cpu` 与 `pids` 组件改为仿真语义。

Droidspaces 还要求 `/proc/sys/kernel/sched_cfs_bandwidth_slice_us` 存在，而这个
sysctl 是 `CONFIG_CFS_BANDWIDTH` 保护下注册的，config=n 时内核根本不建。模块用
`register_sysctl()` 真的注册了一张同形状的表（0644、`proc_dointvec_minmax`、
默认 5000），所以那个路径可读可写，不是靠伪造 stat 骗过检查。

## 4. 安全说明

- `mount_capable` 只对带 `FS_USERNS_MOUNT` 的文件系统做补正。内核刻意排除在
  user namespace 之外的文件系统仍然要求全局 `CAP_SYS_ADMIN`，容器内 root 挂不了。
- cgroup 限额模块对它跟踪的每个 cgroup 都持引用，cgroup 不会在脚下被释放。
  `cgroup_rmdir` 探针只做标记，真正的回收在工作队列里做，那里才能
  `synchronize_rcu()`。
- `lkm4ctr` 靠改写函数入口的 inline 跳转来重定向，不再用 kprobe 陷阱。
  被覆盖的指令搬到目标附近的 trampoline 里执行，所以 4 字节 `b` 就够；
  kprobe 只在近址分配失败时兜底。
- `droidspaces_core` 的 devtmpfs 组件会改写内核文本里的 `device_add`/`device_del`。
  它的 inline hook 引擎拒绝跨函数边界的窗口、拒绝无法重定位的指令，并且只清除
  恢复点所在页的 BTI 守卫属性、卸载时还原。它创建设备节点时，驱动没给 mode
  就用 `0600` + root。合并构建默认使用 `devtmpfs_probe=2`（不装钩子），`service.sh`
  仍显式传这个值。
- 模块参数全部是 `0444`，运行期不可写。
- `droidspaces_core` 的 pids 组件 kprobe 处理器在原子上下文执行，绝不能睡眠。
  v0.1.27 去掉了该路径上最后一处睡眠调用（subtree_control 上的
  `kernfs_find_and_get`）；memory 是否启用的判断改为 `spin_lock_irqsave` 保护的
  原子观测表。旧版本若打出
  `BUG: scheduling while atomic ... ctl_subtree_pre [droidspaces_core]`，升级即可。
- `mali_nsfix` 装钩子前会自校验 `struct module` 布局（错位会把无关的
  `find_get_pid` 调用也重定向掉），且运行期不解析任何符号；校验不过直接拒绝加载。
