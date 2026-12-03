#!/usr/bin/env python3
"""Port OnionHEN-NG's PS5 SDK and firmware 2.50 fixes onto kstuff-ng v1.02."""
from pathlib import Path

root = Path(__file__).resolve().parents[1] / "third_party" / "kstuff-ng"
makefile = root / "Makefile"
source = root / "src" / "core" / "r0gdb.c"

mk = makefile.read_text()
if "$(PS5_HOMEBREW)/include" not in mk:
    if "-DPS5KEK" not in mk:
        raise SystemExit("kstuff-ng Makefile layout changed: missing -DPS5KEK")
    mk = mk.replace("KSTUFF_OBS ?= 0\n", "KSTUFF_OBS ?= 0\nPS5_HOMEBREW := $(PS5_PAYLOAD_SDK)/target/user/homebrew\n", 1)
    mk = mk.replace("-DPS5KEK", "-I$(PS5_HOMEBREW)/include -DPS5KEK", 1)
if "$(CC) -L$(PS5_HOMEBREW)/lib -o $@" not in mk:
    if "\t$(CC) -o $@" not in mk:
        raise SystemExit("kstuff-ng Makefile layout changed: missing link command")
    mk = mk.replace("\t$(CC) -o $@", "\t$(CC) -L$(PS5_HOMEBREW)/lib -o $@", 1)
makefile.write_text(mk)

r0 = source.read_text()
if "(r0gdb_get_fw_version() >> 16) <= 0x270" in r0:
    r0 = r0.replace("(r0gdb_get_fw_version() >> 16) <= 0x270", "(r0gdb_get_fw_version() >> 16) == 0x250", 1)
elif "(r0gdb_get_fw_version() >> 16) != 0x250" not in r0 and "(r0gdb_get_fw_version() >> 16) == 0x250" not in r0:
    raise SystemExit("kstuff-ng r0gdb firmware anchor block changed")
source.write_text(r0)
