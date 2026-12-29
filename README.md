> [!IMPORTANT]
> Due to repeated misuse of OnionHEN's source code, OnionHEN is now a closed-source project. Prebuilt releases are published on the [GitHub Releases](https://github.com/aydencharles/onionHEN/releases) page.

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
  <b><a href="#quick-start">Quick Start</a></b>
  ·
  <b><a href="#documentation">Documentation</a></b>
  ·
  <b><a href="#support">Support</a></b>
  ·
  <b><a href="#credits">Credits</a></b>
</p>

---

<p align="center">
  <img src="assets/screenshot_01.png" alt="OnionHEN home-screen entry"/>
</p>

<p align="center">
  <img src="assets/screenshot_02.png" alt="OnionHEN in-game monitor bar"/>
</p>

<p align="center">
  <img src="assets/screenshot_03.png" alt="OnionHEN Toolbox"/>
</p>

## Features

- **PS5 Settings Toolbox** — Clean native settings menu with 28 languages and Rest Mode recovery.
- **Game Cheats** — Supports `JSON`, `SHN`, `MC4`, and `ShnExt`, one-click online catalog download, automatic Master Code handling, and live in-game toggling.
- **Game Patches (XML)** — Supports `PS-Game-Patch` XML files (60 FPS, resolution, etc.) with per-game saved toggles and automatic application on launch.
- **120Hz & VRR** — Independent toggles to unlock HFR/VRR attributes and force 120Hz output (based on [illusionyy / ps-patch-system](https://github.com/illusionyy/ps-patch-system)).
- **In-Game Performance Overlay** — Customizable edge bar for FPS, CPU, GPU, memory, fan speed, and console IP.
- **Controller Shortcuts** — Bind custom button combos or `Share` to open Toolbox, Cheats, or toggle the overlay from anywhere.
- **Plugins & Payloads** — Optional external plugins (FTP, ShadowMount+, DPI v2 network installer) plus standalone `.elf` payloads with auto-start, priority, and delay.
- **Console Tools** — PKG installer, add-on manager, Remote Play pairing, account activation, fan control, external HDD, Title ID display, and built-in file browser.

## Quick Start

> OnionHEN does **not** include a kernel exploit, `elfldr`, or `kstuff`.

1. Run your PS5 jailbreak and start an external [`elfldr`](https://github.com/ps5-payload-dev/elfldr) on port **9021**.
2. Load your own **`kstuff`** build (OnionHEN waits up to 30 seconds for `kstuff` and stops with a notice if it is missing).
3. Send **`OnionHEN.elf`** from [Releases](https://github.com/aydencharles/onionHEN/releases) to your console.
4. Open **PS5 Settings → ★OnionHEN Toolbox**.

For step-by-step instructions on every feature, read the **[User Guide (Usage.md)](Usage.md)**.

## Documentation

| Document | Description |
| --- | --- |
| **[Usage.md](Usage.md)** · [中文使用指南](Usage_ZH.md) | Everyday guide: setup, cheats, XML game patches, overlay, shortcuts, plugins, Remote Play, and troubleshooting |
| **[Configuration.md](Configuration.md)** · [中文配置说明](Configuration_ZH.md) | Full `config.ini` options, folder paths, and log locations |

## Support

<a href="https://ko-fi.com/0xp0co"><img src="https://img.shields.io/badge/Ko--fi-Support-FF6433?style=for-the-badge&logo=kofi&logoColor=white" alt="Support OnionHEN on Ko-fi"/></a>

Users in China can also scan the QR codes below:

| Alipay (CN) | WeChat (CN) |
| --- | --- |
| <img src="assets/donation_alipay_cn.JPG" width="200" alt="Alipay"/> | <img src="assets/donation_wechat_cn.JPG" width="200" alt="WeChat"/> |

If OnionHEN helps you, consider supporting ongoing development. Thank you!

## Credits

OnionHEN exists because of the PS5 homebrew and reverse-engineering community.

<p align="center">
  <a href="https://github.com/aydencharles/onionHEN/graphs/contributors">
    <img src="https://contrib.rocks/image?repo=aydencharles/onionHEN" alt="OnionHEN contributors"/>
  </a>
</p>

- **Contributors**: [kvnhrt](https://github.com/kvnhrt), [Modmycon](https://github.com/Modmycon), [bobrass](https://github.com/bobrass), [Eskiell](https://github.com/Eskiell), [Firat17aze](https://github.com/Firat17aze)
- **Special thanks** to MasonStorm/RunningmanUk420 for helping add support for PS5 firmware 14.42.
- **Special thanks** to songwufan/Kris for providing PS5 firmware 14.40.
- **Lineage**: [etaHEN](https://github.com/LightningMods/etaHEN) (LightningMods) · [GoldHEN](https://github.com/GoldHEN/GoldHEN) (SiSTR0)
- **Referenced**: [kstuff-lite](https://github.com/EchoStretch/kstuff-lite) (EchoStretch, sleirsgoevy) · [ps5-payload-manager](https://github.com/itsplk/ps5-payload-manager) (itsplk) · [HEN-Cheats-Collection](https://github.com/TeeKay87/HEN-Cheats-Collection) (TeeKay87 & PS5_Xiexiyu) · [PHU Games Tools](https://github.com/ArkSama) (ArkSama) · [PS-Game-Patch](https://github.com/illusionyy/PS-Game-Patch) & [ps-patch-system](https://github.com/illusionyy/ps-patch-system) (**illusionyy** — Forced 120Hz / VRR design & signatures)
- **Plugins & Components**: [PS5 Payload SDK](https://github.com/ps5-payload-dev/sdk) · [elfldr](https://github.com/ps5-payload-dev/elfldr) · [onionHEN-ftpsrv-plugin](https://github.com/OnionBuddies/onionHEN-ftpsrv-plugin) · [onionHEN-shadowmountplus-plugin](https://github.com/OnionBuddies/onionHEN-shadowmountplus-plugin) · [onionHEN-dpiv2-plugin](https://github.com/OnionBuddies/onionHEN-dpiv2-plugin) · [libhijacker](https://github.com/astrelsky/libhijacker) · [NineS](https://github.com/buzzer-re/NineS) · [cJSON](https://github.com/DaveGamble/cJSON) · [7-Zip LZMA SDK](https://www.7-zip.org/sdk.html) · [miniz](https://github.com/richgel999/miniz) · [mbedTLS](https://github.com/Mbed-TLS/mbedtls)
- **Testers**: 即食面, 雨之声, 大饼电玩, 安定区, 随风, 麒麟, 尼克库尔曼, 云, 啊烦, 小小蔡, B站谢锡榆, 荆枫, 苏打先森, 噢, 天天向上 — and everyone else who tested and sent feedback.

---

> OnionHEN is an unofficial homebrew project and is not affiliated with Sony Interactive Entertainment.
> Use it only on hardware you own and at your own risk. No warranty is provided.
