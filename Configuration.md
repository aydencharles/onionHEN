# Configuration & File Paths

<p align="center">
  <a href="Configuration_ZH.md">简体中文</a>
  ·
  <b>English</b>
  ·
  <a href="README.md">Back to README</a>
  ·
  <a href="Usage.md">User Guide</a>
</p>

Most settings can be changed directly inside **★OnionHEN Toolbox**. You only need to edit `config.ini` manually if you prefer configuring options over FTP or USB.

---

## Config File Location

OnionHEN reads and writes the same `config.ini` (`schema_version=1`) at:

```text
/data/OnionHEN/config.ini
/user/data/OnionHEN/config.ini
```

If no file exists on first launch, OnionHEN generates a commented default file automatically.

---

## `config.ini` Reference

| Section.Key | Default | Allowed Values |
| --- | --- | --- |
| `meta.schema_version` | `1` | `1` |
| `toolbox.language` | `system` | `system`, `zh-Hans`, `zh-Hant`, `en`, `ja`, `ko`, `fr`, `de`, `it`, `es`, `pt-BR`, `pt-PT`, `pl`, `ru`, `ar`, `th`, `nl`, `fi`, `sv`, `da`, `no`, `tr`, `cs`, `hu`, `el`, `ro`, `vi`, `id`, `uk` |
| `startup.open_after_load` | `none` | `none`, `home_menu` |
| `startup.show_thanks` | `true` | `true`, `false` |
| `logging.level` | `info` | `off`, `error`, `warn`, `info`, `debug`, `trace` |
| `logging.max_bytes` | `786432` | `65536`–`67108864` (supports `k`/`m` suffix, e.g. `2m`; keeps 3 backups = 4x total) |
| `pkg.search_paths` | `/data/OnionHEN/pkgs` | Comma-separated `/data` or `/mnt` paths (up to 8) |
| `pkg.quick_paths` | `/data/OnionHEN/pkgs,/data/pkg,/data,/data/downloads` | Comma-separated preset shortcut paths (up to 8; empty disables) |
| `home_screen.show_title_ids` | `false` | `true`, `false` |
| `game_menu.show_onionhen_options` | `true` | `true`, `false` |
| `display.unlock_hfr_vrr` | `false` | `true`, `false` |
| `display.force_120hz` | `false` | `true`, `false` |
| `rest_mode.resume_reinject_delay_seconds` | `10` | `0`–`255` seconds |
| `cheats.mirror` | `auto` | `auto`, `github`, `cnb` |
| `app_jailbreak.enabled` | `true` | `true`, `false` |
| `app_jailbreak.debug_notifications` | `false` | `true`, `false` |
| `app_jailbreak.exact_title_ids` | `ITEM00001,NPXS39041,PKGI13337,PKGI12345,TOOL00001` | Up to 20 comma-separated 9-char Title IDs, or `none` |
| `app_jailbreak.title_id_prefixes` | `LAPY` | Comma-separated uppercase prefixes, or `none` |
| `cooling.fan_control` | `automatic` | `automatic`, `temperature_threshold` |
| `cooling.temperature_threshold_celsius` | `77` | `0`–`100` (°C) |
| `overlay.enabled` | `true` | `true`, `false` |
| `overlay.background` | `true` | `true`, `false` |
| `overlay.edge` | `top` | `top`, `bottom` |
| `overlay.align` | `center` | `left`, `center`, `right` |
| `overlay.font_size` | `medium` | `small`, `medium`, `large` |
| `overlay.order` | `fps,cpu,gpu,memory,ip,fan` | Comma-separated `fps`, `cpu`, `gpu`, `memory`, `ip`, `fan` |
| `overlay.show_fps` / `show_cpu` / `show_gpu` / `show_memory` | `true` | `true`, `false` |
| `overlay.cpu_usage_mode` | `average` | `average`, `per_core` |
| `overlay.show_ip_address` | `false` | `true`, `false` |
| `overlay.show_fan_duty` | `false` | `true`, `false` |
| `shortcuts.cheats_menu` | `off` | `off`, `share`, `long_share`, or custom combo (e.g. `l3+r3`, `l2+triangle:300ms`) |
| `shortcuts.toolbox` | `off` | `off`, `share`, `long_share`, or custom combo (e.g. `l2+r3`, `l1+r3:300ms`) |
| `shortcuts.game_monitor` | `off` | `off`, `share`, `long_share`, or custom combo (e.g. `l1+r3:300ms`) |

---

## Runtime Folders & Log Files

| Path | Purpose |
| --- | --- |
| `/data/OnionHEN/config.ini` | Main configuration file |
| `/data/OnionHEN/plugins/` | Optional OnionHEN plugin ELFs (FTP, ShadowMount+, DPI v2) |
| `/data/OnionHEN/payloads/` | Standalone user `.elf` payloads (plus `.auto_start` markers) |
| `/data/OnionHEN/cheats/` | Cheat files (`.json`, `.shn`, `.mc4`, `.ShnExt`) |
| `/data/OnionHEN/cheats_tmp/` | Temporary download/extract folder (cleaned automatically) |
| `/data/OnionHEN/patches/xml/` | `PS-Game-Patch` `.xml` game patch files |
| `/data/OnionHEN/patches/state/` | Saved per-game XML patch toggle state (`<TITLE_ID>.json`) |
| `/data/OnionHEN/pkgs/` | Default PKG scan folder |
| `/data/OnionHEN/OnionHEN.log` | Main daemon runtime log |
| `/data/OnionHEN/OnionHEN_util_daemon.log` | Utility daemon log (cheats, patches, sync) |
| `/data/OnionHEN/OnionHEN_crash.log` | Crash signal and backtrace log (if a crash occurs) |

---

## XML Game Patch Format Notes

XML patches follow the [`PS-Game-Patch`](https://github.com/illusionyy/PS-Game-Patch) convention:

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

- Matches `TitleID`, `AppVer` (supports comma-separated versions and `AppVer="mask"`), and `AppElf`.
- Supported line types: `byte`, `bytes16`, `bytes32`, `bytes64`, `bytes` (up to 64 KiB), `float32`, `float64`, `utf8`, `utf16`, `mask`, and `mask_jump32`.
- Disabling an XML patch restores the exact original bytes captured before enabling (and refuses to overwrite if another patch modified those live bytes).
