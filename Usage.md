# OnionHEN User Guide

<p align="center">
  <a href="Usage_ZH.md">简体中文</a>
  ·
  <b>English</b>
  ·
  <a href="README.md">Back to README</a>
</p>

This guide explains how to set up and use OnionHEN in everyday language. For full `config.ini` keys and folder paths, see [Configuration.md](Configuration.md).

---

## 1. Before You Start

You will need:
1. A **jailbroken PS5**.
2. An external **`elfldr`** running on port **9021** (provided by your jailbreak host or [ps5-payload-dev/elfldr](https://github.com/ps5-payload-dev/elfldr)).
3. Your own **`kstuff`** build. OnionHEN does **not** bundle or start `kstuff` for you.
4. **`OnionHEN.elf`** downloaded from [GitHub Releases](https://github.com/aydencharles/onionHEN/releases).

### Loading OnionHEN

1. Run your jailbreak and make sure `elfldr` is listening on port **9021**.
2. Load **`kstuff`** first.
   - If you send `OnionHEN.elf` slightly before `kstuff` finishes loading, OnionHEN will wait up to **30 seconds** for it. If `kstuff` is still not detected, OnionHEN will show a notification and stop safely.
3. Send **`OnionHEN.elf`** using your payload sender.
4. Once the welcome notification appears, open **PS5 Settings → ★OnionHEN Toolbox**.

> After loading, OnionHEN starts its own built-in payload loader on port **9020** (keeping **9021** only as a fallback).

---

## 2. Toolbox Overview

Inside **PS5 Settings → ★OnionHEN Toolbox**, features are grouped into clear sections:

| Menu Section | What You Can Do |
| --- | --- |
| **Content Install & Management** | Install PS4/PS5 `.pkg` files and manage installed game add-ons / DLC |
| **Payloads & Kernel** | Launch/auto-start your own `.elf` payloads and manage installed OnionHEN plugins |
| **Game Tools** | Toggle Cheats, download the online cheat collection, and manage XML Game Patches |
| **Account & Remote Play** | Activate a local user account offline and pair official PS5 Remote Play |
| **Monitoring & Display** | Customize the in-game performance overlay, 120Hz/VRR options, Title IDs, and game menu entries |
| **System & Hardware** | Adjust fan temperature threshold, Rest Mode resume delay, external HDD, and Blu-ray disc license |
| **Preferences** | Choose Toolbox language (28 languages), startup screen, cheat download mirror, and controller shortcuts |
| **Advanced Debug** | Adjust log level/size, App Jailbreak allowlist notifications, and NP environment |

---

## 3. Game Cheats

Cheats let you toggle effects (Infinite Health, Max Money, etc.) live **while a game is running**.

### Easiest Way: One-Click Online Download
1. Make sure your PS5 is connected to the internet and the system date/time is accurate.
2. Open **Toolbox → Game Tools → Download cheat collection**.
   - You can choose the mirror under **Preferences → Cheat download source** (`Auto` uses `cnb.cool` when set to Simplified Chinese, and `GitHub` otherwise).
3. Wait for the download and extraction to finish. All cheats are installed into `/data/OnionHEN/cheats/`.

### Adding Cheats Manually
Copy `.json`, `.shn`, `.mc4`, or `.ShnExt` files into:

```text
/data/OnionHEN/cheats/
```

Name files using `TITLEID_VERSION` (optional process name and source ID):

```text
PPSA08329_06.006.000.mc4
CUSA05786_01.04.json
PPSA35399_01.000.000_eboot.bin_89260bb7.json
```

- Multiple files for the same game and version can coexist (for example, both `.json` and `.mc4`).
- You can update files on disk at any time — OnionHEN reloads them automatically without restarting.

### Using Cheats In-Game
1. Launch your game first.
2. Open cheats in any of three ways:
   - Press your bound **controller shortcut** (fastest!).
   - Go to the PS5 home screen, highlight the running game, press **Options → ★ OnionHEN Cheats**.
   - Open **Settings → ★OnionHEN Toolbox → Game Tools → Cheats**.
3. Toggle the options you want. If a cheat depends on a **Master Code**, OnionHEN turns the Master Code on automatically first.

---

## 4. Game Patches (XML)

Unlike cheats (which are toggled after a game is running), **XML Game Patches** (such as 60 FPS unlock, resolution tweaks, or intro skip) are saved **per game** and **applied automatically every time you launch that game**.

### Installing XML Patches
Put `PS-Game-Patch` `.xml` files in:

```text
/data/OnionHEN/patches/xml/<TITLE_ID>.xml
/data/OnionHEN/patches/xml/<TITLE_ID>_<VERSION>.xml
```

You can also import `.xml` files from USB or local storage using the built-in File Browser.

### Turning Patches On or Off
- Open **Toolbox → Game Tools → Game Patches (XML)**, or
- Highlight any game tile on the PS5 home screen and press **Options → ★ OnionHEN Game Patches**.

Patches you enable before launching will activate automatically when the game starts. You can also toggle them live while playing.

---

## 5. 120Hz & VRR Display Options

Under **Toolbox → Monitoring & Display**, you will find two independent switches (both **off** by default):

- **Unlock HFR / VRR** — Unlocks High Frame Rate (HFR) and VRR capability flags for games.
- **Force 120Hz Output** — Forces 120Hz VideoOut when games start (requires a 120Hz-capable TV/monitor; based on [illusionyy / ps-patch-system](https://github.com/illusionyy/ps-patch-system)).

> If a specific game behaves strangely at 120Hz, turn **Force 120Hz Output** off before launching that game.

---

## 6. In-Game Performance Overlay

Open **Toolbox → Monitoring & Display → Game Overlay** to show a compact performance bar while playing.

- **Available metrics**: `FPS`, `CPU` (temperature + average or per-core usage), `GPU` (temperature + VRAM), `Memory`, `IP address`, and `FAN` (fan speed %).
- **Customizable layout**: top or bottom edge, left/center/right alignment, translucent background on/off, small/medium/large text, and custom left-to-right metric order.
- Tip: Bind a shortcut to **Toggle Game Overlay** so you can show or hide the bar anytime without leaving your game.

---

## 7. Controller Shortcuts

Open **Toolbox → Preferences → Shortcuts** to trigger menus from anywhere (even mid-game):

- **Open OnionHEN Toolbox**
- **Open cheats menu**
- **Toggle Game Overlay**

For each action you can choose **Off**, **Tap Share**, **Long-press Share**, or a **Custom button combo** (with hold duration: Instant `0s`, Short `0.3s`, or Long `1.0s`).

---

## 8. Plugins & Custom Payloads

OnionHEN separates **Plugins** (integrated add-ons with their own Toolbox settings pages) from **User Payloads** (standalone `.elf` tools).

### Optional Official Plugins (`/data/OnionHEN/plugins/`)
Drop plugin `.elf` files into `/data/OnionHEN/plugins/` — OnionHEN automatically detects, starts, and adds a settings page for each one:

| Plugin | File / Download | What It Does |
| --- | --- | --- |
| **FTP Server** | [`onionHEN-ftpsrv-plugin`](https://github.com/OnionBuddies/onionHEN-ftpsrv-plugin) (`FTPS00001.elf`) | Access PS5 storage over FTP; configure port & restart in Toolbox |
| **ShadowMount+** | [`onionHEN-shadowmountplus-plugin`](https://github.com/OnionBuddies/onionHEN-shadowmountplus-plugin) | Scan and mount games; includes an instant scan button in Toolbox (uses `/data/shadowmount/config.ini`) |
| **DPI v2** | [`onionHEN-dpiv2-plugin`](https://github.com/OnionBuddies/onionHEN-dpiv2-plugin) (`DPIV00001.elf`) | Install packages from your PC/phone browser at `http://<PS5-IP>:12800` |

### User Payloads (`/data/OnionHEN/payloads/`)
Place any standalone `.elf` file in `/data/OnionHEN/payloads/` and manage it under **Toolbox → Payloads & Kernel → User Payloads**:
- Start or stop for the current session.
- Turn on **Auto-start next time**, and optionally set **Load priority** (`0–999`, higher loads first) and **Auto-start delay** (`0–300s`).

---

## 9. Remote Play, Account & System Tools

- **Remote Play Pairing** (**Account & Remote Play → Remote Play**):
  1. Your current PS5 user account must be activated first. If not, OnionHEN will guide you to **Account activation**.
  2. Open **Remote Play** to view your pairing PIN (you can also save your Account ID and details to USB).
  3. Keep the page open while entering the PIN in the official PlayStation Remote Play app or Chiaki.
- **Offline Account Activation** (**Account & Remote Play → Account activation**):
  > **Warning:** Activating an unactivated account changes its Account ID, which may make existing saves on that profile unreadable. Back up saves before activating!
- **Package Installer** (**Content Install & Management → Package Installer**):
  - Scans configured folders under `/data` or `/mnt` (default `/data/OnionHEN/pkgs`) and installs `.pkg` files through the native PS5 installer.
- **Fan Control** (**System & Hardware → Fan control**):
  - Switch between Sony's automatic curve and a manual temperature target (default `77°C`).
- **Rest Mode Recovery** (**System & Hardware → Rest Mode**):
  - OnionHEN automatically re-injects the Toolbox after waking from Rest Mode. If waking feels sluggish or glitches occur, increase **Delay toolbox activation** (default `10s`).

---

## 10. Troubleshooting & Reporting Issues

**OnionHEN stops with a notice about `kstuff`**
- Load `kstuff` before sending `OnionHEN.elf`. OnionHEN waits up to 30 seconds; if `kstuff` is not running, it refuses to continue.

**The Toolbox does not show up in PS5 Settings**
- Confirm `elfldr` was reachable on port **9021** before sending `OnionHEN.elf`.
- Wait a few seconds after the welcome notification, then re-open Settings.
- Check `/data/OnionHEN/OnionHEN.log` for errors.

**Online Cheat Download fails**
- Check your PS5 internet connection and verify the **system date and time** are correct (wrong clock breaks HTTPS/TLS verification).
- Try switching **Preferences → Cheat download source** between `GitHub` and `cnb.cool`.

**How to report a bug**
Please include:
1. Your PS5 **firmware version** and **OnionHEN version**.
2. Which **jailbreak / `kstuff`** build you used.
3. Exact **steps to reproduce** (and the cheat/XML file if it's game-specific).
4. Log files from `/data/OnionHEN/`:
   - `OnionHEN.log`
   - `OnionHEN_util_daemon.log`
   - `OnionHEN_crash.log` (if present)
