## v0.2.0 - 2026-12-24

### 新增

- **在 `CONFIG_USER_NS=n` 的厂商内核上模拟 idmapped mount（`:owner` 绑定挂载）。**
  挂载 shim 补全 VFS 路径（`inode_permission`、`security_inode_permission`、
  `inode_owner_or_capable`、setattr/chown、`generic_fillattr`），`stat` 显示映射后
  的 uid，`droidspaces check` 的 Owner-mapped bind mounts 通过。
  - `idmap_unlock_fs`（默认 `f2fs,ext4`）：文件系统本身不带 `FS_ALLOW_IDMAP` 时
    补上该标志，已带的保持原样，卸载时恢复；状态见 diagfs 的 `idmap` 节点，
    说明见 `docs/IDMAP-UNLOCK.md`。
- **在 `CONFIG_PID_NS=n` 的厂商内核上补全 `/proc/<pid>/ns` 视图。**
  `/proc/<pid>/status` 注入 `NSpid` 行；补出 `pid_for_children` 条目；
  `readdir` 枚举合成的 `pid` / `ipc` / `user` 命名空间项；合成的 ns dentry
  缓存为稳定 inode（nsfd/pidfd 保持有效）。

### 修复

- **devtmpfs**：CFI 绕过不可用时不再注册 `devtmpfs` 类型；已打掉
  `report_cfi_failure` 时同样视为绕过成功；`action.sh` 与 `droidspaces check`
  改为实际验证挂载，不再只看是否注册。
- **网络命名空间**：新建 netns 归到调用者的 userns（修复非特权容器挂 sysfs 报 EPERM）。
- **vendored user namespace**：模拟 `setgroups`；set-id 后保留 capabilities；
  规避未解析的 `cap_clear` 符号；`security_inode_killpriv` 改为运行期解析。
- **5.10 构建**：`mnt_idmapping.h` 的 include 加版本保护（5.12 以下可编译）。
- **ABI**：5.15 兜底表按 android13 / android14 分支拆分；QEMU 6.12 VM 测试
  跳过内核不支持的 pidfd ns ioctl。
- **发布元数据**：release 元数据提交改用 misaka5202 身份；PR #12 署名。

### 变更

- 同步清理后的文档（用法、故障排查、合并后的 Anland 指南）与英文源码注释。
- 移除 `.github/ISSUE_TEMPLATE/`。

---

## 0.2.0 - 2026-12-24

### Added

- Emulated idmapped mounts (`MOUNT_ATTR_IDMAP`, `:owner` binds) on kernels built
  without `CONFIG_USER_NS`: a mount shim completes the VFS paths
  (`inode_permission`, `security_inode_permission`, `inode_owner_or_capable`,
  setattr/chown, `generic_fillattr`), so `stat` reports mapped uids and
  `droidspaces check` passes Owner-mapped bind mounts.
  - `idmap_unlock_fs` (default `f2fs,ext4`): sets `FS_ALLOW_IDMAP` on a
    filesystem type that lacks it, leaves native ones untouched, restores on
    unload; state is reported by the diagfs `idmap` node and documented in
    `docs/IDMAP-UNLOCK.md`.
- Procfs view on `CONFIG_PID_NS=n` kernels: `NSpid` lines injected into
  `/proc/<pid>/status`, a synthesized `pid_for_children` entry, `readdir`
  enumeration of the synthesized `pid` / `ipc` / `user` namespace entries, and
  synthesized ns dentries cached as stable inodes so nsfd/pidfd stays valid.

### Fixed

- devtmpfs is not registered when the CFI bypass is unavailable, and a patched
  `report_cfi_failure` now counts as a successful bypass; the doctor verifies
  the actual mount instead of trusting registration.
- New network namespaces are re-homed to the caller's userns (unprivileged
  sysfs mounts no longer fail with EPERM).
- vendored user namespaces: setgroups emulation, capabilities retained after
  set-id, unresolved `cap_clear` avoided, `security_inode_killpriv` resolved at
  runtime.
- 5.10 build: guard the `mnt_idmapping.h` include for pre-5.12 kernels.
- ABI: 5.15 fallback table split by android13/android14 branch; QEMU 6.12 VM
  tests skip pidfd ns ioctls the kernel does not implement.
- Release metadata commits use the misaka5202 identity; PR #12 credited.

### Changed

- Synced the cleaned docs (usage, troubleshooting, merged Anland guide) and
  English source comments.
- Dropped `.github/ISSUE_TEMPLATE/`.
