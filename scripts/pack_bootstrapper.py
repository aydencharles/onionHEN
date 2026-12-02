#!/usr/bin/env python3
"""Pack bootstrapper.elf into .lzma, .lzma.size, and uncompressed .sha1."""

from __future__ import annotations

import argparse
import hashlib
import os
import shutil
import subprocess
import sys
from pathlib import Path


def compress_lzma_alone(raw: bytes, input_path: Path) -> bytes:
    """Compress raw bytes into legacy 13-byte header LZMA-alone format."""
    try:
        import lzma

        return lzma.compress(raw, format=lzma.FORMAT_ALONE, preset=9)
    except ImportError:
        pass

    xz_bin = shutil.which("xz")
    if xz_bin:
        res = subprocess.run(
            [xz_bin, "-F", "lzma", "-f", "-9", "-c"],
            input=raw,
            capture_output=True,
            check=True,
        )
        return res.stdout

    lzma_bin = shutil.which("lzma")
    if lzma_bin:
        res = subprocess.run(
            [lzma_bin, "-f", "-9", "-c", str(input_path)],
            capture_output=True,
            check=True,
        )
        return res.stdout

    raise RuntimeError(
        "Python 'lzma' stdlib module is unavailable and neither 'xz' nor 'lzma' was found in PATH."
    )


def main() -> int:
    parser = argparse.ArgumentParser(
        description="Write .lzma, .lzma.size, and .sha1 sidecars for bootstrapper.elf"
    )
    parser.add_argument(
        "--input",
        default=os.environ.get("TARGET_ELF", ""),
        help="Path to bootstrapper.elf (defaults to TARGET_ELF env var)",
    )
    args = parser.parse_args()

    if not args.input:
        parser.error("--input or TARGET_ELF is required")

    elf_path = Path(args.input)
    if not elf_path.is_file():
        print(f"missing {elf_path}", file=sys.stderr)
        return 1

    raw = elf_path.read_bytes()
    if not raw:
        print(f"empty input ELF: {elf_path}", file=sys.stderr)
        return 1

    compressed = compress_lzma_alone(raw, elf_path)
    if not compressed:
        print(f"failed to compress {elf_path}", file=sys.stderr)
        return 1

    sha1_hex = hashlib.sha1(raw).hexdigest()

    lzma_path = Path(f"{elf_path}.lzma")
    size_path = Path(f"{elf_path}.lzma.size")
    sha1_path = Path(f"{elf_path}.sha1")

    lzma_path.write_bytes(compressed)
    # Write ASCII LF endings explicitly so .incbin payloads match across Windows/Unix.
    size_path.write_bytes(f"{len(raw)}\n".encode("ascii"))
    sha1_path.write_bytes(f"{sha1_hex}\n".encode("ascii"))

    print(f"packed: {lzma_path} (size: {size_path}, sha1: {sha1_path})")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
