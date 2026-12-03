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

manager = root / "src" / "fpkg" / "fpkg_manager.c"
fpkg = manager.read_text()
if "static int kstuff_get_secflags(" not in fpkg:
    marker = "static int restore_sleep_security_flag(struct power_monitor_state *monitor)"
    helpers = """/* PS5 Payload SDK v0.45 exposes generic kernel copy helpers only. */
static int kstuff_get_secflags(uint32_t *flags)
{
    if(!flags || !KERNEL_ADDRESS_SECURITY_FLAGS)
        return -1;
    return kernel_copyout(KERNEL_ADDRESS_SECURITY_FLAGS, flags, sizeof(*flags));
}

static int kstuff_set_secflags(uint32_t flags)
{
    if(!KERNEL_ADDRESS_SECURITY_FLAGS)
        return -1;
    return kernel_copyin(&flags, KERNEL_ADDRESS_SECURITY_FLAGS, sizeof(flags));
}

"""
    if marker not in fpkg:
        raise SystemExit("kstuff-ng fpkg manager layout changed: missing resume helper")
    fpkg = fpkg.replace(marker, helpers + marker, 1)
fpkg = fpkg.replace("kernel_get_secflags(", "kstuff_get_secflags(")
fpkg = fpkg.replace("kernel_set_secflags(", "kstuff_set_secflags(")
manager.write_text(fpkg)

r0 = source.read_text()
if "(r0gdb_get_fw_version() >> 16) <= 0x270" in r0:
    r0 = r0.replace("(r0gdb_get_fw_version() >> 16) <= 0x270", "(r0gdb_get_fw_version() >> 16) == 0x250", 1)
elif "(r0gdb_get_fw_version() >> 16) != 0x250" not in r0 and "(r0gdb_get_fw_version() >> 16) == 0x250" not in r0:
    raise SystemExit("kstuff-ng r0gdb firmware anchor block changed")
source.write_text(r0)
