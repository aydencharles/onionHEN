# 配置项与目录路径说明

<p align="center">
  <b>简体中文</b>
  ·
  <a href="Configuration.md">English</a>
  ·
  <a href="README_ZH.md">返回 README</a>
  ·
  <a href="Usage_ZH.md">使用指南</a>
</p>

绝大多数设置都可以直接在 **★OnionHEN 工具箱** 里修改。仅当你想通过 FTP 或 U 盘手动批量调整时，才需要直接编辑 `config.ini`。

---

## 配置文件位置

OnionHEN 在以下两处读写同一份配置（`schema_version=1`）：

```text
/data/OnionHEN/config.ini
/user/data/OnionHEN/config.ini
```

首次启动且文件不存在时，OnionHEN 会自动生成一份带注释的默认配置文件。

---

## `config.ini` 完整选项表

| 配置项（节.键） | 默认值 | 可选值与说明 |
| --- | --- | --- |
| `meta.schema_version` | `1` | `1` |
| `toolbox.language` | `system` | `system`、`zh-Hans`、`zh-Hant`、`en`、`ja`、`ko`、`fr`、`de`、`it`、`es`、`pt-BR`、`pt-PT`、`pl`、`ru`、`ar`、`th`、`nl`、`fi`、`sv`、`da`、`no`、`tr`、`cs`、`hu`、`el`、`ro`、`vi`、`id`、`uk` |
| `startup.open_after_load` | `none` | `none`（停留当前页）、`home_menu`（返回主菜单） |
| `startup.show_thanks` | `true` | `true`、`false`（启动时是否显示致谢通知） |
| `logging.level` | `info` | `off`、`error`、`warn`、`info`、`debug`、`trace` |
| `logging.max_bytes` | `786432` | `65536`–`67108864`（支持 `k`/`m` 后缀，如 `2m`；保留 3 份轮转备份，总计 4 倍） |
| `pkg.search_paths` | `/data/OnionHEN/pkgs` | 逗号分隔的 `/data` 或 `/mnt` 绝对路径（最多 8 个） |
| `pkg.quick_paths` | `/data/OnionHEN/pkgs,/data/pkg,/data,/data/downloads` | 逗号分隔的快捷目录（最多 8 个；留空禁用） |
| `home_screen.show_title_ids` | `false` | `true`、`false`（主界面显示游戏 Title ID） |
| `game_menu.show_onionhen_options` | `true` | `true`、`false`（游戏 `Options` 菜单显示 OnionHEN 入口） |
| `display.unlock_hfr_vrr` | `false` | `true`、`false`（解锁 HFR/VRR 应用属性） |
| `display.force_120hz` | `false` | `true`、`false`（游戏启动时强制 120Hz 输出） |
| `rest_mode.resume_reinject_delay_seconds` | `10` | `0`–`255` 秒（休眠唤醒后重新注入工具箱前的等待秒数） |
| `cheats.mirror` | `auto` | `auto`（简中走 `cnb.cool`，其他走 `GitHub`）、`github`、`cnb` |
| `app_jailbreak.enabled` | `true` | `true`、`false`（是否监听白名单自制软件提权请求） |
| `app_jailbreak.debug_notifications` | `false` | `true`、`false`（App 越狱成功时是否弹窗通知） |
| `app_jailbreak.exact_title_ids` | `ITEM00001,NPXS39041,PKGI13337,PKGI12345,TOOL00001` | 最多 20 个逗号分隔的 9 位 Title ID，或填 `none` 禁用 |
| `app_jailbreak.title_id_prefixes` | `LAPY` | 逗号分隔的大写前缀，或填 `none` 禁用 |
| `cooling.fan_control` | `automatic` | `automatic`（系统自动）、`temperature_threshold`（手动温度阈值） |
| `cooling.temperature_threshold_celsius` | `77` | `0`–`100`（摄氏度） |
| `overlay.enabled` | `true` | `true`、`false`（是否显示游戏监控条） |
| `overlay.background` | `true` | `true`、`false`（是否显示半透明背景） |
| `overlay.edge` | `top` | `top`（顶部）、`bottom`（底部） |
| `overlay.align` | `center` | `left`、`center`、`right` |
| `overlay.font_size` | `medium` | `small`、`medium`、`large` |
| `overlay.order` | `fps,cpu,gpu,memory,ip,fan` | 逗号分隔的指标从左到右排列顺序 |
| `overlay.show_fps` / `show_cpu` / `show_gpu` / `show_memory` | `true` | `true`、`false` |
| `overlay.cpu_usage_mode` | `average` | `average`（平均占用）、`per_core`（8 核单核占用） |
| `overlay.show_ip_address` | `false` | `true`、`false` |
| `overlay.show_fan_duty` | `false` | `true`、`false`（显示风扇转速百分比） |
| `shortcuts.cheats_menu` | `off` | `off`、`share`、`long_share` 或自定义组合键（如 `l3+r3`、`l2+triangle:300ms`） |
| `shortcuts.toolbox` | `off` | `off`、`share`、`long_share` 或自定义组合键（如 `l2+r3`、`l1+r3:300ms`） |
| `shortcuts.game_monitor` | `off` | `off`、`share`、`long_share` 或自定义组合键（如 `l1+r3:300ms`） |

---

## 常用运行时目录与日志文件

| 路径 | 用途 |
| --- | --- |
| `/data/OnionHEN/config.ini` | 主配置文件 |
| `/data/OnionHEN/plugins/` | 可选外部插件 ELF（FTP、ShadowMount+、DPI v2） |
| `/data/OnionHEN/payloads/` | 自定义独立 `.elf` Payload（及自动启动标记文件） |
| `/data/OnionHEN/cheats/` | 金手指文件（`.json`、`.shn`、`.mc4`、`.ShnExt`） |
| `/data/OnionHEN/cheats_tmp/` | 在线下载金手指时的临时目录（完成后自动清理） |
| `/data/OnionHEN/patches/xml/` | `PS-Game-Patch` 格式 `.xml` 游戏补丁 |
| `/data/OnionHEN/patches/state/` | 各游戏的 XML 补丁开关持久化状态（`<TITLE_ID>.json`） |
| `/data/OnionHEN/pkgs/` | 默认 PKG 安装扫描目录 |
| `/data/OnionHEN/OnionHEN.log` | 主守护进程运行日志 |
| `/data/OnionHEN/OnionHEN_util_daemon.log` | 工具守护进程日志（金手指、补丁、同步等） |
| `/data/OnionHEN/OnionHEN_crash.log` | 崩溃信号与回溯日志（仅异常崩溃时生成） |

---

## XML 游戏补丁格式简述

兼容 [`PS-Game-Patch`](https://github.com/illusionyy/PS-Game-Patch) XML 规范：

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

- 按当前游戏的 `TitleID`、`AppVer`（支持逗号分隔多版本及 `AppVer="mask"` 通配）与 `AppElf` 匹配。
- 支持数据类型：`byte`、`bytes16`、`bytes32`、`bytes64`、`bytes`（单条最大 64 KiB）、`float32`、`float64`、`utf8`、`utf16`、`mask`、`mask_jump32`。
- 关闭补丁时会还原启用前保存的原始字节；若内存中目标字节已被其他途径修改，则会拒绝覆盖以防破坏内存。
