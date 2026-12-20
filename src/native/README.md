# native/ - kernel-derived sources

These trees are derived from Linux kernel code or from upstream LKM projects
(see each subdirectory's `ORIGIN` / `PROVENANCE.md` and `copying.txt`). They are
kept here, maintained and trimmed by this repository, not mirrored from upstream:

| Directory | Origin | Used by |
|---|---|---|
| `lkm4ctr/` | cyanmint/lkm4ctr (GPL-2.0), which vendors Linux kernel subsystem code | `droidspaces_core` |
| `userns/` | Linux PID/IPC namespace sources | historical port, kept for reference |
| `netfilter/` | Linux netfilter helpers | historical port, kept for reference |
| `devtmpfs/` | Linux devtmpfs | historical port, kept for reference |
| `compat/` | Linux/Android version shims | historical port, kept for reference |

License: GPL-2.0. Kernel-derived files keep their original SPDX and copyright
headers; do not remove them when refactoring.
