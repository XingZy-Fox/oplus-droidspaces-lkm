#!/usr/bin/env python3
"""gen_release_meta.py - generate update.json and CHANGELOG-latest.md after a release

Why it is needed
==========
KernelSU's update dialog reads two things:

  1. the updateJson URL in module.prop -> versionCode / zipUrl of that JSON
  2. the changelog URL in the same JSON     -> that text

Maintaining them by hand went wrong twice:

  * versionCode digit mismatch. build.yml wrote `date +%Y%m%d%H%M` into the package (12 digits,
    e.g. 202611170004) while update.json had a hand-written 10-digit value (2026111700). Numerically
    2 billion < 202 billion, so KernelSU considered the installed version newer and never prompted.
  * changelog pointed at the whole CHANGELOG.md (64 KB, all versions), a wall of text in the dialog.

This script takes both from the **build output** instead of hand-writing them:

  versionCode  <- dist/version-code.txt (written by build.yml when packaging, identical to the one inside)
  version      <- tag
  zipUrl       <- built from the tag (the asset name is fixed in build.yml)
  changelog    <- the tag's section cut from CHANGELOG.zh-CN.md / CHANGELOG.md

Usage
====
    python3 scripts/gen_release_meta.py --version v0.1.23 --dist dist

Run from the repository root. Rewrites update.json and docs/CHANGELOG-latest.md in place.
"""

import argparse
import json
import re
import sys
from pathlib import Path

REPO = "misaka5202/droidspaces-lkm"
BRANCH = "master"
PACKAGE_PREFIX = "droidspaces-lkm-arm64"


def extract_entry(changelog: Path, version: str) -> str:
    """Cut the content from `## <version>` up to the next `## ` of a CHANGELOG."""
    if not changelog.exists():
        return ""
    text = changelog.read_text(encoding="utf-8", errors="replace")
    lines = text.split("\n")

    # There are two heading shapes, one per changelog:
    #     docs/CHANGELOG.zh-CN.md  -> "## v0.1.28"        (with v)
    #     docs/CHANGELOG.md        -> "## 0.1.28 - 2026-11-20" (no v, with date)
    #
    # Matching the given version verbatim meant --version v0.1.28 never matched
    # the English file: CHANGELOG-latest.md, which update.json points to, silently lost
    # the whole English part and the KernelSU update dialog showed only Chinese. Try with and without v.
    bare = version[1:] if version.startswith("v") else version
    patterns = [rf"^##\s+{re.escape(v)}(\s|$|—|-)"
                for v in dict.fromkeys([version, bare, "v" + bare])]

    start = None
    for i, line in enumerate(lines):
        if any(re.match(p, line) for p in patterns):
            start = i
            break
    if start is None:
        return ""

    end = len(lines)
    for i in range(start + 1, len(lines)):
        if lines[i].startswith("## "):
            end = i
            break

    entry = "\n".join(lines[start:end]).rstrip()
    # strip trailing separators and pointers such as "see the full log at ..."
    entry = re.sub(r"\n---\s*\n.*$", "", entry, flags=re.S)
    return entry.rstrip()


def main() -> int:
    ap = argparse.ArgumentParser(description=__doc__,
                                 formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--version", required=True,
                    help="发布 tag，例如 v0.1.23")
    ap.add_argument("--dist", type=Path, default=Path("dist"),
                    help="构建产物目录，需含 version-code.txt")
    ap.add_argument("--repo-root", type=Path, default=Path("."))
    ap.add_argument("--dry-run", action="store_true")
    ap.add_argument("--allow-missing-changelog", action="store_true",
                    help="CHANGELOG 缺少当前版本时仍生成占位 CHANGELOG-latest.md 并发布")
    args = ap.parse_args()

    root = args.repo_root.resolve()
    version = args.version

    # ---- versionCode: must be identical to the one inside the package ----
    vc_file = args.dist / "version-code.txt"
    if not vc_file.exists():
        sys.exit(f"  找不到 {vc_file}。build.yml 打包时应写入它；"
                 f"没有这个文件就无法保证 update.json 与包内 versionCode 一致。")
    raw = vc_file.read_text(encoding="utf-8", errors="replace").strip()
    if not re.fullmatch(r"\d{8,14}", raw):
        sys.exit(f"  {vc_file} 内容不是纯数字时间戳: {raw!r}")
    version_code = int(raw)

    # KernelSU's Module.kt declares versionCode as Kotlin Int and Downloader.kt
    # parses it with .toInt(). Above Integer.MAX_VALUE, .toInt() throws
    # NumberFormatException and the update check fails: "updates never arrive".
    # zram-lkm uses 8 digits (20261119) and works; this repository once used 12 digits
    # (202611170004), so it never worked.
    INT32_MAX = 2**31 - 1
    if version_code > INT32_MAX:
        sys.exit(f"  versionCode {raw} = {version_code:,} 超出 int32 "
                 f"(Integer.MAX_VALUE = {INT32_MAX:,})。"
                 f"KernelSU 的 .toInt() 会抛 NumberFormatException，"
                 f"更新检查会完全失败。build.yml 应生成 YYYYMMDDnn 形式。")
    if version_code <= 0:
        sys.exit(f"  versionCode 必须为正数，实际 {version_code}")

    # ---- changelog: Chinese and English combined ----
    zh = extract_entry(root / "docs" / "CHANGELOG.zh-CN.md", version)
    en = extract_entry(root / "docs" / "CHANGELOG.md", version)

    if not zh and not en:
        if not args.allow_missing_changelog:
            sys.exit(f"  CHANGELOG.zh-CN.md 和 CHANGELOG.md 里都找不到 {version} 的条目。"
                     f"发版前先补 changelog。")
        print(f"  WARN: CHANGELOG 缺少 {version} 的条目，使用占位内容继续发布")
        latest = (f"# Changelog\n\n"
                  f"No changelog entry for {version} was found in "
                  f"docs/CHANGELOG.md or docs/CHANGELOG.zh-CN.md.\n\n"
                  f"---\n\n"
                  f"Full history: https://github.com/{REPO}/blob/{BRANCH}/docs/CHANGELOG.md\n")
    else:
        parts = []
        if zh:
            parts.append(zh)
        if en:
            parts.append("---\n\n" + en)
        latest = "\n\n".join(parts) + "\n"

    # ---- update.json ----
    manifest = {
        "version": version,
        "versionCode": version_code,
        "zipUrl": f"https://github.com/{REPO}/releases/download/{version}/"
                  f"{PACKAGE_PREFIX}-{version}.zip",
        "changelog": f"https://raw.githubusercontent.com/{REPO}/{BRANCH}/"
                     f"docs/CHANGELOG-latest.md",
    }

    latest_path = root / "docs" / "CHANGELOG-latest.md"
    manifest_path = root / "update.json"

    print(f"  version      = {version}")
    print(f"  versionCode  = {version_code}")
    print(f"  zipUrl       = {manifest['zipUrl']}")
    print(f"  changelog    = {manifest['changelog']}")
    print(f"  CHANGELOG-latest.md  {len(latest.encode())} 字节  "
          f"(中文 {'有' if zh else '无'} / 英文 {'有' if en else '无'})")

    if args.dry_run:
        print("  --dry-run，不写文件")
        return 0

    latest_path.write_text(latest, encoding="utf-8", newline="\n")
    manifest_path.write_text(
        json.dumps(manifest, indent=2, ensure_ascii=False) + "\n",
        encoding="utf-8", newline="\n")
    print(f"  已写入 {latest_path.name} 和 {manifest_path.name}")
    return 0


if __name__ == "__main__":
    sys.exit(main())
