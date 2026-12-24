#!/usr/bin/env python3
"""verify_against_bootimg.py - verify with a user's boot.img whether the modules can load

Background
====
issue #The issue #2 reporter said v0.1.22 "Looks like not working" but only gave the action log
(which usually does not show the missing symbol). They also provided boot.img, which contains this kernel's
full export table; comparing against it shows directly what is missing.

This script makes that manual analysis repeatable:

    boot.img -> kernel -> __ksymtab_strings -> set of exported symbols
                                              |
    nm -u of each .ko  ---------------------> which symbols are missing

Usage
====
    # only extract the export table
    python3 scripts/verify_against_bootimg.py --bootimg boot.img --dump exports.txt

    # verify a batch of .ko files
    python3 scripts/verify_against_bootimg.py --bootimg boot.img --kos out/ko-android14-6.1

    # skip boot.img parsing when the export table was already extracted
    python3 scripts/verify_against_bootimg.py --exports exports.txt --kos out/ko-xxx

Key points
====
* Trust only __ksymtab_strings, not kallsyms. The latter holds **all** symbols (including unexported),
  so comparing against it wrongly reports that a symbol exists.

* kallsyms_names is denser than __ksymtab_strings, so "the densest window" cannot simply be taken.
  Try windows from densest down; only one passing the sanity check counts.

* sanity check: _printk must be present (not printk, which is a macro) and
  kallsyms_lookup_name must be absent. Otherwise refuse to output: a wrong conclusion is worse than none.

Known limitations
========
* Only uncompressed or gzip compressed Images. xz/zstd are reported explicitly instead of guessed.
"""

import argparse
import gzip
import struct
import subprocess
import sys
from pathlib import Path

PAGE_SIZES = (4096, 2048, 16384)
ARM64_NOP = b"\x1f\x20\x03\xd5"
NUL = bytes([0])

MUST_BE_EXPORTED = ("_printk", "kfree", "memset", "memcpy", "schedule", "register_kprobe")
MUST_NOT_BE_EXPORTED = ("kallsyms_lookup_name",)


def is_ident(s):
    return 3 < len(s) < 60 and all(48 <= c <= 122 or c == 95 for c in s)


def extract_kernel(bootimg):
    data = bootimg.read_bytes()
    if data[:8] != b"ANDROID!":
        sys.exit("%s: 不是 Android bootimg（magic 不对）" % bootimg)
    kernel_size = struct.unpack("<I", data[8:12])[0]
    header_size = struct.unpack("<I", data[20:24])[0]
    header_ver = struct.unpack("<I", data[40:44])[0]
    print("  bootimg: kernel_size=%d header_size=%d v%d" % (kernel_size, header_size, header_ver))
    for page in PAGE_SIZES:
        off = (header_size + page - 1) // page * page
        head = data[off:off + 4]
        if head == ARM64_NOP[:4]:
            print("  kernel @ %#x（页 %d，未压缩 ARM64）" % (off, page))
            return data[off:off + kernel_size]
        if head[:2] == b"\x1f\x8b":
            print("  kernel @ %#x（页 %d，gzip）" % (off, page))
            return gzip.decompress(data[off:off + kernel_size])
        if head[:4] in (b"\xfd7zXZ", b"\x28\xb5\x2f"):
            sys.exit("  kernel @ %#x 是 xz/zstd，本脚本不处理（请先解压）" % off)
    sys.exit("  找不到可识别的 kernel 载荷")


def find_exports(img):
    win = 0x10000
    dens = []
    for off in range(0, len(img) - win, win):
        seg = img[off:off + win]
        dens.append((off, sum(1 for t in seg.split(NUL) if is_ident(t))))
    dens.sort(key=lambda x: -x[1])
    if not dens:
        sys.exit("  Image 太小")

    def expand(center):
        lo = hi = center
        while lo > 0:
            seg = img[lo - win:lo]
            if sum(1 for t in seg.split(NUL) if is_ident(t)) < 100:
                break
            lo -= win
        while hi < len(img) - win:
            seg = img[hi:hi + win]
            if sum(1 for t in seg.split(NUL) if is_ident(t)) < 100:
                break
            hi += win
        return lo, hi

    def names_in(lo, hi):
        out = set()
        for t in img[lo:hi].split(NUL):
            if 1 < len(t) < 100 and all(32 <= c < 127 for c in t):
                out.add(t.decode("ascii"))
        return out

    tried = 0
    for center, _d in dens[:40]:
        lo, hi = expand(center)
        exported = names_in(lo, hi)
        tried += 1
        bad = [t for t in MUST_BE_EXPORTED if t not in exported]
        wrong = [t for t in MUST_NOT_BE_EXPORTED if t in exported]
        if bad or wrong:
            if tried <= 3:
                why = []
                if bad:
                    why.append("缺 " + str(bad[:2]))
                if wrong:
                    why.append("多出 " + str(wrong[:2]))
                print("  跳过 %#x-%#x（%d 个符号）: %s" % (lo, hi, len(exported), "; ".join(why)))
            continue
        print("  __ksymtab_strings 区间 %#x-%#x，%d 个符号" % (lo, hi, len(exported)))
        print("  OK sanity check 通过（_printk/kfree 在，kallsyms_lookup_name 不在）")
        return exported

    sys.exit("  试了 %d 个候选区间都不满足 sanity check —— 拒绝给出可能错误的结论" % tried)



def _kmi_of(name):
    """Extract androidNN-X.Y from the directory name."""
    import re as _re
    m = _re.search(r"(android\d+-\d+\.\d+)", name)
    return m.group(1) if m else None


def nm_undefined(ko):
    for tool in ("nm", "llvm-nm"):
        try:
            out = subprocess.run([tool, "-u", str(ko)], capture_output=True, text=True)
        except FileNotFoundError:
            continue
        if out.returncode != 0:
            continue
        syms = []
        for line in out.stdout.split("\n"):
            parts = line.split()
            if len(parts) >= 2 and parts[0] == "U":
                syms.append(parts[1])
        return syms
    sys.exit("  找不到可用的 nm/llvm-nm")


def main():
    ap = argparse.ArgumentParser(description=__doc__,
                                 formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--bootimg", type=Path)
    ap.add_argument("--exports", type=Path)
    ap.add_argument("--dump", type=Path)
    ap.add_argument("--kos", type=Path, action="append")
    ap.add_argument("--kmi", help="这台内核的 KMI，例如 android14-6.1；"
                                  "给了就检查 .ko 目录是否匹配，不匹配会警告"
                                  "（否则 5.10 的模块对 6.1 内核会报一堆假缺失）")
    args = ap.parse_args()

    if not args.bootimg and not args.exports:
        ap.error("至少给 --bootimg 或 --exports")

    if args.exports:
        print("  读导出表: %s" % args.exports)
        exported = set(args.exports.read_text(encoding="utf-8").split("\n")) - {""}
        print("  %d 个符号" % len(exported))
    else:
        print("  解析 %s" % args.bootimg)
        img = extract_kernel(args.bootimg)
        exported = find_exports(img)
        if args.dump:
            args.dump.write_text("\n".join(sorted(exported)), encoding="utf-8")
            print("  导出表已写入 %s" % args.dump)

    if not args.kos:
        return 0

    kver_hint = args.kmi

    # The module file name carries the KMI (androidNN-X.Y); if it differs from this kernel's KMI,
    # every "missing" symbol is a false positive: a 5.10 module can never match a 6.1 kernel.
    # The KMI cannot be inferred from the bootimg's kernel here, so only warn when the directory name has one.
    total = 0
    skipped = 0
    print()
    for d in args.kos:
        print("  === %s ===" % d.name)
        for ko in sorted(d.glob("*.ko")):
            # Each .ko file name carries its own KMI. Comparing a module of another KMI against this kernel
            # yields "missing" symbols that are all version-mismatch false positives: skip rather than misreport.
            ko_kmi = _kmi_of(ko.name)
            if kver_hint and ko_kmi and ko_kmi != kver_hint:
                skipped += 1
                print("    --  %-46s （%s，和内核 %s 不匹配，跳过）" %
                      (ko.name, ko_kmi, kver_hint))
                continue
            und = [s for s in nm_undefined(ko) if not s.startswith("vns_")]
            missing = [s for s in und if s not in exported]
            total += len(missing)
            print("    %s %-46s %4d 未定义 / %d 缺" %
                  ("OK " if not missing else "BAD", ko.name, len(und), len(missing)))
            for m in missing:
                print("         %s" % m)

    print()
    if skipped:
        print("  跳过 %d 个 KMI 不匹配的模块（比对它们只会得到假阳性）" % skipped)
    if total:
        print("  %d 个符号缺失 —— 这些模块在这台内核上装不上" % total)
        return 1
    print("  OK 全部同 KMI 的模块都能在这台内核上装上")
    return 0


if __name__ == "__main__":
    sys.exit(main())
