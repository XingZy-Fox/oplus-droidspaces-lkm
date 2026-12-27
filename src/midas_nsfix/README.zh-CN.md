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

在 `android_vh_cpufreq_acct_update_power` vendor hook 的 tracepoint 上加包装器。
加载时扫描 tracepoint probe 列表，找出函数地址位于 `oplus_bsp_midas*` 模块内的
回调，用导出的 tracepoint API 注销它，并注册 `mnsf_cpufreq_wrapper`。包装器在
`current` 或被记账任务 `p` 处于非初始 PID namespace 时跳过厂商回调；否则用原
`data` 指针调用原回调。

之前尝试过 kprobe `find_task_by_vpid()`，但 timer tick 打断 lkm4ctr 的 kretprobe
trampoline 时，内核的 kprobe 重入路径会跳过 pre_handler：lkm4ctr 给每个 shadow
hook 都装了 kretprobe，其返回处理路径会设置 per-CPU 的 `current_kprobe` 标记。
tracepoint 由迭代器直接调用，不受该状态影响。

回调归属用 `within_module()`（`module.h` 里的 `static inline`，在编译期解析
`struct module` 布局）。`mnsf_layout_ok()` 在挂钩前用本模块自己的两个地址和合理的
代码段大小自校验，校验不过就拒绝加载，避免认错回调。见
[风险与限制](#风险与限制)。

## 干跑（首次安装预检）

`mnsf_activate=0` 会加载模块但**不替换回调**：

```sh
insmod midas_nsfix.ko mnsf_activate=0
```

它仍会校验 `struct module`、解析 `oplus_bsp_midas`、检查其回调是否已注册在
cpufreq vendor hook 上，并导出结果。没有任何行为被改变，适合在未验证的设备上
先回答“这里能用吗”。模块保持加载且可卸载。

不用卸载就能读状态：

```sh
P=/sys/module/midas_nsfix/parameters
cat $P/mnsf_active       # 1 = 包装器已安装，0 = 干跑/未激活
cat $P/mnsf_probe_ok     # 1 = tracepoint 上找到了 oplus_bsp_midas 回调
cat $P/mnsf_layout_valid # 1 = struct module 布局自校验通过
cat $P/mnsf_driver       # 绑定的模块名，尚未加载则为 "(none)"
cat $P/mnsf_hits         # 容器任务被跳过的回调次数（近似）
cat $P/midas_prefix      # 回调所属模块名前缀（默认 oplus_bsp_midas）
cat $P/mnsf_resolve_left # 兼容保留参数（始终为 0）
```

模块包已接好线：开机前 `touch <模块目录>/midas_nsfix_dryrun` 会以
`mnsf_activate=0` 加载；`action.sh doctor` 会打印同样的状态，并给出一行机器可读的
`mnsf_status ...`。默认（`mnsf_activate=1`）行为不变。

## 为什么不重新编译 `oplus_bsp_midas.ko`

那条路需要厂商模块源码、与运行内核一致的符号 CRC，还要替换 `vendor_dlkm` 里的
模块，或者 `rmmod` 一个系统可能正在使用的厂商模块。tracepoint 包装器全都不
需要，而且能跨 OTA。源码级修复才是长期解：[OnePlusOSS/android_kernel_modules_and_devicetree_oneplus_sm8750
PR #11](https://github.com/OnePlusOSS/android_kernel_modules_and_devicetree_oneplus_sm8750/pull/11)
在返回后判空，并把 `task->comm` 的拷贝移进同一个 `rcu_read_lock()`。本模块给已经
编好的厂商模块补上判空保护。

## 为什么只跳过非初始 PID namespace 任务

预编译的厂商回调无法从外部改成安全的 pid 查找，因此包装器对非初始 PID
namespace 中的任务跳过该回调，宿主任务仍调用原回调。宿主统计保持不变；容器任务
在厂商源码级修复出现前会丢失 midas 的 cpufreq 统计。对所有任务都跳过也能止住
崩溃，但会连宿主统计一起丢掉，没有必要。

## 风险与限制

### `struct module` 布局不一致

`within_module()` 是读取 `struct module` 布局字段的 `static inline`。模块按 DDK
头文件编译，设备运行的是厂商自己的内核；厂商补丁（例如部分设备的
`CONFIG_MODULE_SCMVERSION=y`）可能改变这些偏移。

偏移错了就会分错回调。假阴性只是不替换厂商回调（崩溃仍在）；假阳性可能把其他
tracepoint 回调误判为属于 midas 模块而注销。`mnsf_layout_ok()` 在替换回调前守这
一关。它无法证明布局逐字节一致——部分偏移的结构仍可能蒙混过关——所以它是绊线
而不是证明。结果记录在 `mnsf_layout_valid`。

大小字段跟随编译头文件的布局：6.4 之前读 `core_layout`，6.4 起读 `mem[MOD_TEXT]`。
因此守门代码能在所有支持的 KMI 上编译；运行时绊线决定它是否成立。

### `oplus_bsp_midas` 编进 vmlinux

`mnsf_resolve_midas()` 遍历模块链表。若驱动是内建而不是模块，链表里没有它，查找
失败，模块照样加载，什么也不重定向。没有报错——崩溃照旧。内建的 midas 无法从模块
侧处理，除非用别的办法知道它的代码范围。检查 `/proc/modules` 里是否有
`oplus_bsp_midas`；出货的一加版本是作为模块加载的。

### 内核未导出 tracepoint API

模块需要 `__tracepoint_android_vh_cpufreq_acct_update_power`、
`tracepoint_probe_register` 和 `tracepoint_probe_unregister`。如果某个厂商内核
缺少其中任一个，模块会因未知符号而加载失败；不提供 kprobe 兜底，因为 kprobe
在重入窗口里本来就会被跳过。

### 厂商调用点

包装器只要发现 `current` 或 `p` 在初始 PID namespace 之外就跳过厂商回调，因此
不依赖厂商去查哪个任务。宿主上两者都在初始命名空间，原回调照常运行。保持
`midas_prefix` 尽量窄，并在改变 `oplus_bsp_midas` 的 OTA 后重新核对本文档。

### 厂商在 RCU 解锁后读取 `task->comm` 的问题仍在

源码级修复还把 `strncpy()` 移到了 `rcu_read_lock()` 里面；当前厂商代码先解锁再用
返回的任务。本模块从外部修不了这个顺序。容器任务现在直接跳过回调，但宿主路径
仍有厂商的加锁顺序问题；源码级修复才是干净的长期方案。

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

如果卸载模块时能复现崩溃、加载后不再崩溃，说明包装器生效。容器进程持续被 tick
记账时，`mnsf_hits` 应当增长。

## 先例

- [OnePlusOSS/android_kernel_modules_and_devicetree_oneplus_sm8750 PR #11](https://github.com/OnePlusOSS/android_kernel_modules_and_devicetree_oneplus_sm8750/pull/11)：
  源码级修复（判空 + 移进 RCU）。
- [mali_nsfix](../mali_nsfix/README.zh-CN.md)：Mali `find_get_pid()` 同类问题的
  相同交付方式，包括布局绊线和干跑约定。
