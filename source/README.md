# OnionHEN — source tree

This directory contains the **OnionHEN** CMake targets and first-party source,
licensed under **GPLv3**. See the [root README](../README.md) for supported
features, usage, configuration, and credits.

## Layout

| Path | Description |
|------|-------------|
| `bootstrapper/` | Main payload bootstrapper |
| `daemon/` | Main daemon |
| `util/` | Utility daemon (cheats, IPC, …) |
| `shellui/` | Toolbox / ShellUI hooks |
| `i18n/` | Shared Toolbox / notification locale catalogs (see [its README](i18n/README.md)) |
| `unpacker/` | Payload unpacker |
| `onion_elfldr_server/` | Private runtime loader on port 9020 |
| `libNineS/`, `libonion_*` | Internal static libs (`elfldr`, `proc`, `ipc`, `settings`, `platform`, `detour`, `fps`, `patch`, `payload`, `conflict`, `sprx`, `rtld`, `lifecycle`, `plugin_*`, `ready`) |
| `include/` | Shared headers |
| `common/` | Shared low-level implementations |
| `platform/ps5/stubs/` | PS5 system-library link stubs |

External source and prebuilt dependencies live in the repository-level
[`third_party/`](../third_party/) directory. Downloaded dependency blobs are
cached under `.cache/dependencies/`; they are never stored in `source/`.
Repository-side generators and build helpers live in [`../tools/`](../tools/).

## Build

Requires a Prospero / PS5 payload SDK (`PS5_PAYLOAD_SDK`) and clang targeting `x86_64-sie-ps5`.

**Full pipeline** (preferred) from the repo root:

```bash
export PS5_PAYLOAD_SDK=/path/to/ps5-payload-sdk
./scripts/build.sh
```

Configures with `prospero-cmake` and builds all libraries, `shellui`, `onion_elfldr_server`, `daemon`, `util`, `bootstrapper` (LZMA packed), and `OnionHEN.elf` in one Ninja pass.
See [`../third_party/README.md`](../third_party/README.md) and
`./scripts/build.sh --help`.

Manual CMake (from `source/CMakePresets.json` or SDK wrappers):

```bash
# Configure & build with a preset (ps5-debug or ps5-release)
cmake -S source --preset ps5-debug
cmake --build build/ps5-debug

# Or directly via the SDK CMake wrapper
"$PS5_PAYLOAD_SDK/bin/prospero-cmake" -S source -B build -G Ninja
cmake --build build
```

Preset builds write to `build/<preset>/bin/` and `build/<preset>/lib/`;
manual `-B build` builds write under `build/bin/` and `build/lib/`.

## Further reading

- Project overview & credits: [`../README.md`](../README.md)
- Writeups: [`../docs/`](../docs/)
- Upstream lineage: [etaHEN](https://github.com/LightningMods/etaHEN) · [GoldHEN](https://github.com/GoldHEN/GoldHEN)
