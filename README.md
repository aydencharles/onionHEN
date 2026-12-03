# OnionHEN-NG 1.0.0

Stable OnionHEN-NG release based on upstream OnionHEN 1.0.0-beta2, with the fork's earlier integration patches adapted and kstuff-ng v1.02 integrated.

## What changed for this release

| Area | Change |
| --- | --- |
| Upstream base | Carried forward the beta2 XML game patches and cheats, HFR/VRR 120Hz controls, unified file browser and payload manager, experimental SPRX support, 4.03 OTA option, and startup, Rest Mode, plugin, and game-overlay fixes. The experimental 11.6 Control Center patch and embedded WebUI remain removed. |
| Kernel payload | Added pinned kstuff-ng v1.02 as a recursive submodule. The build produces both a standalone `kstuff.elf` and an embedded copy in OnionHEN's bootstrapper. |
| SDK compatibility | Added `scripts/patch_kstuff_ng.py`, called by `scripts/sync_dependencies.sh`, to adapt v1.02 to PS5 Payload SDK v0.45: it supplies the SDK homebrew include and library paths, replaces the removed security-flag helpers with `kernel_copyout`/`kernel_copyin`, and limits the R0GDB anchor correction to firmware 2.50. |
| Bootstrap behavior | The bootstrapper checks the kstuff `mprotect` capability first. If kstuff is already active, it keeps that instance. Otherwise it sends the embedded ELF through the external first-hop loader on port 9021, waits for the capability to become active, and reports an error if loading fails. |
| Loader chain | Builds `elfldr-ps5.elf` as the required first-hop listener on port 9021. After startup, OnionHEN uses its own private loader on port 9020 for runtime services and later payload launches. |
| Version notifications | `source/cmake/GenerateVersionHeader.cmake` now prefers a semantic version tag on the checked-out commit, even when the CI checkout has uninitialized submodules. Tagged release builds therefore show the release version instead of a dirty label. Untagged builds show the nearest version tag, branch, and short commit. The generated version is used by the welcome notification and the ShellUI version display. |
| Build and CI | `.github/workflows/nightly.yml` builds pushes to `main` and version tags, runs the host unit tests, and uploads the four release files. `scripts/build.sh` stages the main ELF, first-hop loader, kstuff payload, and SHA-256 manifest. The stable GitHub release is published from the successful `1.0.0` tag build. |

## Runtime requirements

- A jailbroken PS5 and a compatible kernel exploit are required; OnionHEN does not include an exploit.
- Start the bundled `elfldr-ps5.elf` listener on port 9021, then send `OnionHEN.elf` through it once after each cold boot.
- OnionHEN automatically loads its embedded kstuff-ng v1.02 payload only when the kstuff capability is not already active.
- OnionHEN plugin API v0.0.3 is required. Plugins built for API v0.0.1 or v0.0.2 are incompatible.
- Do not run OnionHEN with etaHEN, CheatRunner, PHU Tools, YonCore, or Kylin Core. OnionHEN exits when it detects stock competing injectors.

## Build from source

Use the PS5 Payload SDK v0.45 and the pinned submodules:

```sh
export PS5_PAYLOAD_SDK=/path/to/ps5-payload-sdk
./scripts/build.sh --release --jobs 8
```

The build script synchronizes kstuff-ng and elfldr, applies the local kstuff compatibility patch, builds the standalone payloads, embeds kstuff into the bootstrapper, and stages the release outputs under `build/bin/`. CI also builds the host test suite. The release manifest covers all three ELF files.

## Release files

- `OnionHEN.elf` — main payload with embedded kstuff-ng v1.02
- `elfldr-ps5.elf` — first-hop loader for port 9021
- `kstuff.elf` — standalone kstuff-ng v1.02 payload
- `SHA256SUMS.txt` — SHA-256 checksums for the ELF files

## Donations

If this work is useful to you, donations are welcome: [PayPal.me/imsobrokeitsnotevenf](https://paypal.me/imsobrokeitsnotevenf).

# ━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━
# Original fork README (preserved verbatim)
# ━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━

The section below is the fork's README as it appeared on `main` before the 1.0.0 integration (commit `55d87c4`).

<p align="center">
  <img src="assets/logo.png" alt="OnionHEN" height="128" width="128"/>
</p>

<p align="center">
  <b>OnionHEN</b><br/>
  An all-in-one HEN and Toolbox for PlayStation 5
</p>

<p align="center">
  <a href="README_ZH.md">简体中文</a>
  ·
  <b>English</b>
</p>

<p align="center">
  <b><a href="#features">Features</a></b>
  ·
  <b><a href="#run">Run</a></b>
  ·
  <b><a href="#build">Build</a></b>
  ·
  <b><a href="#configuration">Configuration</a></b>
  ·
  <b><a href="#support">Support</a></b>
  ·
  <b><a href="#credits">Credits</a></b>
</p>

---

<p align="center">
  <a href="LICENSE"><img src="https://img.shields.io/badge/License-GPLv3-blue.svg" alt="license"/></a>
  <img src="https://img.shields.io/badge/Platform-PlayStation%205-003791?style=flat&logo=playstation" alt="PlayStation 5"/>
  <img src="https://img.shields.io/badge/C-00599C?style=flat&logo=c&logoColor=white" alt="C"/>
  <img src="https://img.shields.io/badge/C++-00599C?style=flat&logo=cplusplus&logoColor=white" alt="C++"/>
  <img src="https://img.shields.io/badge/Build-CMake-064F8C?style=flat&logo=cmake" alt="CMake"/>
</p>

<p align="center">
  OnionHEN is a modular payload stack for the PS5. One entry ELF prepares
  the system, injects a ShellUI Toolbox,<br/>and then runs overlays, cheats,
  payloads, and background services.
</p>

<p align="center">
  <img src="assets/screenshot_01.png" alt="OnionHEN home-screen entry"/>
</p>

<p align="center">
  <img src="assets/screenshot_02.png" alt="OnionHEN in-game monitor bar"/>
</p>

<p align="center">
  <img src="assets/screenshot_03.png" alt="OnionHEN Toolbox"/>
</p>

<br>

# Features

OnionHEN is a practical homebrew stack for jailbroken PS5 consoles.

- **ShellUI Toolbox** — a settings page injected into the PS5 ShellUI
- **System preparation** — raise privileges, remount filesystems, and block the update partition
- **fSELF / fPKG** — uses the pinned `kstuff-ng` payload embedded in `OnionHEN.elf` and automatically loaded during bootstrap
- **Plugin runtime** — discovers, validates, starts, stops, and removes descriptor-bearing plugin ELFs
- **PS5 FTP server** — available as the optional external `onionHEN-ftpsrv-plugin`
- **ShadowMount+** — available as the optional external `onionHEN-shadowmountplus-plugin`
- **Remote Play pairing** — enable the native PS5 Remote Play service, generate a pairing PIN, and register a client from the Network section
- **User payload manager** — start and stop user-provided `.elf` payloads, with optional auto-start
- **Custom PKG Installer** — scan up to eight configured `/data` or `/mnt` folders for PS4 PKG files and submit them to the system installer
- **Game overlay** — an in-game bar for FPS, CPU, GPU, RAM, temperatures, and network info
- **Cheat engine** — local JSON, SHN, MC4, and ShnExt files in `/data/OnionHEN/cheats/` that can be toggled while a game is running
- **Game Patches (XML)** — standalone menu and lifecycle for `PS-Game-Patch` XML files in `/data/OnionHEN/patches/xml/`, with persistent per-game toggle state and automatic application on game launch
- **Forced 120Hz output** — optional global switch (off by default) that unlocks `kHFR`/`kVRR` app attributes in `SceShellCore` and forces `120Hz` VideoOut on game launch (credit: [illusionyy / ps-patch-system](https://github.com/illusionyy/ps-patch-system))
- **DPI v2** — available as the optional external `onionHEN-dpiv2-plugin`
- **Console tools** — account activation, external HDD, Title IDs, fan control, shortcuts, and game options
- **App jailbreak** — allowlisted homebrew can ask the daemon for extra privileges through a sandbox FIFO
- **Resilient runtime** — the critical daemon and utility daemon run apart; the main daemon can restart the utility
- **Shared configuration** — the Toolbox and daemons use one versioned `config.ini`

OnionHEN does not include a kernel exploit. The first hop still needs the
external `elfldr-ps5.elf` listener on **9021** to start OnionHEN. The current
`kstuff-ng` build is embedded in `OnionHEN.elf` and auto-loaded during
bootstrap. OnionHEN then starts its private loader on **9020** for later ELF
and user-payload launches.

<br>

# Run

### Requirements

1. A jailbroken PS5
2. The companion `elfldr-ps5.elf` built by this repository, running its first-hop service on port **9021**

### Load OnionHEN

1. Run the kernel exploit and load `elfldr-ps5.elf` to start the external first-hop service on port **9021**.
2. Send `OnionHEN.elf` through that loader.
3. OnionHEN loads its embedded `kstuff-ng` payload automatically, waits for the RWX `mprotect` capability to become active, and then starts its services.
4. Open PS5 Settings and enter the OnionHEN Toolbox.

Startup is sequential. After the first hop, OnionHEN uses its updated private
`onion_elfldr.elf` on port **9020** for runtime services and later payloads.
The external **9021** loader remains the bootstrap transport and recovery path.

```text
OnionHEN.elf → bootstrapper → onion_elfldr.elf (:9020) → util.elf → daemon.elf → Toolbox
```

External plugins are discovered and started by the daemon. Startup verifies
that embedded Kstuff has actually initialized using the `mprotect` capability
probe; it stops with an explicit error if auto-loading fails.

### FTP server

FTP is provided by the separate
[`onionHEN-ftpsrv-plugin`](https://github.com/OnionBuddies/onionHEN-ftpsrv-plugin).
Install it as `/data/OnionHEN/plugins/FTPS00001.elf`; OnionHEN discovers and
starts the plugin, and its dynamic settings page provides enable, port, and
restart controls. The plugin retains upstream `ftpsrv` commands such as
`KILL`, `SELF`, `SCHK`, `MTRW`, and `AUTHID` where supported.

### ShadowMount+

ShadowMount+ is provided by the optional external
[`onionHEN-shadowmountplus-plugin`](https://github.com/OnionBuddies/onionHEN-shadowmountplus-plugin).
Install its descriptor-bearing ELF under `/data/OnionHEN/plugins/`; the daemon
then owns discovery, start, stop, replacement, and removal. Its dynamic
page provides an immediate scan action. It uses the Kstuff capability that OnionHEN loads
from its embedded payload and keeps its own options under `/data/shadowmount/config.ini`.

### DPI (network package installer)

DPI v2 is provided by the optional external
[`onionHEN-dpiv2-plugin`](https://github.com/OnionBuddies/onionHEN-dpiv2-plugin).
Install it as `/data/OnionHEN/plugins/DPIV00001.elf`; OnionHEN discovers and
starts it, and its dynamic settings page provides enable, API port, WebUI port,
and restart controls. The browser remains the installer interface, including
chunked uploads, queue management, staged-file reuse, and SSE progress. The
default WebUI URL is `http://<console>:12800`.

### Remote Play

Remote Play pairing is available from **Toolbox → Network → Remote Play**.
The current account must already be activated. If it is not, OnionHEN blocks
the Remote Play page and directs you to **Toolbox → Account → Account
activation**. Once the account is activated, OnionHEN enables the Remote Play
registry setting and displays the pairing PIN. Enter that PIN in the official
Remote Play client while the page is open; OnionHEN uses the native PS5 Remote
Play service to confirm the registered device.

The feature provides pairing and registration only. Video streaming and client
transport remain handled by Sony's native Remote Play service.

### Payloads

Place standalone payloads in:

```text
/data/OnionHEN/payloads/
```

Only plain `.elf` files are supported. Auto-start can be turned on in the Toolbox;
OnionHEN remembers that choice with a matching `.auto_start` file next to the ELF.

All `.elf` filenames use the same Payload page, loader, and auto-start flow. A
recorded running instance is left running by later launch and auto-start
requests. OnionHEN plugins are a separate category and belong in
`/data/OnionHEN/plugins/`.

### Cheats

Put cheat files in one directory. Names are `TITLEID_VERSION`, with an
optional process and 8-hex source ID:

```text
/data/OnionHEN/cheats/<TITLE_ID>_<VERSION>[_<PROCESS>][_<SOURCE_ID>].json
/data/OnionHEN/cheats/<TITLE_ID>_<VERSION>[_<PROCESS>][_<SOURCE_ID>].shn
/data/OnionHEN/cheats/<TITLE_ID>_<VERSION>[_<PROCESS>][_<SOURCE_ID>].mc4
/data/OnionHEN/cheats/<TITLE_ID>_<VERSION>[_<PROCESS>][_<SOURCE_ID>].ShnExt
```

`PROCESS` is optional. `SOURCE_ID` is a stable physical-source discriminator.
OnionHEN loads every compatible source for the title/version/process, so
independent JSON, SHN, MC4, and ShnExt files can coexist. A source with an
explicit process is only used for that process; a source without one is generic.

Cheats load from disk. If a file changes, OnionHEN reloads it without restarting the whole stack.

`DOWNLOAD_CHEATS` downloads a cheat catalog ZIP over HTTPS (GitHub or cnb.cool), extracts the `cheats/` tree, and copies `json/`, `shn/`, and `mc4/` files into this directory with their original names. `[cheats] mirror=auto` uses cnb.cool when the UI/system language is Simplified Chinese, otherwise GitHub.

### Game Patches (XML)

Game patches are intentionally separated from Cheats because their lifecycles differ: cheats only live while a game is running, whereas XML patches are pre-configured per title and applied automatically as soon as the game starts.

Place Illusion `PS-Game-Patch` XML files in:

```text
/data/OnionHEN/patches/xml/<TITLE_ID>.xml
/data/OnionHEN/patches/xml/<TITLE_ID>_<VERSION>.xml
```

You can also import `.xml` files into `/user/data/OnionHEN/patches/xml/` through the built-in File Browser. Persistent per-game toggle state is stored in `/data/OnionHEN/patches/state/<TITLE_ID>.json`. Online XML catalog sync is not included.

Open **Toolbox → Game → Game Patches (XML)** or press `Options` on a game tile on the PS5 home screen (**★ OnionHEN Game Patches**) to browse installed XML patches, pre-toggle patches before launching a title, or toggle patches live while a game is running.

XML patches match active `TitleID` and `AppVer` metadata (comma-separated versions and `AppVer="mask"` are supported). Direct addresses are resolved relative to `ImageBase` (default `0x00400000`) and `AppElf`. Supported types are `byte`, `bytes16`, `bytes32`, `bytes64`, `bytes` (up to 1024 bytes), `float32`, `float64`, `utf8`, and `utf16`, plus pattern types `mask` and `mask_jump32` (two-digit hex pairs with `?`/`??` wildcards, signed `Offset`, and `Size` >= 5 for `mask_jump32`). Both the source pattern and exact `Target` code-cave signature in `mask_jump32` must resolve uniquely in executable ranges. Integer literals accept decimal, `0x`/`#`/`$`-prefixed hex, and unprefixed hex literals used in `PS-Game-Patch` XMLs; strings support `\n`, `\t`, `\r`, `\0`, `\\`, and `\xHH` escapes. Disabling a patch restores the original bytes captured before enabling (refusing to overwrite if live memory was modified elsewhere).

For example, a `CUSA00001_01.00.xml` file can contain:

```xml
<Patch>
  <TitleID><ID>CUSA00001</ID></TitleID>
  <Metadata Name="Example 60 FPS" AppVer="01.00" AppElf="eboot.bin">
    <PatchList>
      <Line Type="bytes32" Address="0x00412345" Value="0x00000001"/>
    </PatchList>
  </Metadata>
</Patch>
```

<br>

# Build

### Dependencies

| Dependency | Purpose |
| --- | --- |
| [PS5 Payload SDK](https://github.com/ps5-payload-dev/sdk) | Prospero compiler, target headers, runtime, and CMake wrapper |
| CMake 3.20+ and Ninja | Configure and build the payload graph |
| Clang / LLVM | Compile the `x86_64-sie-ps5` targets |
| NASM and Yasm | Assemble kstuff-ng host-side payload components |
| `lzma` or `xz` | Compress the bootstrapper |
| Git | Check out the source tree |

### Full build

```shell
export PS5_PAYLOAD_SDK=/path/to/ps5-payload-sdk
./scripts/build.sh --jobs 8
```

The script initializes the pinned source submodules, builds the companion
`elfldr-ps5.elf` and `kstuff.elf`, then configures OnionHEN and builds its
updated private :9020 loader. The bootstrapper embeds the built `kstuff.elf`
and auto-loads it through the required external :9021 first-hop loader.

For the reproducible Docker build:

```shell
docker compose build onionhen-build
docker compose run --rm onionhen-build
```

### Common options

| Option | Description |
| --- | --- |
| `--build-type Debug\|Release` | Select the CMake build type |
| `--build-dir <path>` | Override the default `build/` directory |
| `--cache-dir <path>` | Override `.cache/dependencies/` |
| `--stub-missing` | Compatibility flag; never creates fake companion ELFs |
| `--skip-unpacker` | Stop after building the bootstrapper |

Run `./scripts/build.sh --help` for the complete option list.

### Outputs

| Path | Description |
| --- | --- |
| `build/bin/OnionHEN.elf` | Final OnionHEN payload sent to the console |
| `build/bin/elfldr-ps5.elf` | External first-hop loader (:9021) |
| `build/bin/kstuff.elf` | Source ELF embedded in OnionHEN and retained as a standalone fallback |
| `build/bin/bootstrapper.elf` | Uncompressed bootstrapper |
| `build/bin/bootstrapper.elf.lzma` | Bootstrapper embedded by the final payload |
| `build/bin/daemon.elf` | Critical daemon |
| `build/bin/util.elf` | Utility daemon |
| `build/bin/shellui.elf` | Toolbox injection payload |
| `build/lib/*.a` | In-tree static libraries |

Build outputs stay in `build/`. Downloads are cached in `.cache/dependencies/`.
Nothing is written back into `source/`.

### Tests

Host tests cover settings, IPC, payload helpers, cheat parsers, relocation,
Toolbox routing, and shared platform code:

```shell
make -C source/util/tests clean
make -C source/util/tests test -j8
```

Linking the host tests needs Keystone on `KEYSTONE_PREFIX`
(default: `/opt/homebrew`).

<br>

# Configuration

OnionHEN reads and writes the same config in two places:

```text
/data/OnionHEN/config.ini
/user/data/OnionHEN/config.ini
```

Most options can be changed in the Toolbox. The format is
`schema_version=1`. If no file exists, OnionHEN writes a commented
default from [`config.ini.example`](config.ini.example).

The Custom PKG Installer stores comma-separated folders under `[pkg]` as
`pkg.search_paths` (scanned folders) and `pkg.quick_paths` (one-click preset
folders). Installation progress is shown by the PS5 system installer.
Firmware-specific package support still needs console validation.

| Key | Default | Values |
| --- | --- | --- |
| `meta.schema_version` | `1` | `1` |
| `toolbox.language` | `system` | `system`, `zh-Hans`, `zh-Hant`, `en`, `ja`, `ko`, `fr`, `de`, `it`, `es`, `pt-BR`, `pt-PT`, `pl`, `ru`, `ar`, `th`, `nl`, `fi`, `sv`, `da`, `no`, `tr`, `cs`, `hu`, `el`, `ro`, `vi`, `id`, `uk` |
| `pkg.search_paths` | `/data/OnionHEN/pkgs` | Comma-separated absolute `/data` or `/mnt` paths (up to 8) |
| `pkg.quick_paths` | `/data/OnionHEN/pkgs,/data/pkg,/data,/data/downloads` | Comma-separated preset shortcut paths (up to 8; empty disables shortcuts) |
| `startup.open_after_load` | `none` | `none`, `home_menu` |
| `home_screen.show_title_ids` | `false` | `true`, `false` |
| `game_menu.show_onionhen_options` | `true` | `true`, `false` |
| `display.force_120hz` | `false` | `true`, `false` |
| `rest_mode.resume_reinject_delay_seconds` | `10` | `0` through `255` seconds |
| `cheats.mirror` | `auto` | `auto`, `github`, `cnb` |
| `app_jailbreak.debug_notifications` | `false` | `true`, `false` |
| `cooling.fan_control` | `automatic` | `automatic`, `temperature_threshold` |
| `cooling.temperature_threshold_celsius` | `77` | `0` through `100` |
| `overlay.enabled` | `true` | `true`, `false` |
| `overlay.background` | `true` | `true`, `false` |
| `overlay.edge` | `top` | `top`, `bottom` |
| `overlay.align` | `center` | `left`, `center`, `right` |
| `overlay.font_size` | `medium` | `small`, `medium`, `large` |
| `overlay.order` | `fps,cpu,gpu,memory,ip,fan` | comma-separated `fps`, `cpu`, `gpu`, `memory`, `ip`, `fan` |
| `overlay.show_cpu` / `overlay.show_gpu` / `overlay.show_memory` / `overlay.show_fps` | `true` | `true`, `false` |
| `overlay.cpu_usage_mode` | `average` | `average`, `per_core` |
| `overlay.show_ip_address` | `false` | `true`, `false` |
| `shortcuts.cheats_menu` | `off` | `off`, `r3_l3`, `l2_triangle`, `long_options`, `long_share`, `share` |
| `shortcuts.toolbox` | `off` | `off`, `l2_r3`, `long_share`, `share` |

### Runtime data

| Path | Purpose |
| --- | --- |
| `/data/OnionHEN/payloads/` | User payload ELFs |
| `/data/OnionHEN/plugins/` | Descriptor-bearing OnionHEN plugin ELFs |
| `/data/OnionHEN/cheats/` | Cheat files |
| `/data/OnionHEN/cheats_tmp/` | Temporary HTTPS ZIP and extraction files, cleaned after sync |
| `/data/OnionHEN/OnionHEN.log` | Main runtime log |
| `/data/OnionHEN/OnionHEN_crash.log` | Preserved daemon signal and backtrace log |
| `/data/OnionHEN/OnionHEN_util_daemon.log` | Utility daemon log |

<br>

# Host tools

| Tool | Purpose |
| --- | --- |
| [`scripts/daemon_log.py`](scripts/daemon_log.py) | Stream daemon logs; use [`scripts/capture_klog.py`](scripts/capture_klog.py) to capture kernel logs |
| [`scripts/shutdown_onion.py`](scripts/shutdown_onion.py) | Shut down the OnionHEN userland stack without killing `kstuff` |
| [`scripts/ps5_cmake.sh`](scripts/ps5_cmake.sh) | Run CMake through the PS5 payload SDK |
| [`scripts/sync_dependencies.sh`](scripts/sync_dependencies.sh) | Fetch or build external payload inputs |

<br>

# Repository layout

```text
.
├── assets/                    Project artwork
├── docs/                      Architecture and technical notes
├── scripts/                   Build, dependency, and host-side helpers
├── source/                    In-tree PS5 sources
│   ├── bootstrapper/          Startup and embedded payload chain
│   ├── daemon/                Critical daemon and Toolbox injection
│   ├── util/                  Utility daemon, IPC, and cheats
│   ├── shellui/               Toolbox and ShellUI hooks
│   ├── i18n/                  Shared Toolbox / notification locale catalogs
│   ├── unpacker/              Final OnionHEN payload wrapper
│   ├── libonion_*/            Shared in-tree libraries
│   ├── common/                Shared low-level implementations
│   └── platform/ps5/stubs/    PS5 system-library link stubs
├── third_party/               External source and prebuilt archives
├── tools/                     Repository-side generators
├── build/                     Generated build outputs (ignored)
└── .cache/dependencies/       Downloaded external inputs (ignored)
```

See [the architecture document](docs/arch.md) for the complete module and IPC map.

<br>

# Troubleshooting

1. Before loading OnionHEN, make sure the external `elfldr` is reachable on port **9021**.
2. Make sure the payload was built for this firmware with a complete PS5 Payload SDK.
3. If the Toolbox does not appear, wait for `util → daemon` to finish and check the logs. OnionHEN auto-loads its embedded kstuff-ng payload; inspect the bootstrap log for the `mprotect` capability probe if startup aborts.
4. When you report a problem, include firmware, exploit host, SDK version, build type, logs, and steps to reproduce.

<br>

# Contributing

See [CONTRIBUTING.md](CONTRIBUTING.md).

<br>

# Support

<a href="https://ko-fi.com/0xp0co"><img src="https://img.shields.io/badge/Ko--fi-Support-FF6433?style=for-the-badge&logo=kofi&logoColor=white" alt="Support OnionHEN on Ko-fi"/></a>

For Chinese users, you can also scan the QR codes below to donate:

国内用户也可以扫描下方二维码进行捐赠：

| Alipay (CN) | WeChat (CN) |
| --- | --- |
| <img src="assets/donation_alipay_cn.JPG" width="200" alt="Alipay"/> | <img src="assets/donation_wechat_cn.JPG" width="200" alt="WeChat"/> |

If OnionHEN is useful to you, consider supporting further development. Thank you.

<br>

# Credits

OnionHEN exists because of the PS5 homebrew and reverse-engineering community.

### Contributors

<p align="center">
  <a href="https://github.com/aydencharles/onionHEN/graphs/contributors">
    <img src="https://contrib.rocks/image?repo=aydencharles/onionHEN" alt="OnionHEN contributors"/>
  </a>
</p>

- [bobrass](https://github.com/bobrass)
- [Eskiell](https://github.com/Eskiell)
- [kvnhrt](https://github.com/kvnhrt)
- [Firat17aze](https://github.com/Firat17aze)
- [Modmycon](https://github.com/Modmycon)

### Based on

- [etaHEN](https://github.com/LightningMods/etaHEN) — LightningMods and contributors; source base of this tree
- [GoldHEN](https://github.com/GoldHEN/GoldHEN) — SiSTR0 and contributors; the PS4 all-in-one HEN this project takes after

### Referenced

- [kstuff-lite](https://github.com/EchoStretch/kstuff-lite) — EchoStretch, sleirsgoevy, and contributors; Rest Mode Toolbox recovery follows its SceSysCore `NOTE_EXEC` watch for `NPXS40087` and wait for `libSceNpTrophy.sprx` / `libSceNpTrophy2.sprx`
- [ps5-payload-manager](https://github.com/itsplk/ps5-payload-manager) — itsplk; listen-socket rebind after Rest Mode (Unix IPC and TCP accept-fail self-heal) follows this project
- [HEN-Cheats-Collection](https://github.com/TeeKay87/HEN-Cheats-Collection) — TeeKay87; the community cheat collection downloaded by the built-in cheat sync
- [PHU Games Tools](https://github.com/ArkSama) — ArkSama; the in-game FPS counter follows PHU Games Tools skip-hook sampling (`/dev/dce` scanout and DMAP reads of `libSceAgcDriver`)
- [PS-Game-Patch](https://github.com/illusionyy/PS-Game-Patch) — **illusionyy** and contributors; XML game patch format and community patch conventions
- [ps-patch-system](https://github.com/illusionyy/ps-patch-system) — **illusionyy**; Forced 120Hz output (`SceShellCore` `kHFR`/`kVRR` attribute unlock, `libSceVideoOut` `120Hz` configuration, and `libSceVideodec2` Nathan Drake Collection cutscene flip-rate fix) is not original work by OnionHEN and is directly based on illusionyy's design and signatures

### Used, built, or embedded

- [PS5 Payload SDK](https://github.com/ps5-payload-dev/sdk) — Prospero toolchain and headers
- [kadorna1/elfldr](https://github.com/kadorna1/elfldr) — pinned first-hop loader source; built as the separate `elfldr-ps5.elf` companion on port 9021
- [kadorna1/kstuff-ng](https://github.com/kadorna1/kstuff-ng) — pinned kernel-payload source; embedded in `OnionHEN.elf` and auto-loaded during bootstrap (also staged as standalone `kstuff.elf` for diagnostics/fallback)
- [onionHEN-ftpsrv-plugin](https://github.com/OnionBuddies/onionHEN-ftpsrv-plugin) — optional external FTP server plugin based on drakmor/ftpsrv
- [onionHEN-shadowmountplus-plugin](https://github.com/OnionBuddies/onionHEN-shadowmountplus-plugin) — optional external ShadowMount+ scanner/mounter plugin based on Drakmor's project
- [libhijacker](https://github.com/astrelsky/libhijacker) — astrelsky; process hijack and kernel R/W
- [NineS](https://github.com/buzzer-re/NineS) — buzzer-re; ShellUI injection
- [cJSON](https://github.com/DaveGamble/cJSON) — JSON parsing
- [7-Zip LZMA SDK](https://www.7-zip.org/sdk.html) — unpacker decompression
- [miniz](https://github.com/richgel999/miniz) — cheat-file decompression

### Testers

即食面, 雨之声, 大饼电玩, 安定区, 随风, 麒麟, 尼克库尔曼, 云, 啊烦, 小小蔡, B站谢锡榆, 荆枫, 苏打先森, 噢, 天天向上

Thanks as well to everyone else who tested, researched, or sent usable feedback.

<br>

# License

This project is licensed under the [GNU General Public License v3.0](LICENSE).
Third-party components retain their respective licenses and notices.

> OnionHEN is an unofficial homebrew project and is not affiliated with Sony Interactive Entertainment.
> Use it only on hardware you own and at your own risk. No warranty is provided.
