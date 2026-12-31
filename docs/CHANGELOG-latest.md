## v0.2.4 - 2026-12-31

### 修复

- **模拟 user namespace 中的 chroot(2)**：内核无 `CONFIG_USER_NS` 时，
  shadow hook `chroot` 系统调用，在调用者处于模拟 user namespace 时用该
  namespace 重做路径查找与权限检查（Firefox 内容沙箱报
  `sandbox chroot: EPERM`，#18）。`user_path_at_empty`/`user_path_at`、
  `path_put`、`inode_permission`、`set_fs_root`、`security_path_chroot`
  改为运行期解析，6.12 上没有 `user_path_at_empty` 时改用
  `user_path_at()`。
- **procfs id-map 文件的存在性检查**：`access(2)` / `faccessat(2)` /
  `faccessat2(2)` 现在把合成的 `setgroups` / `uid_map` / `gid_map` /
  `projid_map` 文件报告为存在（`X_OK` 返回 `EACCES`），而不再返回
  `ENOENT`，与 open fallback 的行为一致。修复 Chromium 凭据沙箱跳过
  `setgroups=deny` 写入、随后 gid_map 写入 EPERM 的问题（#19）。

### 变更

- VM 测试新增 `userns-chroot`（新 user namespace 内 chroot）与
  `userns-idmap-access`（对 id-map 文件做 access/faccessat/faccessat2）。
- CI：`make_matrix.py` 将 `all` 展开为完整 KMI 列表。

---

## 0.2.4 - 2026-12-31

### Fixed

- chroot(2) inside an emulated user namespace: shadow-hook the chroot
  syscall and re-run the lookup/permission steps against the task's own
  user namespace when the kernel was built without `CONFIG_USER_NS`
  (Firefox content sandbox dies with `sandbox chroot: EPERM`, #18).
  Kernel helpers (`user_path_at_empty`/`user_path_at`, `path_put`,
  `inode_permission`, `set_fs_root`, `security_path_chroot`) are resolved
  at runtime, with `user_path_at()` picked on 6.12 where
  `user_path_at_empty` was dropped.
- Procfs id-map existence checks: `access(2)`/`faccessat(2)`/
  `faccessat2(2)` now report the fabricated `setgroups`/`uid_map`/
  `gid_map`/`projid_map` files as present (`EACCES` for `X_OK`) instead of
  `ENOENT`, matching what the open fallback serves. Fixes Chromium's
  credentials sandbox skipping `setgroups=deny` and failing its gid_map
  write with EPERM (#19).

### Changed

- VM tests: new `userns-chroot` (chroot inside a fresh user namespace) and
  `userns-idmap-access` (access/faccessat/faccessat2 on the id-map files).
- CI: `make_matrix.py` expands `all` to the full KMI list.
