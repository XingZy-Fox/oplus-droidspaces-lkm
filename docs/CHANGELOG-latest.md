## v0.2.2 - 2026-12-25

### 修复

- **idmapped mount**：通过 O_PATH 的 `/proc/<pid>` 目录 fd 相对打开 id-map 文件
  （`uid_map` / `gid_map` / `projid_map` / `setgroups`，例如 bubblewrap 的
  `openat(fd, "uid_map", ...)`）现在也会被合成；目录 fd 在所有支持的 KMI 上
  改用 `fget_raw()` 解析，修复 `bwrap: setting up uid map: No such file or
  directory`（#14）。
- **符号兼容（#15）**：`get_fs_type`、`inode_newsize_ok`、`notify_change`、
  `__break_lease` 改为运行期解析，不再作为未定义符号链接，内核不导出这些符号的
  厂商内核也能加载；解析出的函数通过 `__nocfi` 包装调用，避免 5.15 legacy
  Clang CFI 的间接调用 panic。

### 变更

- 模块包新增默认 `ko_switch` 模板（仅注释）；action 页面不再提示文件不存在，
  升级时保留用户已有的 `ko_switch`。
- VM 测试 `procns` 增加 dirfd 相对的 id-map 打开用例
  （`openat(dirfd, "uid_map" / "gid_map")`）。

---

## 0.2.2 - 2026-12-25

### Fixed

- idmapped mounts: id-map procfs files (`uid_map`, `gid_map`, `projid_map`,
  `setgroups`) opened relative to an O_PATH `/proc/<pid>` directory fd (for
  example bubblewrap's `openat(fd, "uid_map", ...)`) are now synthesized too;
  the directory fd is resolved with `fget_raw()` on every supported KMI,
  fixing `bwrap: setting up uid map: No such file or directory` (#14).
- Symbols (#15): `get_fs_type`, `inode_newsize_ok`, `notify_change` and
  `__break_lease` are resolved at runtime instead of being linked as undefined
  symbols, so the module loads on vendor kernels that do not export them. The
  resolved helpers are called through `__nocfi` wrappers to avoid legacy Clang
  CFI panics on 5.15 kernels.

### Changed

- Module package ships a default comment-only `ko_switch` template; the action
  page no longer reports the file as absent, and an existing user copy is
  preserved across upgrades.
- VM test `procns` now also covers dirfd-relative id-map opens
  (`openat(dirfd, "uid_map" | "gid_map")`).
