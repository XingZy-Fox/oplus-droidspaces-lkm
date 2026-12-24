#!/usr/bin/env python3
"""Add DRIVER_RENDER to vkms driver_features.

Why this patch is needed
------------------
Upstream vkms declares DRIVER_MODESET | DRIVER_ATOMIC | DRIVER_GEM without
DRIVER_RENDER. drm_dev_register() allocates a render minor only when it sees DRIVER_RENDER,
so unpatched vkms creates only the card node and no /dev/dri/renderD<N>.

Wayland compositors (Hyprland / KWin) use gbm_create_device() + drmOpenRender()
and need exactly the render node, so without it they stop at:

    CRIT: Couldn't open a gbm device   (OpenGL.cpp:351)

With the flag the same module provides both halves:
    card1        KMS pipeline (CRTC / plane / writeback)
    renderD128   render node

Usage: patch_vkms_driver_features.py <vkms_drv.c>
Exit code 0 means DRIVER_RENDER is already there or patching succeeded; non-zero means the
driver_features field was not found.
"""

import re
import sys


def main() -> int:
    if len(sys.argv) != 2:
        return 2
    path = sys.argv[1]

    try:
        with open(path, encoding="utf-8") as fh:
            text = fh.read()
    except OSError as exc:
        print(f"patch_vkms: cannot read {path}: {exc}", file=sys.stderr)
        return 2

    if "DRIVER_RENDER" in text:
        return 0

    # Match only up to the comma: the value has no commas, the comma separates struct members.
    # The addition must go at the end of the value, before the comma; "... | GEM, | DRIVER_RENDER,"
    # is a syntax error.
    pattern = re.compile(r"\.driver_features\s*=\s*([^,]+)")

    def repl(match: "re.Match[str]") -> str:
        body = match.group(1).rstrip()
        if "DRIVER_RENDER" in body:
            return match.group(0)
        return f".driver_features = {body} | DRIVER_RENDER"

    new_text, count = pattern.subn(repl, text, count=1)

    if count == 0:
        # Without this field fall back to replacing the whole thing, at least do not fail silently
        if "DRIVER_MODESET | DRIVER_ATOMIC | DRIVER_GEM" not in text:
            print(
                "patch_vkms: no .driver_features field and no known flag set",
                file=sys.stderr,
            )
            return 1
        new_text = text.replace(
            "DRIVER_MODESET | DRIVER_ATOMIC | DRIVER_GEM",
            "DRIVER_MODESET | DRIVER_ATOMIC | DRIVER_GEM | DRIVER_RENDER",
            1,
        )

    try:
        with open(path, "w", encoding="utf-8") as fh:
            fh.write(new_text)
    except OSError as exc:
        print(f"patch_vkms: cannot write {path}: {exc}", file=sys.stderr)
        return 2

    return 0


if __name__ == "__main__":
    sys.exit(main())
