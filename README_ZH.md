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
  <b><a href="#功能">功能</a></b>
  ·
  <b><a href="#运行">运行</a></b>
  ·
  <b><a href="#构建">构建</a></b>
  ·
  <b><a href="#配置">配置</a></b>
  ·
  <b><a href="#赞助">赞助</a></b>
  ·
  <b><a href="#致谢">致谢</a></b>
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
  OnionHEN 是一套模块化的 PS5 payload。一个入口 ELF 完成系统准备、注入<br/>
  ShellUI 工具箱，再拉起监控条、金手指、用户 payload 和后台服务。
</p>

<p align="center">
  <img src="assets/screenshot_01.png" alt="OnionHEN 主界面入口"/>
</p>

<p align="center">
  <img src="assets/screenshot_02.png" alt="OnionHEN 游戏监视条"/>
</p>

<p align="center">
  <img src="assets/screenshot_03.png" alt="OnionHEN Toolbox"/>
</p>

<br>

# 功能

OnionHEN 面向已越狱的 PS5，提供一套能日常使用、也方便维护的自制环境。

- **ShellUI 工具箱** — 注入 PS5 ShellUI 的设置页
- **系统准备** — 提权、重新挂载文件系统、阻断系统更新分区
- **fSELF / fPKG** — 使用固定版本的 `kstuff-ng`；它已嵌入 `OnionHEN.elf`，并在 bootstrap 阶段自动加载
- **插件运行时** — 发现、校验、启动、停止和删除带 descriptor 的插件 ELF
- **PS5 FTP 服务器** — 由可选的外部 `onionHEN-ftpsrv-plugin` 提供
- **ShadowMount+** — 由可选的外部 `onionHEN-shadowmountplus-plugin` 提供
- **远程游玩配对** — 在网络菜单中启用 PS5 原生远程游玩服务、生成配对 PIN 并注册客户端
- **用户 Payload 管理** — 启动和停止用户添加的普通 `.elf` payload，可选自动启动
- **游戏监控条** — 游戏中显示 FPS、CPU、GPU、内存、温度和网络信息
- **金手指** — 位于 `/data/OnionHEN/cheats/` 的本地 JSON、SHN、MC4 与 ShnExt 文件，游戏运行中即可开关
- **游戏补丁 (XML)** — 独立于金手指菜单与生命周期，面向 `/data/OnionHEN/patches/xml/` 的 `PS-Game-Patch` XML 文件，在 `/data/OnionHEN/patches/state/` 持久化开关状态并在启动游戏时自动生效
- **强制 120Hz 输出** — 可选全局开关（默认关闭），在 `SceShellCore` 解锁 `kHFR`/`kVRR` 应用属性并在游戏启动时强制启用 `120Hz` VideoOut 输出（该技术方案并非 OnionHEN 原创，源自 [illusionyy / ps-patch-system](https://github.com/illusionyy/ps-patch-system)）
- **主机工具** — 账号激活、外接硬盘、Title ID、风扇、快捷键和游戏选项
- **DPI v2** — 由可选的外部 `onionHEN-dpiv2-plugin` 提供
- **应用越狱** — 白名单自制软件可通过守护进程沙盒 FIFO 申请提权
- **可恢复运行时** — 关键守护进程和工具守护进程分开；主进程可以拉起工具进程
- **统一配置** — 工具箱和守护进程共用一份带版本号的 `config.ini`

OnionHEN 不内置内核漏洞。第一次引导仍需要外部 **9021** 上的
`elfldr-ps5.elf`。当前 `kstuff-ng` 会嵌入 `OnionHEN.elf`，并在
bootstrap 阶段自动加载。之后会启动自己的私有 **9020** 加载器，
用于加载后续 ELF 和用户 payload。

<br>

# 运行

### 运行要求

1. 一台已越狱的 PS5
2. 一个监听 **9021**、用于第一次引导的外部 `elfldr-ps5.elf`

### 加载 OnionHEN

1. 运行内核漏洞利用，并加载构建产物 `elfldr-ps5.elf`，启动外部 **9021** 首次引导服务。
2. 通过该加载器发送 `OnionHEN.elf`。
3. OnionHEN 会自动加载内嵌的 `kstuff-ng`，并等待 RWX `mprotect` 能力启用，然后启动自己的服务。
4. 打开 PS5 设置，进入 OnionHEN 工具箱。

启动按固定顺序进行。第一次引导之后，OnionHEN 使用更新后的私有
`onion_elfldr.elf`（端口 **9020**）处理运行时服务和后续 payload。
外部 **9021** 加载器仍负责首次引导传输和恢复。

```text
OnionHEN.elf → bootstrapper → onion_elfldr.elf (:9020) → util.elf → daemon.elf → Toolbox
```

外部插件由 daemon 发现并启动。启动时会通过 `mprotect` 能力探测确认内嵌 Kstuff 已真正初始化；如果自动加载失败，OnionHEN 会明确报错并停止启动。

### FTP 服务器

FTP 由独立的
[`onionHEN-ftpsrv-plugin`](https://github.com/OnionBuddies/onionHEN-ftpsrv-plugin)
提供。将其安装为 `/data/OnionHEN/plugins/FTPS00001.elf` 后，OnionHEN 会自动发现
并启动；插件动态设置页提供启用、端口和重启控制。插件保留上游 `ftpsrv` 的
`KILL`、`SELF`、`SCHK`、`MTRW`、`AUTHID` 等命令（视固件支持而定）。

### ShadowMount+

ShadowMount+ 由可选的外部
[`onionHEN-shadowmountplus-plugin`](https://github.com/OnionBuddies/onionHEN-shadowmountplus-plugin)
提供。将带 descriptor 的 ELF 安装到 `/data/OnionHEN/plugins/` 后，daemon 统一负责
发现、启动、停止、替换和删除；插件动态页面提供立即扫描操作。它使用 OnionHEN 从内嵌 payload 自动加载的 Kstuff 能力，
自身选项保存在 `/data/shadowmount/config.ini`。

### DPI（网络包安装器）

DPI v2 由可选的外部
[`onionHEN-dpiv2-plugin`](https://github.com/OnionBuddies/onionHEN-dpiv2-plugin)
提供。将其安装为 `/data/OnionHEN/plugins/DPIV00001.elf` 后，OnionHEN 会自动发现
并启动；插件动态设置页提供启用、API 端口、WebUI 端口和重启控制。浏览器仍是
安装操作界面，保留分块上传、队列管理、暂存文件复用和 SSE 实时进度。默认 WebUI
地址是 `http://<console>:12800`。

### 远程游玩

远程游玩配对位于 **工具箱 → 网络 → 远程游玩**。
当前账号必须已经激活；未激活时，OnionHEN 会阻止进入远程游玩页面，并提示前往
**工具箱 → 账号 → 账号激活**。账号激活后，OnionHEN 会启用远程游玩注册表设置并显示
配对 PIN。保持页面打开，在官方远程游玩客户端中输入该 PIN；OnionHEN 会调用 PS5
原生远程游玩服务确认已注册的设备。

此功能只负责配对和设备注册。视频串流与客户端传输仍由 Sony 的原生远程游玩服务处理。

### Payload

把独立 payload 放到：

```text
/data/OnionHEN/payloads/
```

只支持普通 `.elf`。可在工具箱里打开自动启动；OnionHEN 会在 ELF 旁边写一个
同名的 `.auto_start` 文件记住这个选择。

所有 `.elf` 文件名都使用相同的 Payload 页面、加载器和自动启动流程。已有有效 PID
记录的用户 Payload 会保持运行，后续启动和自动启动请求直接跳过。
OnionHEN 插件属于独立类别，应放在 `/data/OnionHEN/plugins/`。

### 金手指

把金手指文件放到同一目录。文件名为 `TITLEID_VERSION`，进程名和 8 位十六进制 `SOURCE_ID` 都可省略：

```text
/data/OnionHEN/cheats/<TITLE_ID>_<VERSION>[_<PROCESS>][_<SOURCE_ID>].json
/data/OnionHEN/cheats/<TITLE_ID>_<VERSION>[_<PROCESS>][_<SOURCE_ID>].shn
/data/OnionHEN/cheats/<TITLE_ID>_<VERSION>[_<PROCESS>][_<SOURCE_ID>].mc4
/data/OnionHEN/cheats/<TITLE_ID>_<VERSION>[_<PROCESS>][_<SOURCE_ID>].ShnExt
```

`SOURCE_ID` 只用于标识物理来源。没有 `PROCESS` 的文件是通用来源；带进程名的文件只匹配对应进程。相同游戏、版本和进程的多个 JSON、SHN、MC4、ShnExt 来源会同时加载。

金手指从磁盘加载。文件有改动时会重新载入，不必重启整套进程。

`DOWNLOAD_CHEATS` 会通过 HTTPS 下载金手指仓库 ZIP，解压 `cheats/` 子树，再把 `json/`、`shn/`、`mc4/` 里的文件按原名拷进上述目录；同步完成后会清理临时 ZIP。镜像由 `[cheats] mirror` 控制：`auto` 时简体中文走 cnb.cool，其它地区走 GitHub。

### 游戏补丁 (XML)

游戏补丁与金手指生命周期不同（金手指仅在游戏运行时生效，而补丁需要按游戏预先配置并在每次启动游戏时自动生效），因此拆分为独立菜单与独立存储目录：

```text
/data/OnionHEN/patches/xml/<TITLE_ID>.xml
/data/OnionHEN/patches/xml/<TITLE_ID>_<VERSION>.xml
```

- **导入与状态持久化**：支持直接将 `PS-Game-Patch` 格式的 `.xml` 放入上述目录或通过内置文件管理器导入（暂不接入在线同步）。每个游戏的开关状态保存在 `/data/OnionHEN/patches/state/<TITLE_ID>.json`。
- **操作入口**：可在 **工具箱 → 游戏与金手指 → 游戏补丁 (XML)** 查看与预设补丁，或在 PS5 主界面选中游戏图标按 `Options` 进入 **★ OnionHEN 游戏补丁**；未运行游戏时开启的补丁会在下次启动该游戏（`BigAppStarted`）时自动应用，游戏运行中也可实时开关。
- **格式支持**：按当前游戏的 `TitleID` 和 `AppVer` 匹配元数据（支持逗号分隔的版本列表及 `mask` 通配版本）。直接地址类型支持 `byte`、`bytes16/32/64`、`bytes`（最多 1024 字节）、`float32/64`、`utf8` 与 `utf16`；特征码类型 `mask` 和 `mask_jump32` 支持两位十六进制字节对、`?`/`??` 通配符与有符号 `Offset`，其中 `mask_jump32` 要求源签名与精确 `Target` 代码洞在可执行范围内唯一匹配且 `Size >= 5`。整数值支持十进制、`0x`/`#`/`$` 前缀以及 `PS-Game-Patch` 常见的无前缀十六进制。关闭补丁时会还原启用前保存的原始字节；若内存中目标字节已被其他途径修改，则拒绝覆盖。

<br>

# 构建

### 依赖

| 依赖 | 用途 |
| --- | --- |
| [PS5 Payload SDK](https://github.com/ps5-payload-dev/sdk) | Prospero 编译器、目标头文件、运行库和 CMake 封装 |
| CMake 3.20+ 与 Ninja | 配置并构建整套 payload |
| Clang / LLVM | 编译 `x86_64-sie-ps5` 目标 |
| Python 3 | 生成 i18n 目录并对 bootstrapper 做 LZMA 打包 |
| `rsvg-convert` 或 ImageMagick | 光栅化 SVG 菜单图标 |
| Git | 检出源码 |

### 完整构建

```shell
export PS5_PAYLOAD_SDK=/path/to/ps5-payload-sdk
./scripts/build.sh --jobs 8
```

脚本会构建外部首次引导加载器、上游 v1.02 kstuff-ng，并按顺序构建整条嵌入链。生成的 `kstuff.elf` 会被打进最终 `OnionHEN.elf`，启动时自动加载；外部首次引导加载器仍需先运行。

使用 Docker 进行可复现构建：

```shell
docker compose build onionhen-build
docker compose run --rm onionhen-build
```

### 常用选项

| 选项 | 说明 |
| --- | --- |
| `--build-type Debug\|Release` | 选择 CMake 构建类型 |
| `--build-dir <path>` | 覆盖默认的 `build/` 目录 |
| `--cache-dir <path>` | 覆盖 `.cache/dependencies/` |
| `--stub-missing` | 为兼容保留；不会再放入外部 ELF |
| `--skip-unpacker` | 构建完 bootstrapper 后停止 |

运行 `./scripts/build.sh --help` 查看完整选项列表。

### 构建产物

| 路径 | 说明 |
| --- | --- |
| `build/bin/OnionHEN.elf` | 发送到主机的最终 payload |
| `build/bin/bootstrapper.elf` | 未压缩的 bootstrapper |
| `build/bin/bootstrapper.elf.lzma` | 嵌入最终 payload 的 bootstrapper |
| `build/bin/daemon.elf` | 关键守护进程 |
| `build/bin/util.elf` | 工具守护进程 |
| `build/bin/shellui.elf` | Toolbox 注入 payload |
| `build/lib/*.a` | 本仓库静态库 |

构建产物都在 `build/`。下载的依赖缓存在 `.cache/dependencies/`。
不会往 `source/` 里写产物。

### 测试

主机侧测试覆盖配置、IPC、payload 辅助逻辑、金手指解析、重定位、工具箱路由和共享平台代码：

```shell
make -C source/util/tests clean
make -C source/util/tests test -j8
```

链接主机侧测试时需要能找到 Keystone（默认通过 `pkg-config` 或 `/opt/homebrew`、`/usr/local`、`/usr` 自动探测，也可手动传入 `KEYSTONE_PREFIX=...`）。Linux 上先跑 `scripts/install-libkqueue.sh`。发行版自带的 `libkqueue` 能编过，但监视目录时不会把新建文件报出来，目录监视测试会失败。

<br>

# 配置

OnionHEN 在下面两处读写同一份配置：

```text
/data/OnionHEN/config.ini
/user/data/OnionHEN/config.ini
```

大部分选项都可以在工具箱里改。配置格式是 `schema_version=1`。
如果还没有配置文件，OnionHEN 会按 [`config.ini.example`](config.ini.example)
写出一份带注释的默认文件。

自定义 PKG 安装器在 `[pkg]` 段用逗号分隔的 `pkg.search_paths`（扫描目录）和 `pkg.quick_paths`（常用快捷目录）保存配置。安装进度由 PS5 系统安装器显示。不同固件对包的支持仍需要在主机上验证。

| 配置项 | 默认值 | 可用值 |
| --- | --- | --- |
| `meta.schema_version` | `1` | `1` |
| `toolbox.language` | `system` | `system`, `zh-Hans`, `zh-Hant`, `en`, `ja`, `ko`, `fr`, `de`, `it`, `es`, `pt-BR`, `pt-PT`, `pl`, `ru`, `ar`, `th`, `nl`, `fi`, `sv`, `da`, `no`, `tr`, `cs`, `hu`, `el`, `ro`, `vi`, `id`, `uk` |
| `pkg.search_paths` | `/data/OnionHEN/pkgs` | 逗号分隔的 `/data` 或 `/mnt` 绝对路径（最多 8 个） |
| `pkg.quick_paths` | `/data/OnionHEN/pkgs,/data/pkg,/data,/data/downloads` | 逗号分隔的常用快捷目录（最多 8 个；留空禁用） |
| `startup.open_after_load` | `none` | `none`, `home_menu` |
| `home_screen.show_title_ids` | `false` | `true`, `false` |
| `game_menu.show_onionhen_options` | `true` | `true`, `false` |
| `display.force_120hz` | `false` | `true`, `false` |
| `rest_mode.resume_reinject_delay_seconds` | `10` | `0` 到 `255` 秒 |
| `cheats.mirror` | `auto` | `auto`, `github`, `cnb` |
| `app_jailbreak.debug_notifications` | `false` | `true`, `false` |
| `cooling.fan_control` | `automatic` | `automatic`, `temperature_threshold` |
| `cooling.temperature_threshold_celsius` | `77` | `0` 到 `100` |
| `overlay.enabled` | `true` | `true`, `false` |
| `overlay.background` | `true` | `true`, `false` |
| `overlay.edge` | `top` | `top`, `bottom` |
| `overlay.align` | `center` | `left`, `center`, `right` |
| `overlay.font_size` | `medium` | `small`, `medium`, `large` |
| `overlay.order` | `fps,cpu,gpu,memory,ip,fan` | 逗号分隔的 `fps`、`cpu`、`gpu`、`memory`、`ip`、`fan` |
| `overlay.show_cpu` / `overlay.show_gpu` / `overlay.show_memory` / `overlay.show_fps` | `true` | `true`, `false` |
| `overlay.cpu_usage_mode` | `average` | `average`, `per_core` |
| `overlay.show_ip_address` | `false` | `true`, `false` |
| `shortcuts.cheats_menu` | `off` | `off`, `r3_l3`, `l2_triangle`, `long_options`, `long_share`, `share` |
| `shortcuts.toolbox` | `off` | `off`, `l2_r3`, `long_share`, `share` |

### 运行时数据

| 路径 | 用途 |
| --- | --- |
| `/data/OnionHEN/payloads/` | 用户 payload ELF |
| `/data/OnionHEN/plugins/` | 带 descriptor 的 OnionHEN 插件 ELF |
| `/data/OnionHEN/cheats/` | 金手指文件 |
| `/data/OnionHEN/cheats_tmp/` | HTTPS ZIP 与解压临时文件（同步后清理） |
| `/data/OnionHEN/OnionHEN.log` | 主运行日志 |
| `/data/OnionHEN/OnionHEN_crash.log` | 保留的 daemon 崩溃信号与回溯日志 |
| `/data/OnionHEN/OnionHEN_util_daemon.log` | Utility daemon 日志 |

<br>

# 主机侧工具

| 工具 | 用途 |
| --- | --- |
| [`scripts/daemon_log.py`](scripts/daemon_log.py) | 从主机拉取守护进程日志 |
| [`scripts/shutdown_onion.py`](scripts/shutdown_onion.py) | 关闭 OnionHEN 用户态进程，但不结束 `kstuff` |
| [`scripts/sync_dependencies.sh`](scripts/sync_dependencies.sh) | 获取或构建外部 payload 输入 |

<br>

# 仓库结构

```text
.
├── assets/                    项目图片资源
├── docs/                      架构与技术文档
├── scripts/                   构建、依赖和主机侧辅助脚本
├── source/                    本仓库的 PS5 源码
│   ├── bootstrapper/          启动与内嵌 payload 链
│   ├── daemon/                关键守护进程与工具箱注入
│   ├── util/                  工具守护进程、IPC 与金手指
│   ├── shellui/               工具箱与 ShellUI 挂钩
│   ├── i18n/                  共享的工具箱 / 通知多语言目录
│   ├── unpacker/              最终 OnionHEN payload 包装
│   ├── libonion_*/            本仓库共享库
│   ├── common/                共享底层实现
│   └── platform/ps5/stubs/    PS5 系统库链接 stub
├── third_party/               外部源码和预编译库
├── tools/                     仓库侧生成工具
├── build/                     生成的构建产物（忽略提交）
└── .cache/dependencies/       下载的外部输入（忽略提交）
```

完整模块与 IPC 关系见[架构文档](docs/arch.md)。

<br>

# 故障排查

1. 加载 OnionHEN 前，确认外部 `elfldr` 能从 **9021** 连上。
2. 确认这份 payload 是用完整的 PS5 Payload SDK、按当前固件构建的。
3. 工具箱没出现时，等待 `util → daemon` 启动完并检查日志。OnionHEN 会自动加载内嵌的 kstuff-ng；如果启动中止，请检查 bootstrap 日志中的 `mprotect` 能力探测。
4. 报问题时请附上固件、漏洞加载端、SDK 版本、构建类型、日志和复现步骤。

<br>

# 参与贡献

见 [CONTRIBUTING.md](CONTRIBUTING.md)。

<br>

# 赞助

<a href="https://ko-fi.com/0xp0co"><img src="https://img.shields.io/badge/Ko--fi-Support-FF6433?style=for-the-badge&logo=kofi&logoColor=white" alt="在 Ko-fi 上支持 OnionHEN"/></a>

国内用户也可以扫描下方二维码进行捐赠：

| 支付宝（国内） | 微信（国内） |
| --- | --- |
| <img src="assets/donation_alipay_cn.JPG" width="200" alt="支付宝"/> | <img src="assets/donation_wechat_cn.JPG" width="200" alt="微信"/> |

如果 OnionHEN 对你有用，欢迎支持后续开发。谢谢。

<br>

# 致谢

OnionHEN 离不开 PS5 自制软件与逆向工程社区。

### 贡献者

<p align="center">
  <a href="https://github.com/aydencharles/onionHEN/graphs/contributors">
    <img src="https://contrib.rocks/image?repo=aydencharles/onionHEN" alt="OnionHEN 贡献者"/>
  </a>
</p>

- [bobrass](https://github.com/bobrass)
- [Eskiell](https://github.com/Eskiell)
- [kvnhrt](https://github.com/kvnhrt)
- [Firat17aze](https://github.com/Firat17aze)
- [Modmycon](https://github.com/Modmycon)

### 来源

- [etaHEN](https://github.com/LightningMods/etaHEN) — LightningMods 与贡献者；本仓库的源码基线
- [GoldHEN](https://github.com/GoldHEN/GoldHEN) — SiSTR0 与贡献者；PS4 一体化 HEN，本项目沿这条路走

### 参考

- [kstuff-lite](https://github.com/EchoStretch/kstuff-lite) — EchoStretch、sleirsgoevy 与贡献者；休息模式 Toolbox 恢复沿用其 SceSysCore `NOTE_EXEC` 监视 `NPXS40087`，并等待 `libSceNpTrophy.sprx` / `libSceNpTrophy2.sprx`
- [ps5-payload-manager](https://github.com/itsplk/ps5-payload-manager) — itsplk；休息后监听套接字重绑定（Unix IPC 与 TCP `accept` 失败自愈）参考了这个项目
- [HEN-Cheats-Collection](https://github.com/TeeKay87/HEN-Cheats-Collection) — TeeKay87；内置金手指同步下载所用的社区金手指合集
- [PHU Games Tools](https://github.com/ArkSama) — ArkSama；游戏内 FPS 计数沿用 PHU Games Tools 的 skip-hook 采样（`/dev/dce` scanout 与对 `libSceAgcDriver` 的 DMAP 读取）
- [PS-Game-Patch](https://github.com/illusionyy/PS-Game-Patch) — **illusionyy** 与贡献者；XML 游戏补丁格式与社区补丁规范
- [ps-patch-system](https://github.com/illusionyy/ps-patch-system) — **illusionyy**；强制 120Hz 输出功能（包括 `SceShellCore` 的 `kHFR`/`kVRR` 属性解锁、`libSceVideoOut` 120Hz 输出配置及《神秘海域合集》`libSceVideodec2` 过场帧率修复）并非 OnionHEN 原创，完整思路、特征码与实现均源自原作者 illusionyy 的 `ps-patch-system` 项目

### 实际使用或内嵌

- [PS5 Payload SDK](https://github.com/ps5-payload-dev/sdk) — Prospero 工具链与头文件
- [ps5-payload-dev/elfldr](https://github.com/ps5-payload-dev/elfldr) — 固定版本的首次引导加载器源码；单独构建为端口 9021 使用的 `elfldr-ps5.elf`
- [EchoStretch/kstuff-ng](https://github.com/EchoStretch/kstuff-ng) — 上游 v1.02 内核 payload 源码；嵌入 `OnionHEN.elf` 并在启动时自动加载，同时单独输出 `kstuff.elf` 供诊断/回退使用
- [onionHEN-ftpsrv-plugin](https://github.com/OnionBuddies/onionHEN-ftpsrv-plugin) — 基于 drakmor/ftpsrv 的可选外部 FTP 插件
- [onionHEN-shadowmountplus-plugin](https://github.com/OnionBuddies/onionHEN-shadowmountplus-plugin) — 基于 Drakmor 项目的可选外部 ShadowMount+ 扫描/挂载插件
- [libhijacker](https://github.com/astrelsky/libhijacker) — astrelsky；进程劫持与内核读写
- [NineS](https://github.com/buzzer-re/NineS) — buzzer-re；注入 ShellUI
- [cJSON](https://github.com/DaveGamble/cJSON) — JSON 解析
- [7-Zip LZMA SDK](https://www.7-zip.org/sdk.html) — unpacker 解压
- [miniz](https://github.com/richgel999/miniz) — 金手指文件解压

### 测试人员

即食面、雨之声、大饼电玩、安定区、随风、麒麟、尼克库尔曼、云、啊烦、小小蔡、B站谢锡榆、荆枫、苏打先森、噢、天天向上

也感谢其他参与测试、研究和给出有效反馈的人。

<br>

# 许可证

本项目基于 [GNU General Public License v3.0](LICENSE) 发布。
第三方组件保留各自的许可证与声明。

> OnionHEN 是非官方自制项目，与 Sony Interactive Entertainment 无关。
> 请只在你自己的主机上使用，风险自负。本项目不提供任何担保。
