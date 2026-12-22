# Owner-mapped idmapped mounts

Droidspaces maps the owning Android uid (`ui-0` / `system`) to container
root for many bind mounts. `mount_setattr(2)` with `MOUNT_ATTR_IDMAP` needs
the parent userns to carry `FS_ALLOW_IDMAP`. Stock GKI does not set that
flag on `f2fs` or `ext4`, so bind mounts leak "Permission denied" to
unprivileged containers.

This module re-applies `FS_ALLOW_IDMAP` to the filesystem types listed in
`idmap_unlock_fs` at load time.

## Behaviour

- Applied only on kernels that know `FS_ALLOW_IDMAP` (Linux 5.12 .. 6.2).
  Older or newer kernels load normally and report `supported: no`.
- Skipped when the vendor already ships an idmap-capable userns core
  (`vns_native_userns_core_available()`); the mounts work natively there.
- Each type is looked up with `get_fs_type()` and the module-reference it
  takes is kept until unload.
- The flag word `fs_flags` of the `file_system_type` is normally read-only.
  The module resolves `set_memory_rw` (through `shadow_hook_resolve`) to
  make the page writable, sets `FS_ALLOW_IDMAP`, and deliberately leaves
  the page writable: restoring it would fault the next registry write.
- On unload the original flags are written back for every type that was
  patched here. Types that already had the flag are never touched.

## Module parameter

```
idmap_unlock_fs=f2fs,ext4
```

Comma-separated filesystem names. Unknown names are logged and ignored.
Default is `f2fs,ext4`.

## Status

```
cat /data/misc/droidspaces/lkm4ctr/diag/idmap
```

Sample output:

```
idmap unlock
  active:        1
  configured:    1
  set_memory_rw: 1/0
  patched:       2
  [f2fs] found=1 native=0 patched=1 old_flags=0x0 now_flags=0x20
  [ext4] found=1 native=0 patched=1 old_flags=0x0 now_flags=0x20
```

`patched: 0` with `active: 1` means every configured type was already
idmap-capable (native) or missing from the running kernel.

## Safety

- A wrong offset would only corrupt the referenced `file_system_type`;
  the module logs `set_memory_rw` resolution and refuses to write when the
  page cannot be made writable.
- Reloading the module after a failed attempt is safe: `attempted` is
  reset on unload.
- Kernels with `CONFIG_STRICT_KERNEL_RWX` still allow this through
  `set_memory_rw`; if that symbol is not exported the module reports
  `set_memory_rw: 0/0` and skips the patch.
