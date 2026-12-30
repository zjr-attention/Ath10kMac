#!/usr/bin/env python3
"""Fail the build on unsupported weak/runtime imports; never patch the Mach-O."""
import argparse
from pathlib import Path
import subprocess
import sys

# 这两个符号由 xnu 内核导出（/System/Library/Kernels/kernel 中为 external
# __TEXT/__common），启用 -fstack-protector-strong 时由加载器解析。仅当显式
# 传入 --allow-kernel-canary 才放行，避免把“恰好未解析”当成可用。
KERNEL_CANARY_SYMBOLS = ("___stack_chk_fail", "___stack_chk_guard")


def symbol_name(stripped):
    """Extract the symbol token from an nm -m undefined line."""
    text = stripped.replace("(dynamically looked up)", "").strip()
    parts = text.split()
    return parts[-1] if parts else ""


def rejected_symbols(listing, allow_kernel_canary=False):
    rejected = []
    for line in listing.splitlines():
        stripped = line.strip()
        if "(undefined)" not in stripped.lower():
            continue
        if "weak" in stripped.lower() or "chkstk" in stripped:
            rejected.append(stripped)
            continue
        if "stack_chk" in stripped:
            if allow_kernel_canary and symbol_name(stripped) in KERNEL_CANARY_SYMBOLS:
                continue
            rejected.append(stripped)
    return rejected


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("path", type=Path)
    parser.add_argument("--listing", action="store_true", help="Read an existing nm -m text report")
    parser.add_argument(
        "--allow-kernel-canary",
        action="store_true",
        help="Permit only the two kernel-exported stack canary symbols (stack protector builds)",
    )
    args = parser.parse_args()
    try:
        if args.listing:
            listing = args.path.read_text()
        else:
            result = subprocess.run(["xcrun", "nm", "-m", str(args.path)], check=True, text=True, capture_output=True)
            listing = result.stdout
        if not listing.strip():
            raise ValueError("empty symbol table")
    except (OSError, ValueError, subprocess.CalledProcessError) as error:
        print(f"Cannot verify kext symbols: {error}", file=sys.stderr)
        return 2
    errors = rejected_symbols(listing, args.allow_kernel_canary)
    if errors:
        print("Kext symbol validation FAILED:", file=sys.stderr)
        print("\n".join(errors), file=sys.stderr)
        print("Do not load this binary. Rebuild with the kernel flags and inspect nm output.", file=sys.stderr)
        return 1
    print("Kext symbols OK: no weak undefined imports or undefined stack runtime probes.")
    return 0


if __name__ == "__main__":
    sys.exit(main())
