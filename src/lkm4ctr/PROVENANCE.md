# lkm4ctr sources (vendored)

Imported from <https://github.com/cyanmint/lkm4ctr>, branch `lkm4ctr`,
commit `d033555d2d7f9c302b45d787ebcbbe9faed434fc` (2026-10-19).

This directory is the whole upstream tree. `vendor/` and `glue/` already carry
the changes this repository used to keep as `patches/0001..0011`; those patches
were applied once at import and the `patches/` directory is gone. Nothing is
cloned or patched at build time.

License: see `copying.txt`.

- `vendor/kernel/` and the other vendored subsystem copies come from Linux,
  **GPL-2.0-only**.
- `glue/` and the rest of `vendor/` are part of lkm4ctr, GPL-2.0 (see
  `copying.txt`).
