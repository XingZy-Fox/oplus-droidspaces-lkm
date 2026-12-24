## v0.2.1 - 2026-12-24

### 修复

- **idmapped mount**：挂载 shim 的 `fget_raw` 改为运行期解析，不再作为未定义
  符号链接；内核不导出该符号时模块仍能加载，shim 返回 `-EOPNOTSUPP`。
- **cgroup limits**：`cpu.max` / `pids.max` 读取显示实际生效值（无限制时为
  `max`）；`ctl_walk_tasks` 只统计完整遍历——缺迭代符号报 `-ENOSYS`，截断的
  遍历不会拉低 CPU 记账，遍历不完整时 pids 计数器保持未知而不是按错误的限制执行。
- **shadow kretprobe**：`maxactive` 提高到 512，漏掉的返回路径不再泄漏模块引用。

### 变更

- VM 测试在进程退出后检查信号量值前等待异步 `SEM_UNDO` 生效。

---

## 0.2.1 - 2026-12-24

### Fixed

- idmapped mounts: the mount shim resolves `fget_raw` at runtime instead of
  linking against it; the module now loads on kernels that do not export the
  symbol, and mount_setattr returns `-EOPNOTSUPP` until the hook is active.
- cgroup limits: `cpu.max` and `pids.max` reads show the effective values
  (`max` when unlimited); task walks count only complete walks - a missing
  iterator symbol is reported as `-ENOSYS`, a truncated walk never lowers the
  CPU billing, and an incomplete walk leaves the pids counter unknown instead
  of enforcing a wrong limit.
- shadow kretprobe `maxactive` raised to 512 so a missed return path no
  longer leaks module references.

### Changed

- VM test waits for the asynchronous `SEM_UNDO` before checking the semaphore
  value after process exit.
