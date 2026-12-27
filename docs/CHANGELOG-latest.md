## v0.2.4 - 2026-12-27

### 新增

- **midas_nsfix**：新增独立模块，保护一加 `oplus_bsp_midas` 的
  `android_vh_cpufreq_acct_update_power` cpufreq 统计钩子，避免容器任务在非初始
  PID namespace 中被 timer tick 记账时因 `find_task_by_vpid()` 返回 NULL 而触发
  panic。支持干跑与模块开关。

### 修复

- **midas_nsfix**：改用 tracepoint 包装器替代 `find_task_by_vpid()` kprobe。
  timer tick 落在 lkm4ctr 的 kretprobe trampoline 内时，内核会走 kprobe 重入
  路径并跳过嵌套 kprobe 的 pre_handler，导致厂商回调在非初始 PID namespace 中
  解引用 NULL task；tracepoint 包装器对这类任务跳过厂商回调，宿主任务继续调用
  原回调，模块卸载时恢复原回调。

### 变更

- **发布流程**：CHANGELOG 缺少当前发布 tag 对应的条目时不再中止发布，而是生成
  占位 Release Notes 和占位 `CHANGELOG-latest.md`；`gen_release_meta.py` 新增
  `--allow-missing-changelog` 参数，默认仍保持严格报错行为。

---

## 0.2.4 - 2026-12-27

### Added

- `midas_nsfix`: standalone module protecting the OnePlus `oplus_bsp_midas`
  `android_vh_cpufreq_acct_update_power` cpufreq accounting hook from the
  NULL-task panic when a container process is accounted from a non-initial
  PID namespace. Supports dry-run and module switching.

### Fixed

- `midas_nsfix`: replaced the `find_task_by_vpid()` kprobe guard with a
  wrapper on the `android_vh_cpufreq_acct_update_power` tracepoint. A kprobe
  is skipped by the kernel's reentrant kprobe path when a timer tick lands
  inside an lkm4ctr kretprobe trampoline, allowing the vendor callback to
  dereference a NULL task in a non-initial PID namespace. The tracepoint
  wrapper skips the vendor callback for such tasks and keeps it for host
  tasks; the original callback is restored on module exit.

### Changed

- Release workflow: when the changelogs have no entry for the release tag,
  generate fallback release notes and a placeholder `CHANGELOG-latest.md`
  instead of aborting. `gen_release_meta.py` gains
  `--allow-missing-changelog`; the strict default behavior is unchanged.
