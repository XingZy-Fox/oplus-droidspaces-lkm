# midas_nsfix

[English](README.md) | **简体中文**

避免一加 `oplus_bsp_midas` 的 cpufreq 统计钩子在非初始 PID 命名空间记账时，
把 `find_task_by_vpid()` 返回的 NULL 直接解引用而导致崩溃。

## 问题

`oplus_bsp_midas` 把 `midas_record_task_times()` 注册到
`android_vh_cpufreq_acct_update_power` vendor hook 上。该钩子由调度器/cpufreq
记账路径（timer tick）调用。遇到尚未进入统计表的进程时，该模块的两种已知实现
（`v1_gki` 与 `v2`）大致是这样：

```c
entry->id[ID_PID]  = task_pid_nr(p);
entry->id[ID_TGID] = task_tgid_nr(p);     /* 初始 PID 命名空间的值 */

rcu_read_lock();
task = find_task_by_vpid(entry->id[ID_TGID]);  /* 在调用者当前 ns 里解析 */
rcu_read_unlock();
strncpy(entry->tgid_name, task->comm, TASK_COMM_LEN);   /* NULL 解引用 */
```

- `vendor/oplus/kernel/cpu/midas/v1_gki/midas_ioctl.c` 的
  `update_or_create_entry_locked()`；
- `vendor/oplus/kernel/cpu/midas/v2/midas_cpu.c` 的 `update_entry_locked()`。

`task_tgid_nr(p)` 永远是**初始** PID 命名空间里的 pid，而
`find_task_by_vpid()` 按 `task_active_pid_ns(current)` 解析。tick 给 Droidspaces
容器进程记账时，`current` 处在非初始 PID 命名空间：全局 tgid 不是该命名空间认识
这个任务的 pid，查找返回 NULL，下一行直接解引用。一加设备加载该厂商模块后，只
要启动容器进程就会走到这条路径。Android 自己的进程不受影响，因为对它们而言两
个值指向同一任务。

## 修复

kprobe `find_task_by_vpid()`。若返回地址落在名字以 `oplus_bsp_midas` 开头的模块
里，就把调用重定向到一个直接返回 `current->group_leader` 的替代函数：

```c
return current->group_leader;
```

cpufreq 记账钩子运行在本 CPU tick 正在记账的任务——`current`——的上下文里，厂商
传入的是 `task_tgid_nr(p)`。这个 tgid 指的就是 `current` 的组长，也正是厂商在宿主
机上会查到的任务。因此对 midas 调用者无条件重定向不需要判断命名空间：对 Android
是 no-op，对容器就是修复。返回的指针由运行中的任务引用，不可能为 NULL，所以厂商的
解引用不再依赖 pid 查找是否成功，也不再依赖它读取 `task->comm` 前已经退出的 RCU
临界区。

不引用厂商模块的任何符号，只匹配它的模块名；厂商模块内部函数改名（OTA）不影响
重定向。也不新增任何内核符号导入：`current` 与 `group_leader` 本就在调度器状态里。

调用者归属用 `within_module()`（`module.h` 里的 `static inline`，在编译期解析
`struct module` 布局）。`mnsf_layout_ok()` 在挂钩前用本模块自己的两个地址和合理的
代码段大小自校验，校验不过就拒绝加载，避免认错调用者。见
[风险与限制](#风险与限制)。

## 干跑（首次安装预检）

`mnsf_activate=0` 会加载模块但**不挂钩**：

```sh
insmod midas_nsfix.ko mnsf_activate=0
```

它仍会校验 `struct module`、注册并立即注销一个针对 `find_task_by_vpid()` 的
kprobe 来证明挂钩点存在、在存在时解析 `oplus_bsp_midas`，并导出结果。没有任何
行为被改变，适合在未验证的设备上先回答“这里能用吗”。模块保持加载且可卸载。

不用卸载就能读状态：

```sh
P=/sys/module/midas_nsfix/parameters
cat $P/mnsf_active       # 1 = kprobe 已挂，0 = 干跑/未挂
cat $P/mnsf_probe_ok     # 1 = find_task_by_vpid 探针注册成功
cat $P/mnsf_layout_valid # 1 = struct module 布局自校验通过
cat $P/mnsf_driver       # 绑定的模块名，尚未加载则为 "(none)"
cat $P/mnsf_hits         # 加载以来被重定向的次数（近似）
cat $P/midas_prefix      # 调用者模块名前缀（默认 oplus_bsp_midas）
cat $P/mnsf_resolve_left # 剩余惰性查找次数（0 = 已放弃）
```

模块包已接好线：开机前 `touch <模块目录>/midas_nsfix_dryrun` 会以
`mnsf_activate=0` 加载；`action.sh doctor` 会打印同样的状态，并给出一行机器可读的
`mnsf_status ...`。默认（`mnsf_activate=1`）行为不变。

## 为什么不重新编译 `oplus_bsp_midas.ko`

那条路需要厂商模块源码、与运行内核一致的符号 CRC，还要替换 `vendor_dlkm` 里的
模块，或者 `rmmod` 一个系统可能正在使用的厂商模块。kprobe 全都不需要，而且能
跨 OTA。源码级修复才是长期解：[OnePlusOSS/android_kernel_modules_and_devicetree_oneplus_sm8750
PR #11](https://github.com/OnePlusOSS/android_kernel_modules_and_devicetree_oneplus_sm8750/pull/11)
在返回后判空，并把 `task->comm` 的拷贝移进同一个 `rcu_read_lock()`。本模块给已经
编好的厂商模块补上判空保护。

## 为什么不直接停用厂商钩子

完全跳过 `midas_record_task_times()`（或在当前任务处于非初始命名空间时提前返回）
也能止住崩溃，但是：

- 该钩子位于记账热路径，探测它会比只探测 pid 查找更频繁地触发陷阱；
- 会让所有容器进程静默丢掉厂商的统计。

重定向 `find_task_by_vpid()` 保留记账行为，只对相对少见的 pid 查找付代价。被重定向
的调用计入 `mnsf_hits`，可在设备上对照 `find_task_by_vpid` 的调用量评估新增开销。

## 风险与限制

### `struct module` 布局不一致

`within_module()` 是读取 `struct module` 布局字段的 `static inline`。模块按 DDK
头文件编译，设备运行的是厂商自己的内核；厂商补丁（例如部分设备的
`CONFIG_MODULE_SCMVERSION=y`）可能改变这些偏移。

偏移错了就会分错调用者。假阴性只是不重定向（崩溃仍在）；假阳性很危险：一个无关的
`find_task_by_vpid(nr)` 会拿到 `current->group_leader` 而不是它要查的任务，于是
`kill`、`waitid`、`pidfd_open` 等操作会作用在错误的任务上。`mnsf_layout_ok()` 在
挂钩前守这一关。它无法证明布局逐字节一致——部分偏移的结构仍可能蒙混过关——所以它
是绊线而不是证明。结果记录在 `mnsf_layout_valid`。

大小字段跟随编译头文件的布局：6.4 之前读 `core_layout`，6.4 起读 `mem[MOD_TEXT]`。
因此守门代码能在所有支持的 KMI 上编译；运行时绊线决定它是否成立。

### `oplus_bsp_midas` 编进 vmlinux

`mnsf_resolve_midas()` 遍历模块链表。若驱动是内建而不是模块，链表里没有它，查找
失败，模块照样加载，什么也不重定向。没有报错——崩溃照旧。内建的 midas 无法从模块
侧处理，除非用别的办法知道它的代码范围。检查 `/proc/modules` 里是否有
`oplus_bsp_midas`；出货的一加版本是作为模块加载的。

### 内核未开启 CONFIG_KPROBES

`register_kprobe` 不存在，模块加载时报 `Unknown symbol register_kprobe`。这个至
少看得见。

### 厂商调用点查询其他任务

重定向假设 midas 查询的是钩子正在记账的那个任务的 tgid；已检查的两个源码实现
（`v1_gki` 与 `v2`）正是如此。GKI 配置使用 tick 记账（未开启
`CONFIG_VIRT_CPU_ACCOUNTING_GEN`），所以记账任务就是 `current`；若某个厂商内核开启
了完整 vtime 记账，上下文切换时冲刷上一个任务也可能以 `p != current` 调用钩子，那时
重定向会记录 current 的名字而不是那个任务的（仍不会崩溃）。若未来某个厂商版本用
`find_task_by_vpid()` 查别的 pid，本模块会返回 `current` 的组长而不是那个任务。保持
`midas_prefix` 尽量窄，并在改变 `oplus_bsp_midas` 的 OTA 后重新核对本文档。

### 厂商在 RCU 解锁后读取 `task->comm` 的问题仍在

源码级修复还把 `strncpy()` 移到了 `rcu_read_lock()` 里面；当前厂商代码先解锁再用
返回的任务。本模块从外部修不了这个顺序。经本模块重定向后，拿到的是由记账任务引用
的存活组长，而不是 RCU 查找的结果，所以这条路径不再依赖查找结果能撑过
`rcu_read_unlock()`；但厂商的加锁顺序从原理上仍然不对，源码级修复才是干净的长期
方案。

### 计数是近似的

`mnsf_hits` 是各 CPU 无序列化自增的普通 `unsigned long`，并发命中会丢失。用来判断
量级即可，不要当精确计数。

### 尚未在真机上实测

本模块是依据公开的一加源码和上述复现路径编写的，这里还没有在一加 Ace 6（SM8750）
上实测。请先干跑，确认 `mnsf_probe_ok` / `mnsf_layout_valid` / `mnsf_driver`，再
挂钩并启动容器观察 `dmesg`。预期变化是：tick 不再在 `midas_record_task_times()` 里
panic；若没有，请附上 `mnsf_status` 行与相关 `dmesg`。

## 构建

与其他 `src/` 下的模块一样，按 DDK 内核树在树外构建：

```sh
make -C "$KDIR" M="$PWD" modules
```

## 测试

设备上先不挂钩加载：

```sh
insmod midas_nsfix.ko mnsf_activate=0
cat /sys/module/midas_nsfix/parameters/mnsf_probe_ok
cat /sys/module/midas_nsfix/parameters/mnsf_layout_valid
cat /sys/module/midas_nsfix/parameters/mnsf_driver
rmmod midas_nsfix
```

再挂钩加载，并在 Droidspaces 里运行容器：

```sh
insmod midas_nsfix.ko
cat /sys/module/midas_nsfix/parameters/mnsf_hits
dmesg | grep -E 'midas|BUG|Oops|Unable to handle' | tail
```

如果卸载模块时能复现崩溃、加载后不再崩溃，说明重定向生效。容器创建新进程时
`mnsf_hits` 应当增长。

## 先例

- [OnePlusOSS/android_kernel_modules_and_devicetree_oneplus_sm8750 PR #11](https://github.com/OnePlusOSS/android_kernel_modules_and_devicetree_oneplus_sm8750/pull/11)：
  源码级修复（判空 + 移进 RCU）。
- [mali_nsfix](../mali_nsfix/README.zh-CN.md)：Mali `find_get_pid()` 同类问题的
  相同交付方式，包括布局绊线和干跑约定。
