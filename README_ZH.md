> [!IMPORTANT]
> 由于 OnionHEN 源代码屡次遭到滥用，本项目现已转为闭源。预编译版本会在 [GitHub Releases](https://github.com/aydencharles/onionHEN/releases) 页面发布。

<p align="center">
  <img src="assets/logo.png" alt="OnionHEN" height="128" width="128"/>
</p>

<p align="center">
  <b>OnionHEN</b><br/>
  面向 PlayStation 5 的一体化 HEN 与工具箱
</p>

<p align="center">
  <b>简体中文</b>
  ·
  <a href="README.md">English</a>
</p>

<p align="center">
  <b><a href="#核心功能">核心功能</a></b>
  ·
  <b><a href="#快速上手">快速上手</a></b>
  ·
  <b><a href="#文档导航">文档导航</a></b>
  ·
  <b><a href="#赞助支持">赞助支持</a></b>
  ·
  <b><a href="#致谢">致谢</a></b>
</p>

---

<p align="center">
  <img src="assets/screenshot_01.png" alt="OnionHEN 主界面入口"/>
</p>

<p align="center">
  <img src="assets/screenshot_02.png" alt="OnionHEN 游戏监控条"/>
</p>

<p align="center">
  <img src="assets/screenshot_03.png" alt="OnionHEN 工具箱"/>
</p>

## 核心功能

- **原生设置页工具箱** — 深度集成到 PS5 系统设置，支持 28 种语言与休眠恢复。
- **游戏金手指** — 支持 `JSON`、`SHN`、`MC4`、`ShnExt`，内置一键在线下载合集、主代码自动联动与游戏内实时开关。
- **游戏补丁（XML）** — 支持 `PS-Game-Patch` 格式（如 60 帧、分辨率补丁等），支持按游戏保存开关并在启动游戏时自动生效。
- **120Hz 与 VRR** — 独立开关解锁 HFR/VRR 属性与强制 120Hz 输出（技术方案源自 [illusionyy / ps-patch-system](https://github.com/illusionyy/ps-patch-system)）。
- **游戏性能监控条** — 可自定义位置、样式与排序，实时显示 FPS、CPU、GPU、内存、风扇转速与主机 IP。
- **自定义手柄快捷键** — 支持自定义组合键或 `Share` 键，在游戏中随时呼出工具箱、金手指或隐藏/显示监控条。
- **插件与自定义 Payload** — 支持外部可选插件（FTP、ShadowMount+、DPI v2 网页装包），以及独立 `.elf` 自动启动、优先级与延时控制。
- **实用主机工具** — PKG 安装与附加内容管理、远程游玩配对、离线账号激活、温控风扇、外接硬盘、主界面显示 Title ID 与内置文件管理器。

## 快速上手

> OnionHEN **不包含**内核漏洞、`elfldr` 和 `kstuff`。

1. 先在 PS5 上运行越狱漏洞，并启动监听 **9021** 端口的外部 [`elfldr`](https://github.com/ps5-payload-dev/elfldr)。
2. 自行加载 **`kstuff`**（OnionHEN 启动时最多等待 30 秒检测 `kstuff`，未加载会提示并停止）。
3. 从 [Releases](https://github.com/aydencharles/onionHEN/releases) 下载并发送 **`OnionHEN.elf`** 到主机。
4. 打开 **PS5 设置 → ★OnionHEN 工具箱** 即可使用。

详细图文步骤与各项功能说明请查看 **[中文使用指南（Usage_ZH.md）](Usage_ZH.md)**。

## 文档导航

| 文档 | 说明 |
| --- | --- |
| **[Usage_ZH.md](Usage_ZH.md)** · [English Guide](Usage.md) | 面向普通玩家的完整使用指南：安装加载、金手指、XML 补丁、监控条、快捷键、插件、远程游玩与常见问题 |
| **[Configuration_ZH.md](Configuration_ZH.md)** · [English Config](Configuration.md) | `config.ini` 完整配置项说明、常用目录与日志路径 |

## 赞助支持

<a href="https://ko-fi.com/0xp0co"><img src="https://img.shields.io/badge/Ko--fi-Support-FF6433?style=for-the-badge&logo=kofi&logoColor=white" alt="在 Ko-fi 上支持 OnionHEN"/></a>

国内用户也可以扫描下方二维码进行捐赠：

| 支付宝（国内） | 微信（国内） |
| --- | --- |
| <img src="assets/donation_alipay_cn.JPG" width="200" alt="支付宝"/> | <img src="assets/donation_wechat_cn.JPG" width="200" alt="微信"/> |

如果 OnionHEN 对你有帮助，欢迎支持后续开发，感谢！

## 致谢

OnionHEN 离不开 PS5 自制软件与逆向社区的长期积累。

<p align="center">
  <a href="https://github.com/aydencharles/onionHEN/graphs/contributors">
    <img src="https://contrib.rocks/image?repo=aydencharles/onionHEN" alt="OnionHEN 贡献者"/>
  </a>
</p>

- **贡献者**：[kvnhrt](https://github.com/kvnhrt)、[Modmycon](https://github.com/Modmycon)、[bobrass](https://github.com/bobrass)、[Eskiell](https://github.com/Eskiell)、[Firat17aze](https://github.com/Firat17aze)
- **特别感谢** MasonStorm/RunningmanUk420 协助适配 PS5 14.42 固件。
- **特别感谢** songwufan/Kris 提供 PS5 14.40 固件。
- **渊源**：[etaHEN](https://github.com/LightningMods/etaHEN)（LightningMods）· [GoldHEN](https://github.com/GoldHEN/GoldHEN)（SiSTR0）
- **参考项目**：[kstuff-lite](https://github.com/EchoStretch/kstuff-lite)（EchoStretch、sleirsgoevy）· [ps5-payload-manager](https://github.com/itsplk/ps5-payload-manager)（itsplk）· [HEN-Cheats-Collection](https://github.com/TeeKay87/HEN-Cheats-Collection)（TeeKay87 & PS5_Xiexiyu）· [PHU Games Tools](https://github.com/ArkSama)（ArkSama）· [PS-Game-Patch](https://github.com/illusionyy/PS-Game-Patch) & [ps-patch-system](https://github.com/illusionyy/ps-patch-system)（**illusionyy** — 强制 120Hz / VRR 方案与特征码）
- **配套插件与组件**：[PS5 Payload SDK](https://github.com/ps5-payload-dev/sdk) · [elfldr](https://github.com/ps5-payload-dev/elfldr) · [onionHEN-ftpsrv-plugin](https://github.com/OnionBuddies/onionHEN-ftpsrv-plugin) · [onionHEN-shadowmountplus-plugin](https://github.com/OnionBuddies/onionHEN-shadowmountplus-plugin) · [onionHEN-dpiv2-plugin](https://github.com/OnionBuddies/onionHEN-dpiv2-plugin) · [libhijacker](https://github.com/astrelsky/libhijacker) · [NineS](https://github.com/buzzer-re/NineS) · [cJSON](https://github.com/DaveGamble/cJSON) · [7-Zip LZMA SDK](https://www.7-zip.org/sdk.html) · [miniz](https://github.com/richgel999/miniz) · [mbedTLS](https://github.com/Mbed-TLS/mbedtls)
- **测试人员**：即食面、雨之声、大饼电玩、安定区、随风、麒麟、尼克库尔曼、云、啊烦、小小蔡、B站谢锡榆、荆枫、苏打先森、噢、天天向上，以及所有参与测试和反馈的朋友。

---

> OnionHEN 是非官方自制项目，与 Sony Interactive Entertainment 无关。
> 请仅在属于你自己的主机上使用，风险自负，本项目不提供任何担保。
