/* Copyright (C) 2026 OnionHEN
 *
 * Lightweight HTTP server (:9080) for Remote PKG Upload/Install and Web UI
 * customization from any phone or PC browser on the local network.
 */
#include "remote_pkg_http.hpp"

#include "daemon_ops.hpp"
#include "elfldr_remote.h"
#include "globalconf.hpp"
#include "miniz.h"
#include "onion_cjson.hpp"
#include "plugin_manager_runtime.hpp"
#include "plugin_ui_bridge_server.hpp"
#include "remote_audio.hpp"
#include "sprx_plugin_manager_runtime.hpp"

#include <onion/fps_sample.h>
#include <onion/ipc_client.hpp>
#include <onion/log.h>
#include <onion/notify.h>
#include <onion/settings.hpp>
#include <onion/version.h>

#include <algorithm>
#include <arpa/inet.h>
#include <atomic>
#include <cctype>
#include <cerrno>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <dirent.h>
#include <fcntl.h>
#include <netdb.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <poll.h>
#include <pthread.h>
#include <string>
#include <string_view>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/statvfs.h>
#include <unistd.h>
#include <vector>

extern "C" int sceKernelGetCpuTemperature(int *cputemp);
extern "C" int sceKernelGetSocSensorTemperature(int sensorId, int *soctime);
extern "C" int sceUserServiceGetForegroundUser(int *userId);
struct WebUiLncAppParam {
  uint32_t sz;
  int user_id;
  uint32_t app_opt;
  uint64_t crash_report;
  uint32_t check_flag;
};
extern "C" int sceLncUtilLaunchApp(const char *tid, const char *argv[],
                                   WebUiLncAppParam *param);

int launch_app_by_tid(const char *tid) {
  int uid = 0;
  if (sceUserServiceGetForegroundUser(&uid) != 0)
    return -1;
  WebUiLncAppParam param{sizeof(WebUiLncAppParam), uid, 0, 0, 0};
  return sceLncUtilLaunchApp(tid, nullptr, &param);
}

namespace onion::daemon::remote_pkg_http {
namespace {

constexpr const char *kPkgStageDir = "/data/OnionHEN/pkgs";
constexpr size_t kIoBufBytes = 2 * 1024 * 1024;
constexpr size_t kCopyBufBytes = 4 * 1024 * 1024;
constexpr size_t kMaxHeaderBytes = 16 * 1024;
constexpr size_t kMaxApiBodyBytes = 1024 * 1024;
constexpr size_t kMaxTextEditBytes = 512 * 1024;
constexpr int kMaxActiveConns = 16;

std::atomic<bool> g_running{false};
std::atomic<int> g_listen_fd{-1};
std::atomic<int> g_active_conns{0};
std::time_t g_start_time = 0;
pthread_t g_thread{};
bool g_thread_started = false;

void tune_socket(int s) {
  int yes = 1;
  (void)setsockopt(s, IPPROTO_TCP, TCP_NODELAY, &yes, sizeof(yes));
#ifdef SO_NOSIGPIPE
  (void)setsockopt(s, SOL_SOCKET, SO_NOSIGPIPE, &yes, sizeof(yes));
#endif
  int buf_sz = static_cast<int>(kIoBufBytes);
  (void)setsockopt(s, SOL_SOCKET, SO_RCVBUF, &buf_sz, sizeof(buf_sz));
  (void)setsockopt(s, SOL_SOCKET, SO_SNDBUF, &buf_sz, sizeof(buf_sz));
  struct timeval tv {};
  tv.tv_sec = 30;
  tv.tv_usec = 0;
  (void)setsockopt(s, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));
  (void)setsockopt(s, SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof(tv));
}

const char kIndexHtmlHead[] = R"HTML(<!DOCTYPE html>
<html lang="en">
<head>
<meta charset="utf-8">
<meta name="viewport" content="width=device-width,initial-scale=1,maximum-scale=1">
<title>OnionHEN Studio • Remote PKG &amp; Control</title>
<style>
:root{
  --bg:#070b14;--panel:rgba(16,22,36,.84);--panel2:rgba(24,33,54,.72);--input:rgba(8,12,20,.8);
  --border:rgba(255,255,255,.10);--text:#eef2ff;--muted:#94a3b8;
  --accent:#38bdf8;--accent2:#818cf8;--glow1:rgba(56,189,248,.18);--glow2:rgba(129,140,248,.15);
  --ok:#22c55e;--warn:#f59e0b;--err:#ef4444;--pad:18px;--gap:16px;--rad:16px;
}
[data-theme="ps5"]{--bg:#040919;--panel:rgba(10,20,46,.86);--panel2:rgba(17,32,68,.75);--accent:#0099ff;--accent2:#60a5fa;--glow1:rgba(0,153,255,.22);--glow2:rgba(96,165,250,.18);}
[data-theme="crimson"]{--bg:#12070d;--panel:rgba(32,14,24,.86);--panel2:rgba(48,20,36,.74);--accent:#fb7185;--accent2:#f43f5e;--glow1:rgba(251,113,133,.20);--glow2:rgba(244,63,94,.16);}
[data-theme="emerald"]{--bg:#05110d;--panel:rgba(12,30,24,.86);--panel2:rgba(18,44,35,.74);--accent:#34d399;--accent2:#10b981;--glow1:rgba(52,211,153,.20);--glow2:rgba(16,185,129,.16);}
[data-theme="amber"]{--bg:#120d05;--panel:rgba(32,22,10,.86);--panel2:rgba(46,32,14,.74);--accent:#fbbf24;--accent2:#f97316;--glow1:rgba(251,191,36,.20);--glow2:rgba(249,115,22,.16);}
[data-theme="violet"]{--bg:#0d0816;--panel:rgba(24,16,42,.86);--panel2:rgba(36,24,62,.74);--accent:#c084fc;--accent2:#8b5cf6;--glow1:rgba(192,132,252,.20);--glow2:rgba(139,92,246,.16);}
[data-theme="light"]{
  --bg:#f1f5f9;--panel:rgba(255,255,255,.92);--panel2:rgba(241,245,249,.9);--input:#ffffff;
  --border:rgba(15,23,42,.12);--text:#0f172a;--muted:#475569;
  --accent:#0284c7;--accent2:#6366f1;--glow1:rgba(2,132,199,.12);--glow2:rgba(99,102,241,.10);
}
[data-density="compact"]{--pad:12px;--gap:10px;--rad:12px;}
*{box-sizing:border-box}
::-webkit-scrollbar{width:7px;height:7px}
::-webkit-scrollbar-thumb{background:rgba(148,163,184,.28);border-radius:999px}
@keyframes fadeSlideUp{from{opacity:0;transform:translateY(8px)}to{opacity:1;transform:none}}
@keyframes shimmer{0%{background-position:0% 0%}100%{background-position:200% 0%}}
@keyframes pulseGlow{0%,100%{box-shadow:0 0 14px var(--glow1)}50%{box-shadow:0 0 26px var(--glow1),0 0 10px var(--glow2)}}
body{
  margin:0;min-height:100vh;color:var(--text);transition:background .3s ease,color .25s ease;
  font-family:-apple-system,BlinkMacSystemFont,"Segoe UI",Roboto,sans-serif;
  background:radial-gradient(1200px 600px at 10% -10%,var(--glow1),transparent 60%),
             radial-gradient(900px 500px at 95% 0%,var(--glow2),transparent 55%),
             linear-gradient(rgba(255,255,255,.02) 1px,transparent 1px),
             linear-gradient(90deg,rgba(255,255,255,.02) 1px,transparent 1px),
             var(--bg);
  background-size:auto,auto,36px 36px,36px 36px,auto;
}
.wrap{max-width:1200px;margin:0 auto;padding:20px 16px 52px}
.top{display:flex;flex-wrap:wrap;align-items:center;justify-content:space-between;gap:12px;margin-bottom:20px}
.brand{display:flex;align-items:center;gap:12px}
.logo{
  width:44px;height:44px;border-radius:14px;display:grid;place-items:center;font-weight:800;
  background:linear-gradient(135deg,var(--accent),var(--accent2));color:#06101c;font-size:20px;
  animation:pulseGlow 3.2s ease-in-out infinite;transition:transform .25s ease;
}
.logo:hover{transform:rotate(-6deg) scale(1.06)}
.title{font-size:20px;font-weight:700;letter-spacing:-.2px}
.sub{font-size:12px;color:var(--muted)}
.pills{display:flex;gap:8px;flex-wrap:wrap;align-items:center}
.pill{
  font-size:12px;padding:6px 11px;border-radius:999px;background:var(--panel);
  border:1px solid var(--border);color:var(--muted);backdrop-filter:blur(10px);transition:.2s;
}
.pill b{color:var(--text)}
.tabs{display:flex;gap:8px;margin-bottom:18px;flex-wrap:wrap}
.tab{
  border:1px solid var(--border);background:var(--panel);color:var(--muted);
  padding:9px 14px;border-radius:12px;cursor:pointer;font-weight:600;font-size:13px;
  transition:transform .16s ease,background .2s ease,color .2s ease,box-shadow .2s ease;
}
.tab:hover{transform:translateY(-1px);border-color:var(--accent);color:var(--text)}
.tab.active{
  background:linear-gradient(135deg,var(--accent),var(--accent2));color:#07111e;border-color:transparent;
  box-shadow:0 6px 20px var(--glow1);
}
.grid{display:grid;grid-template-columns:1fr;gap:var(--gap);animation:fadeSlideUp .22s ease}
@media(min-width:760px){.grid.two{grid-template-columns:1.15fr .85fr}}
.card{
  background:var(--panel);backdrop-filter:blur(16px);border:1px solid var(--border);
  border-radius:var(--rad);padding:var(--pad);box-shadow:0 12px 32px rgba(0,0,0,.22);
  transition:border-color .2s ease,box-shadow .2s ease;
}
.card h2{margin:0 0 12px;font-size:15px;display:flex;align-items:center;justify-content:space-between;gap:8px;flex-wrap:wrap}
.drop{
  border:2px dashed var(--border);border-radius:14px;padding:28px 16px;text-align:center;
  cursor:pointer;transition:.2s ease;background:var(--panel2);
}
.drop:hover,.drop.over{border-color:var(--accent);transform:translateY(-2px);box-shadow:0 8px 24px var(--glow1)}
.drop p{margin:6px 0 0;font-size:12px;color:var(--muted)}
.btn{
  border:0;border-radius:10px;padding:10px 14px;font-weight:600;font-size:13px;cursor:pointer;
  background:linear-gradient(135deg,var(--accent),var(--accent2));color:#07111e;
  transition:transform .14s ease,filter .18s ease,box-shadow .18s ease;
}
.btn:hover:not(:disabled){transform:translateY(-1px);filter:brightness(1.06);box-shadow:0 4px 14px var(--glow1)}
.btn:active:not(:disabled){transform:scale(.97)}
.btn:disabled{opacity:.42;cursor:not-allowed}
.btn.sec{background:rgba(148,163,184,.14);color:var(--text);border:1px solid var(--border)}
.btn.danger{background:rgba(239,68,68,.16);color:#fca5a5;border:1px solid rgba(239,68,68,.35)}
[data-theme="light"] .btn.danger{color:#dc2626}
.row{display:flex;gap:10px;align-items:center;flex-wrap:wrap}
input[type=text],input[type=url],select,textarea{
  background:var(--input);color:var(--text);border:1px solid var(--border);border-radius:10px;
}
input[type=text],input[type=url]{width:100%;padding:10px 12px;font-size:13px;outline:none;transition:border-color .18s}
input[type=text]:focus,input[type=url]:focus{border-color:var(--accent);box-shadow:0 0 0 3px var(--glow1)}
.bar{height:10px;border-radius:999px;background:rgba(148,163,184,.16);overflow:hidden;margin:10px 0 6px}
.bar>i{
  display:block;height:100%;width:0%;transition:width .2s ease;
  background:linear-gradient(90deg,var(--accent),var(--accent2),var(--accent));background-size:200% 100%;
  animation:shimmer 1.8s linear infinite;
}
.list{display:flex;flex-direction:column;gap:8px;max-height:380px;overflow:auto}
.item{
  display:flex;align-items:center;justify-content:space-between;gap:10px;
  padding:10px 12px;border-radius:12px;background:var(--panel2);border:1px solid var(--border);
  transition:transform .14s ease,border-color .16s ease,background .16s ease;
}
.item:hover{border-color:var(--accent);transform:translateX(2px)}
.item .name{font-size:13px;font-weight:600;word-break:break-all}
.item .meta{font-size:11px;color:var(--muted)}
.theme-grid{display:grid;grid-template-columns:repeat(auto-fit,minmax(130px,1fr));gap:10px;margin-top:8px;width:100%}
.theme-card{
  padding:10px 12px;border-radius:12px;border:2px solid var(--border);background:var(--panel2);
  cursor:pointer;display:flex;align-items:center;gap:10px;font-size:12px;font-weight:600;transition:.18s ease;
}
.theme-card:hover{transform:translateY(-2px);border-color:var(--accent)}
.theme-card.active{border-color:var(--accent);box-shadow:0 4px 16px var(--glow1)}
.theme-dot{width:22px;height:22px;border-radius:999px;flex-shrink:0}
.switch{display:flex;align-items:center;justify-content:space-between;padding:9px 0;border-bottom:1px solid var(--border);font-size:13px}
.switch:last-child{border-bottom:0}
.swatches{display:flex;gap:10px;flex-wrap:wrap}
.swatch{
  width:30px;height:30px;border-radius:999px;cursor:pointer;border:2px solid transparent;
}
.swatch.active{border-color:#fff;transform:scale(1.1)}
.toast{
  position:fixed;right:16px;bottom:16px;background:#111827;border:1px solid var(--border);
  padding:11px 14px;border-radius:12px;font-size:13px;box-shadow:0 10px 30px rgba(0,0,0,.45);
  display:none;z-index:50;max-width:340px;
}
.fm-panes{display:grid;grid-template-columns:1fr;gap:14px}
.fm-panes.dual{grid-template-columns:repeat(auto-fit,minmax(380px,1fr))}
.fm-pane{border:1px solid var(--border);border-radius:14px;padding:12px;background:rgba(8,12,20,.45)}
.fm-pane.active{border-color:var(--accent)}
.fm-pane.dropover{border-color:var(--accent);background:rgba(56,189,248,.08)}
.chip{
  display:inline-flex;align-items:center;gap:6px;padding:5px 10px;border-radius:999px;
  font-size:11px;font-weight:600;background:rgba(255,255,255,.07);border:1px solid var(--border);
  color:var(--text);cursor:pointer;
}
.chip.usb{border-color:rgba(52,211,153,.45);color:#6ee7b7}
.chip.cur{border-color:var(--accent);background:rgba(56,189,248,.16)}
.item.sel{border-color:var(--accent);background:rgba(56,189,248,.10)}
.crumbs{display:flex;align-items:center;gap:4px;flex-wrap:wrap;margin-bottom:8px;font-size:12px}
.crumb{
  padding:3px 8px;border-radius:7px;background:rgba(255,255,255,.06);border:1px solid var(--border);
  color:var(--text);cursor:pointer;font-weight:600;
}
.crumb:hover{border-color:var(--accent)}
.crumb-sep{color:var(--muted);font-size:11px}
.hidden{display:none!important}
.ggrid{display:grid;grid-template-columns:repeat(auto-fill,minmax(145px,1fr));gap:10px}
.gcard{background:var(--panel2);border:1px solid var(--border);border-radius:12px;padding:10px;display:flex;flex-direction:column;gap:6px;transition:transform .15s,border-color .15s}
.gcard:hover{transform:translateY(-2px);border-color:var(--accent)}
.mgrid{display:grid;grid-template-columns:repeat(auto-fill,minmax(160px,1fr));gap:10px}
.mcard{background:var(--panel2);border:1px solid var(--border);border-radius:12px;overflow:hidden;cursor:pointer;transition:transform .15s,border-color .15s}
.mcard:hover{transform:translateY(-2px);border-color:var(--accent)}
.mob-bar{display:none;position:fixed;bottom:0;left:0;right:0;z-index:75;background:var(--panel);backdrop-filter:blur(16px);border-top:1px solid var(--border);padding:6px 8px;justify-content:space-around}
.mob-bar button{background:none;border:none;color:var(--muted);font-size:11px;display:flex;flex-direction:column;align-items:center;gap:2px;cursor:pointer}
.mob-bar button.active{color:var(--accent);font-weight:700}
@media(max-width:720px){.mob-bar{display:flex}body{padding-bottom:66px}}
</style>
</head>
<body>
<div class="wrap">
  <div class="top">
    <div class="brand">
      <div class="logo">O</div>
      <div>
        <div class="title">OnionHEN Studio</div>
        <div class="sub" id="subInfo">PS5 Remote PKG Installer &amp; Live Customizer</div>
      </div>
    </div>
    <div class="pills">
      <div class="pill">🎮 <b id="gameState">Home</b></div>
      <div class="pill">🌡️ <b id="tempState">--</b></div>
      <div class="pill">💾 <b id="freeSpace">--</b></div>
      <div class="pill">🧩 <b id="bridgeState">--</b></div>
      <a id="ps4mPill" class="pill hidden" href="#" target="_blank" style="text-decoration:none;border-color:var(--accent);color:var(--accent)">🔗 PS4Mount :8770</a>
      <button id="qrBtn" class="pill" style="cursor:pointer" title="Mobile QR Quick Connect">📱 QR</button>
      <button id="cmdBtn" class="pill" style="cursor:pointer" title="Command Palette (Ctrl+K)">⌘</button>
      <select id="quickTheme" title="Switch Theme" style="padding:5px 9px;font-size:12px;border-radius:999px;cursor:pointer">
        <option value="cyan">🎨 Cyber Cyan</option>
        <option value="ps5">💙 PS5 Cobalt</option>
        <option value="crimson">❤️ Crimson</option>
        <option value="emerald">💚 Emerald</option>
        <option value="amber">🧡 Sunset</option>
        <option value="violet">💜 Violet</option>
        <option value="light">☀️ Light Frost</option>
      </select>
    </div>
  </div>

  <div class="tabs">
    <button class="tab active" data-tab="pkg">📦 Remote PKG</button>
    <button class="tab" data-tab="fm">📂 File Manager</button>
    <button class="tab" data-tab="games">🕹️ Games</button>
    <button class="tab" data-tab="media">📸 Media</button>
    <button class="tab" data-tab="music">🎵 Remote Music</button>
    <button class="tab" data-tab="cheats">🎮 Cheats &amp; Patches</button>
    <button class="tab" data-tab="tools">🔌 Payloads &amp; Plugins</button>
    <button class="tab" data-tab="logs">📜 Logs</button>
    <button class="tab" data-tab="cfg">⚙️ Console Settings</button>
    <button class="tab" data-tab="ui">🎨 Themes &amp; UI</button>
  </div>

  <div id="tab-pkg" class="grid two">
    <div class="card">
      <h2>Upload &amp; Install PKG</h2>
      <div class="drop" id="dropZone">
        <strong>Tap to choose .pkg or drag &amp; drop here</strong>
        <p>Streams directly to your selected PS5 or USB folder</p>
        <input id="fileInput" type="file" accept=".pkg" class="hidden">
      </div>
      <div class="row" style="margin-top:10px;justify-content:space-between">
        <label style="font-size:12px;display:flex;align-items:center;gap:6px">
          Save to:
          <select id="pkgTargetDir" style="background:#0b0f17;color:#eef2ff;border:1px solid var(--border);padding:5px 8px;border-radius:8px;font-size:12px">
            <option value="/data/OnionHEN/pkgs">/data/OnionHEN/pkgs</option>
          </select>
        </label>
        <label style="font-size:13px;display:flex;align-items:center;gap:6px">
          <input type="checkbox" id="autoInstall" checked> Auto-install
        </label>
        <button class="btn" id="uploadBtn" disabled>Upload PKG</button>
      </div>
      <div class="bar"><i id="upBar"></i></div>
      <div class="sub" id="upStat">Idle</div>

      <h2 style="margin-top:20px">Install from HTTP URL</h2>
      <div class="row">
        <input id="urlInput" type="url" placeholder="http://192.168.x.x:8000/game.pkg">
        <button class="btn" id="urlBtn">Fetch &amp; Install</button>
      </div>
      <h2 style="margin-top:20px">🏪 Custom Homebrew Feed (LAN JSON)</h2>
      <div class="row" style="margin-bottom:8px">
        <input id="feedUrlInput" type="url" placeholder="http://192.168.x.x:8000/feed.json">
        <button class="btn sec" id="feedFetchBtn">Load Feed</button>
      </div>
      <div class="list" id="feedList" style="max-height:170px"></div>
    </div>

    <div class="card">
      <h2>
        <span>Staged PKGs</span>
        <span class="row">
          <label class="row" style="gap:4px;font-size:11px"><input type="checkbox" id="pkgAutoDel"> Auto-del</label>
          <button class="btn" style="padding:5px 10px;font-size:12px" id="pkgInstallSelBtn" disabled>Install Selected</button>
          <button class="btn sec" style="padding:5px 10px;font-size:12px" id="refreshBtn">Refresh</button>
        </span>
      </h2>
      <div class="bar" style="height:7px"><i id="diskBar"></i></div>
      <div class="sub" id="diskLabel" style="margin-bottom:4px">/data storage</div>
      <div class="sub" id="storageBreakdown" style="margin-bottom:10px"></div>
      <div class="list" id="pkgList"></div>
    </div>
  </div>

  <div id="tab-fm" class="grid hidden">
    <div class="card hidden" id="fmTaskCard">
      <h2>
        <span id="fmTaskTitle">Transferring...</span>
        <button class="btn danger" style="padding:5px 10px;font-size:12px" id="fmTaskCancelBtn">Cancel</button>
      </h2>
      <div class="bar"><i id="fmTaskBar"></i></div>
      <div class="sub" id="fmTaskStat">Preparing...</div>
    </div>

    <div class="card">
      <h2>
        <span>📂 PS5 File Manager <span class="sub" id="fmClipStat">Clipboard empty</span></span>
        <span class="row">
          <button class="btn sec" style="padding:6px 10px;font-size:12px" id="fmBackupSavesBtn" title="Copy PS5 savedata folders to USB">💾 Saves → USB</button>
          <button class="btn sec" style="padding:6px 10px;font-size:12px" id="fmBackupLocalBtn" title="Backup PS5 savedata to /data/OnionHEN/backups/savedata">📁 Saves → Local</button>
          <button class="btn sec" style="padding:6px 10px;font-size:12px" id="fmRefreshDrivesBtn" title="Rescan USB & internal drives">🔄 Refresh Drives</button>
          <button class="btn sec" style="padding:6px 10px;font-size:12px" id="fmDualBtn" title="Show two folders side-by-side for easy USB transfers">⇄ Dual Pane (USB ↔ PS5)</button>
        </span>
      </h2>
      <div class="row" id="fmRoots" style="margin-bottom:10px"></div>
      <div class="row" style="margin-bottom:8px">
        <input id="fmGlobalQ" type="text" placeholder="Global search in active drive (e.g. .pkg, param.sfo)..." style="flex:1;padding:6px 10px;font-size:12px">
        <button class="btn sec" style="padding:5px 10px;font-size:12px" id="fmGlobalGoBtn">🔍 Search</button>
        <button class="btn sec" style="padding:5px 10px;font-size:12px" id="fmBigFilesBtn">🐘 &gt;100MB</button>
      </div>
      <div class="list hidden" id="fmSearchRes" style="max-height:180px;margin-bottom:10px"></div>
      <div class="row" style="margin-bottom:10px;padding:8px 10px;border-radius:10px;background:rgba(255,255,255,.04);border:1px solid var(--border)">
        <label class="row" style="gap:6px;font-size:12px;cursor:pointer" title="Select or deselect all visible items"><input type="checkbox" id="fmSelAll"> All</label>
        <button class="btn sec" style="padding:6px 10px;font-size:12px" id="fmCopySelBtn" disabled title="Copy selected items to clipboard">📋 Copy</button>
        <button class="btn sec" style="padding:6px 10px;font-size:12px" id="fmCutSelBtn" disabled title="Cut (move) selected items to clipboard">✂️ Move</button>
        <button class="btn sec" style="padding:6px 10px;font-size:12px" id="fmPasteBtn" disabled title="Paste clipboard items into active folder">📌 Paste Here</button>
        <button class="btn danger" style="padding:6px 10px;font-size:12px" id="fmDelSelBtn" disabled title="Delete selected items">🗑️ Delete</button>
        <button class="btn hidden" style="padding:6px 10px;font-size:12px" id="fmInstallPkgsBtn" title="Install selected .pkg files">📦 Install PKGs</button>
        <button class="btn hidden" style="padding:6px 10px;font-size:12px" id="fmCopyOtherBtn" disabled title="Copy selected items directly to the other pane">📋 Copy → Other</button>
        <button class="btn sec hidden" style="padding:6px 10px;font-size:12px" id="fmMoveOtherBtn" disabled title="Move selected items directly to the other pane">✂️ Move → Other</button>
        <label class="row" style="gap:6px;font-size:12px;margin-left:auto;cursor:pointer" title="Overwrite existing files without asking">
          <input type="checkbox" id="fmOverwrite"> Overwrite
        </label>
        <select id="fmSort" title="Sort order" style="background:#0b0f17;color:#eef2ff;border:1px solid var(--border);padding:5px 8px;border-radius:8px;font-size:12px">
          <option value="az">🔤 Name A–Z</option>
          <option value="za">🔤 Name Z–A</option>
          <option value="szd">📊 Size ↓</option>
          <option value="sza">📊 Size ↑</option>
        </select>
      </div>
      <div class="fm-panes" id="fmPanes">
        <div class="fm-pane active" id="fmPane0">
          <div class="crumbs" id="fmCrumbs0"></div>
          <div class="row" style="margin-bottom:8px">
            <button class="btn sec" style="padding:7px 10px;font-size:12px" id="fmUp0" title="Go to parent folder">⬆️ Up</button>
            <input id="fmPath0" type="text" value="/data" style="flex:1;min-width:140px">
            <button class="btn" style="padding:7px 11px;font-size:12px" id="fmGo0" title="Open path">➡️ Go</button>
            <button class="btn sec" style="padding:7px 10px;font-size:12px" id="fmMkdir0" title="Create new folder">📁+ Folder</button>
            <button class="btn sec" style="padding:7px 10px;font-size:12px" id="fmTouch0" title="Create new empty file">📄+ File</button>
            <button class="btn sec" style="padding:7px 10px;font-size:12px" id="fmUpFile0" title="Upload files from PC/phone">📤 Upload</button>
            <input id="fmFileInput0" type="file" multiple class="hidden">
          </div>
          <div class="row" style="margin-bottom:8px;justify-content:space-between">
            <input id="fmSearch0" type="text" placeholder="🔍 Filter files in folder..." style="flex:1">
            <span class="sub" id="fmDisk0">--</span>
          </div>
          <div class="list" id="fmList0" style="max-height:430px"></div>
        </div>
        <div class="fm-pane hidden" id="fmPane1">
          <div class="crumbs" id="fmCrumbs1"></div>
          <div class="row" style="margin-bottom:8px">
            <button class="btn sec" style="padding:7px 10px;font-size:12px" id="fmUp1" title="Go to parent folder">⬆️ Up</button>
            <input id="fmPath1" type="text" value="/mnt/usb0" style="flex:1;min-width:140px">
            <button class="btn" style="padding:7px 11px;font-size:12px" id="fmGo1" title="Open path">➡️ Go</button>
            <button class="btn sec" style="padding:7px 10px;font-size:12px" id="fmMkdir1" title="Create new folder">📁+ Folder</button>
            <button class="btn sec" style="padding:7px 10px;font-size:12px" id="fmTouch1" title="Create new empty file">📄+ File</button>
            <button class="btn sec" style="padding:7px 10px;font-size:12px" id="fmUpFile1" title="Upload files from PC/phone">📤 Upload</button>
            <input id="fmFileInput1" type="file" multiple class="hidden">
          </div>
          <div class="row" style="margin-bottom:8px;justify-content:space-between">
            <input id="fmSearch1" type="text" placeholder="🔍 Filter files in folder..." style="flex:1">
            <span class="sub" id="fmDisk1">--</span>
          </div>
          <div class="list" id="fmList1" style="max-height:430px"></div>
        </div>
      </div>
    </div>
    <div class="card hidden" id="fmEditorCard">
      <h2>Text Editor <span class="sub" id="fmEditPath"></span></h2>
      <textarea id="fmEditArea" style="width:100%;min-height:240px;background:#070b12;color:#eef2ff;border:1px solid var(--border);border-radius:10px;padding:10px;font-family:monospace;font-size:12px"></textarea>
      <div class="row" style="margin-top:10px;justify-content:flex-end">
        <button class="btn sec" id="fmEditClose">Close</button>
        <button class="btn" id="fmEditSave">Save File</button>
      </div>
    </div>
  </div>

  <div id="tab-games" class="grid two hidden">
    <div class="card">
      <h2>
        <span>🕹️ Installed Games</span>
        <span class="row">
          <input id="gameSearch" type="text" placeholder="Filter Title / ID..." style="width:150px;padding:6px 10px;font-size:12px">
          <button class="btn sec" style="padding:5px 10px;font-size:12px" id="gameViewBtn">▦ Grid</button>
          <button class="btn sec" style="padding:5px 10px;font-size:12px" id="gamesRefreshBtn">Refresh</button>
        </span>
      </h2>
      <div class="list" id="gamesList" style="max-height:460px"></div>
    </div>
    <div class="grid">
      <div class="card">
        <h2>
          <span>💾 Save Backups &amp; Restore</span>
          <button class="btn sec" style="padding:5px 10px;font-size:12px" id="saveBackupsRefreshBtn">Refresh</button>
        </h2>
        <div class="list" id="saveBackupsList" style="max-height:175px"></div>
      </div>
      <div class="card">
        <h2>
          <span>🏆 Trophies <span class="sub" id="trophySub"></span></span>
          <span class="row">
            <button class="btn sec" style="padding:4px 8px;font-size:11px" onclick="backupTrophies('usb')">💾 →USB</button>
            <button class="btn sec" style="padding:4px 8px;font-size:11px" onclick="backupTrophies('local')">📁 →Local</button>
          </span>
        </h2>
        <div class="list" id="trophyList" style="max-height:140px"></div>
      </div>
      <div class="card">
        <h2>
          <span>💿 ps4mount Games <span class="sub" id="ps4mStatusSub">(:8770)</span></span>
          <span class="row">
            <button class="btn sec" style="padding:5px 10px;font-size:12px" id="ps4mRescanBtn">Rescan</button>
            <button class="btn sec" style="padding:5px 10px;font-size:12px" id="ps4mRefreshBtn">Refresh</button>
          </span>
        </h2>
        <div class="list" id="ps4mGamesList" style="max-height:210px"></div>
      </div>
    </div>
  </div>

  <div id="tab-cheats" class="grid two hidden">
    <div class="card">
      <h2>
        <span>Running Game Cheats <span class="sub" id="cheatTidSub">--</span></span>
        <span class="row">
          <button class="btn sec" style="padding:5px 10px;font-size:12px" id="cheatSyncBtn">Sync Cheats Repo</button>
          <button class="btn sec" style="padding:5px 10px;font-size:12px" id="cheatRefreshBtn">Refresh</button>
        </span>
      </h2>
      <div class="row" style="margin-bottom:8px">
        <input id="cheatImportUrl" type="url" placeholder="http://192.168.x.x:8000/cheats.zip (LAN HTTP)">
        <button class="btn sec" id="cheatImportBtn">Import URL</button>
      </div>
      <div class="list" id="cheatList"></div>
    </div>
    <div class="card">
      <h2>XML Game Patches</h2>
      <div class="list" id="patchList" style="margin-bottom:14px"></div>
      <h2>
        <span>📁 Local Cheat Files <span class="sub">(/data/OnionHEN/cheats)</span></span>
        <span class="row">
          <button class="btn sec" style="padding:4px 9px;font-size:11px" id="cheatFileUpBtn">📤 Upload</button>
          <input id="cheatFileUpIn" type="file" accept=".json,.shn,.mc4,.zip" multiple class="hidden">
        </span>
      </h2>
      <div class="list" id="cheatFilesList" style="max-height:220px"></div>
    </div>
  </div>

  <div id="tab-music" class="grid two hidden">
    <div class="card">
      <h2>
        <span>🎵 Remote Music Player (Zero Copy)</span>
        <span class="sub" id="rmState">Idle</span>
      </h2>
      <div class="drop" id="rmDrop" style="padding:18px;margin-bottom:12px">
        <div style="font-size:22px">🎧</div>
        <div><b>Tap to Pick Music Files</b> or drag &amp; drop files/folders here</div>
        <div class="sub">MP3, M4A/AAC, FLAC, OGG, WAV, OPUS — streams live to PS5 speakers without copying</div>
        <div class="row" style="justify-content:center;gap:8px;margin-top:8px">
          <button type="button" class="btn" style="padding:6px 12px;font-size:12px" id="rmPickFilesBtn">🎵 Select Files</button>
          <button type="button" class="btn sec" style="padding:6px 12px;font-size:12px" id="rmPickFolderBtn">📁 Select Folder</button>
        </div>
      </div>
      <input id="rmFileIn" type="file" accept="audio/*" multiple style="position:fixed;left:-9999px;width:1px;height:1px;opacity:0">
      <input id="rmFolderIn" type="file" webkitdirectory style="position:fixed;left:-9999px;width:1px;height:1px;opacity:0">
      <div style="padding:12px;border-radius:12px;background:rgba(255,255,255,.04);border:1px solid var(--border);margin-bottom:12px">
        <div style="font-weight:700;font-size:15px;margin-bottom:4px" id="rmTitle">No track selected</div>
        <div class="row" style="justify-content:space-between;margin-bottom:6px">
          <span class="sub" id="rmTime">0:00 / 0:00</span>
          <span class="sub" id="rmBuf">Buffer: 0.0s</span>
        </div>
        <input id="rmSeek" type="range" min="0" max="1000" value="0" style="width:100%;margin-bottom:10px">
        <div class="row" style="justify-content:center;gap:8px;margin-bottom:10px">
          <button class="btn sec" id="rmPrevBtn">⏮️ Prev</button>
          <button class="btn" id="rmPlayBtn">▶️ Play</button>
          <button class="btn sec" id="rmStopBtn">⏹️ Stop</button>
          <button class="btn sec" id="rmNextBtn">⏭️ Next</button>
          <button class="btn sec" id="rmLoopBtn" title="Repeat">🔁 Off</button>
          <button class="btn sec" id="rmShufBtn" title="Shuffle">🔀 Off</button>
        </div>
        <div class="row" style="gap:10px">
          <span class="sub">🔊 PS5 Volume</span>
          <input id="rmVol" type="range" min="0" max="100" value="85" style="flex:1">
          <span class="sub" id="rmVolTxt">85%</span>
        </div>
      </div>
    </div>
    <div class="card">
      <h2>
        <span>🎼 Playlist Queue <span class="sub" id="rmCount">(0)</span></span>
        <span class="row">
          <button type="button" class="btn sec" style="padding:5px 10px;font-size:12px" id="rmAddBtn">+ Songs</button>
          <button type="button" class="btn sec" style="padding:5px 10px;font-size:12px" id="rmAddDirBtn">📁 Folder</button>
          <button class="btn danger" style="padding:5px 10px;font-size:12px" id="rmClrBtn">Clear</button>
        </span>
      </h2>
      <div class="list" id="rmQueue" style="max-height:420px"></div>
    </div>
  </div>

  <div id="tab-tools" class="grid two hidden">
    <div class="card">
      <h2>
        <span>Plugins</span>
        <span class="row">
          <button class="btn danger" style="padding:5px 10px;font-size:12px" id="killGameBtn">Kill Game</button>
          <button class="btn sec" style="padding:5px 10px;font-size:12px" id="restartUiBtn">Restart ShellUI</button>
          <button class="btn sec" style="padding:5px 10px;font-size:12px" id="toolsRefreshBtn">Refresh</button>
        </span>
      </h2>
      <div class="list" id="pluginList"></div>
    </div>
    <div class="card">
      <h2>
        <span>🌡️ Telemetry &amp; Safety</span>
        <span class="row">
          <button class="btn sec" style="padding:4px 8px;font-size:11px" onclick="setFanPreset(80)">Silent</button>
          <button class="btn sec" style="padding:4px 8px;font-size:11px" onclick="setFanPreset(72)">Balanced</button>
          <button class="btn sec" style="padding:4px 8px;font-size:11px" onclick="setFanPreset(62)">Cool</button>
        </span>
      </h2>
      <svg id="tempSvg" viewBox="0 0 300 54" style="width:100%;height:54px;background:var(--panel2);border:1px solid var(--border);border-radius:10px;margin-bottom:8px"></svg>
      <div class="sub" id="procMetaLine" style="margin-bottom:10px">Active Game: --</div>
      <div class="row" style="margin-bottom:10px">
        <button class="btn sec" style="font-size:11px" onclick="backupDb('usb')">🛡️ Backup DB→USB</button>
        <button class="btn sec" style="font-size:11px" onclick="backupDb('local')">🛡️ Backup DB→Local</button>
        <button class="btn sec" style="font-size:11px" onclick="restoreDb()">♻️ Restore DB</button>
        <button class="btn sec" style="font-size:11px" onclick="cleanTmp()">🧹 Clean Temp</button>
        <button class="btn" style="font-size:11px" onclick="location.href='/api/system/diag_zip'">📦 Export Diag .zip</button>
      </div>
      <div class="row" style="margin-bottom:14px">
        <input id="notifyMsgInput" type="text" placeholder="Send PS5 on-screen notification..." style="padding:6px 10px;font-size:12px">
        <button class="btn sec" style="font-size:12px" id="notifySendBtn">🔔 Notify TV</button>
        <button class="btn danger" style="font-size:12px" id="shutdownStackBtn">⏻ Stop OnionHEN</button>
      </div>
      <div id="elfDropZone" class="drop" style="padding:14px;margin-bottom:8px">
        ⚡ Drop any <b>.elf</b> / <b>.bin</b> payload here to upload &amp; inject immediately
        <input id="elfDropInput" type="file" accept=".elf,.bin" multiple class="hidden">
        <div id="elfDropProg" class="hidden" style="margin-top:8px">
          <div class="bar"><i id="elfDropBar"></i></div>
          <div class="sub" id="elfDropStat"></div>
        </div>
      </div>
      <div class="row" id="elfRecentList" style="margin-bottom:14px"></div>
      <h2>
        <span>⚡ LAN Speedtest &amp; 📋 Mounts</span>
        <span class="row">
          <a class="btn sec" style="padding:4px 8px;font-size:11px;text-decoration:none" href="/metrics" target="_blank">📡 /metrics</a>
          <button class="btn" style="padding:4px 9px;font-size:11px" id="spdBtn">Run Speedtest</button>
        </span>
      </h2>
      <div class="sub" id="spdRes" style="margin-bottom:8px">Idle — measures PS5 ↔ Browser throughput</div>
      <div class="list" id="mountsList" style="max-height:130px;margin-bottom:14px"></div>
      <h2>User Payloads (.elf)</h2>
      <div class="list" id="payloadList"></div>
      <h2 style="margin-top:16px">SPRX Plugins</h2>
      <div class="list" id="sprxList"></div>
    </div>
  </div>

  <div id="tab-logs" class="grid hidden">
    <div class="card">
      <h2>
        <span>Console &amp; Daemon Logs</span>
        <span class="row">
          <select id="logSel" style="background:#0b0f17;color:#eef2ff;border:1px solid var(--border);padding:5px 8px;border-radius:8px;font-size:12px"></select>
          <label class="row" style="gap:5px;font-size:12px"><input type="checkbox" id="logAuto"> Auto-refresh</label>
          <button class="btn sec" style="padding:5px 10px;font-size:12px" id="logRefreshBtn">Refresh</button>
          <button class="btn sec" style="padding:5px 10px;font-size:12px" id="logDlBtn">Download</button>
        </span>
      </h2>
      <div class="row" style="margin-bottom:8px">
        <input id="logFilter" type="text" placeholder="Filter log lines...">
      </div>
      <textarea id="logView" readonly style="width:100%;min-height:380px;background:#070b12;color:#cbd5e1;border:1px solid var(--border);border-radius:10px;padding:10px;font-family:monospace;font-size:11px"></textarea>
    </div>
  </div>

  <div id="tab-cfg" class="grid hidden">
    <div class="card">
      <h2>Live OnionHEN Settings (config.ini)</h2>
      <div class="switch">
        <span>Manual Fan Control</span>
        <input type="checkbox" id="cfgFanEn">
      </div>
      <div class="switch">
        <span>Fan Target Temp: <b id="fanVal">65</b>&deg;C</span>
        <input type="range" id="cfgFanTemp" min="45" max="85" value="65">
      </div>
      <div class="switch"><span>Force 120Hz Output</span><input type="checkbox" id="cfg120"></div>
      <div class="switch"><span>Unlock HFR / VRR Attributes</span><input type="checkbox" id="cfgHfrVrr"></div>
      <div class="switch"><span>Display Title IDs on Home</span><input type="checkbox" id="cfgTids"></div>
      <div class="switch"><span>Game Monitor Overlay</span><input type="checkbox" id="cfgOverlay"></div>
      <div class="switch">
        <span>Overlay X Offset: <b id="ovXVal">0</b> px</span>
        <input type="range" id="cfgOvX" min="-300" max="300" step="5" value="0">
      </div>
      <div class="switch">
        <span>Overlay Y Offset: <b id="ovYVal">0</b> px</span>
        <input type="range" id="cfgOvY" min="-300" max="300" step="5" value="0">
      </div>
      <div style="margin:10px 0;padding:10px;border-radius:10px;background:var(--panel2);border:1px solid var(--border)">
        <div class="row" style="justify-content:space-between;margin-bottom:6px">
          <span class="sub">📺 TV Safe-Zone Preview (16:9)</span>
          <span class="row">
            <button type="button" class="btn sec" style="padding:3px 7px;font-size:11px" onclick="setOvPreset(-240,-140)">Top-Left</button>
            <button type="button" class="btn sec" style="padding:3px 7px;font-size:11px" onclick="setOvPreset(0,-140)">Top-Center</button>
            <button type="button" class="btn sec" style="padding:3px 7px;font-size:11px" onclick="setOvPreset(220,-140)">Top-Right</button>
          </span>
        </div>
        <div id="ovPreviewBox" style="position:relative;width:100%;max-width:320px;aspect-ratio:16/9;background:#050811;border:1px dashed var(--border);border-radius:8px;overflow:hidden">
          <div id="ovPreviewBadge" style="position:absolute;padding:3px 7px;border-radius:6px;background:rgba(56,189,248,.24);border:1px solid var(--accent);font-size:10px;font-weight:700;white-space:nowrap">FPS 60 • 62°C</div>
        </div>
      </div>
      <div class="switch"><span>App Jailbreak Listener</span><input type="checkbox" id="cfgAppJb"></div>
      <div class="row" style="margin-top:14px;justify-content:flex-end">
        <button class="btn" id="saveCfgBtn">Save Settings</button>
      </div>
    </div>
    <div class="card">
      <h2>
        <span>Advanced config.ini Raw Editor</span>
        <span class="row">
          <button class="btn sec" style="padding:5px 10px;font-size:12px" id="rawCfgLoadBtn">Load</button>
          <button class="btn sec" style="padding:5px 10px;font-size:12px" id="rawCfgDlBtn">Download Backup</button>
          <button class="btn" style="padding:5px 10px;font-size:12px" id="rawCfgSaveBtn">Save &amp; Reload</button>
        </span>
      </h2>
      <textarea id="rawCfgArea" style="width:100%;min-height:220px;padding:10px;font-family:monospace;font-size:12px"></textarea>
    </div>
  </div>

  <div id="tab-ui" class="grid hidden">
    <div class="card">
      <h2>🎨 Web UI Themes &amp; Appearance</h2>
      <div style="margin-bottom:14px">
        <div style="font-size:13px;font-weight:600;margin-bottom:6px">Select Theme</div>
        <div class="theme-grid" id="swatches">
          <div class="theme-card" data-t="cyan"><span class="theme-dot" style="background:linear-gradient(135deg,#38bdf8,#818cf8)"></span>Cyber Cyan</div>
          <div class="theme-card" data-t="ps5"><span class="theme-dot" style="background:linear-gradient(135deg,#0099ff,#60a5fa)"></span>PS5 Cobalt</div>
          <div class="theme-card" data-t="crimson"><span class="theme-dot" style="background:linear-gradient(135deg,#fb7185,#f43f5e)"></span>Crimson Neon</div>
          <div class="theme-card" data-t="emerald"><span class="theme-dot" style="background:linear-gradient(135deg,#34d399,#10b981)"></span>Emerald</div>
          <div class="theme-card" data-t="amber"><span class="theme-dot" style="background:linear-gradient(135deg,#fbbf24,#f97316)"></span>Sunset Amber</div>
          <div class="theme-card" data-t="violet"><span class="theme-dot" style="background:linear-gradient(135deg,#c084fc,#8b5cf6)"></span>Royal Violet</div>
          <div class="theme-card" data-t="light"><span class="theme-dot" style="background:linear-gradient(135deg,#e2e8f0,#0284c7)"></span>Light Frost</div>
        </div>
      </div>
      <div class="switch">
        <span>Card Density</span>
        <select id="densitySel" style="padding:6px 10px;border-radius:8px">
          <option value="comfortable">Comfortable</option>
          <option value="compact">Compact</option>
        </select>
      </div>
    </div>
  </div>
  <div id="tab-media" class="grid hidden">
    <div class="card">
      <h2>
        <span>📸 PS5 Screenshots &amp; Captures <span class="sub" id="mediaCount"></span></span>
        <span class="row">
          <input id="mediaSearch" type="text" placeholder="Filter filename..." style="width:140px;padding:5px 9px;font-size:12px">
          <select id="mediaTypeSel" style="padding:5px 8px;border-radius:8px;font-size:12px">
            <option value="all">All</option>
            <option value="photo">🖼️ Photos</option>
            <option value="video">🎬 Videos</option>
          </select>
          <label class="row" style="gap:4px;font-size:12px"><input type="checkbox" id="mediaSelAll"> All</label>
          <button class="btn" style="padding:5px 10px;font-size:12px" id="mediaZipBtn" disabled>📦 Zip Selected</button>
          <button class="btn danger" style="padding:5px 10px;font-size:12px" id="mediaDelBtn" disabled>🗑️ Delete</button>
          <button class="btn sec" style="padding:5px 10px;font-size:12px" id="mediaRefreshBtn">Refresh</button>
        </span>
      </h2>
      <div class="mgrid" id="mediaGrid"></div>
    </div>
  </div>
</div>
<div class="toast" id="toast"></div>
<div id="imgModal" class="hidden" style="position:fixed;inset:0;background:rgba(0,0,0,.88);display:grid;place-items:center;z-index:80;padding:18px" onclick="if(event.target===this)closeMediaModal()">
  <div class="card" style="max-width:92vw;max-height:92vh;display:flex;flex-direction:column;gap:10px;padding:12px">
    <div class="row" style="justify-content:space-between">
      <span id="imgModalCap" class="sub" style="font-weight:600">--</span>
      <span class="row">
        <button class="btn sec" style="padding:4px 9px;font-size:12px" id="imgPrevBtn">◀ Prev</button>
        <button class="btn sec" style="padding:4px 9px;font-size:12px" id="imgNextBtn">▶ Next</button>
        <button class="btn" style="padding:4px 9px;font-size:12px" id="imgDlBtn">⬇️ Download</button>
        <button class="btn danger" style="padding:4px 9px;font-size:12px" id="imgDelBtn">🗑️</button>
        <button class="btn sec" style="padding:4px 9px;font-size:12px" onclick="closeMediaModal()">✕</button>
      </span>
    </div>
    <img id="imgModalPic" style="max-width:88vw;max-height:76vh;border-radius:10px;object-fit:contain">
    <video id="imgModalVid" controls class="hidden" style="max-width:88vw;max-height:76vh;border-radius:10px;background:#000"></video>
    <audio id="imgModalAud" controls class="hidden" style="width:min(76vw,560px);margin:14px 0"></audio>
    <iframe id="imgModalFrame" class="hidden" style="width:82vw;height:74vh;border:0;border-radius:10px;background:#fff"></iframe>
    <pre id="imgModalTxt" class="hidden" style="width:82vw;max-height:74vh;overflow:auto;margin:0;padding:14px;border-radius:10px;background:#0b101b;color:#e5e7eb;font-size:12px;line-height:1.5;white-space:pre-wrap;word-break:break-word"></pre>
  </div>
</div>
<div id="qrModal" class="hidden" style="position:fixed;inset:0;background:rgba(0,0,0,.78);display:grid;place-items:center;z-index:84;padding:18px" onclick="if(event.target===this)this.classList.add('hidden')">
  <div class="card" style="max-width:340px;width:100%;text-align:center">
    <h2><span>📱 Mobile Quick Connect</span><button class="btn sec" style="padding:4px 9px;font-size:12px" onclick="$('qrModal').classList.add('hidden')">✕</button></h2>
    <div id="qrBox" style="background:#fff;padding:12px;border-radius:12px;display:inline-block;margin:8px auto"></div>
    <div class="sub" id="qrUrlText" style="word-break:break-all;margin-top:6px"></div>
  </div>
</div>
<div id="hexModal" class="hidden" style="position:fixed;inset:0;background:rgba(0,0,0,.78);display:grid;place-items:center;z-index:86;padding:18px" onclick="if(event.target===this)this.classList.add('hidden')">
  <div class="card" style="max-width:780px;width:100%">
    <h2>
      <span id="hexTitle">🔍 Hex Viewer</span>
      <span class="row">
        <button class="btn sec" style="padding:4px 8px;font-size:11px" id="hexPrevBtn">◀ -4KB</button>
        <button class="btn sec" style="padding:4px 8px;font-size:11px" id="hexNextBtn">▶ +4KB</button>
        <input id="hexOffInput" type="text" placeholder="0x0" style="width:82px;padding:4px 7px;font-size:11px">
        <button class="btn sec" style="padding:4px 8px;font-size:11px" id="hexGoBtn">Go</button>
        <input id="hexFilterInput" type="text" placeholder="Filter..." style="width:95px;padding:4px 7px;font-size:11px">
        <button class="btn sec" style="padding:4px 8px;font-size:11px" id="hexDlBtn">⬇️</button>
        <button class="btn sec" style="padding:4px 9px;font-size:12px" onclick="$('hexModal').classList.add('hidden')">✕</button>
      </span>
    </h2>
    <div class="sub" id="hexPageInfo" style="margin-bottom:6px"></div>
    <pre id="hexBody" style="background:#070b12;color:#cbd5e1;border:1px solid var(--border);border-radius:10px;padding:12px;font-size:11px;max-height:420px;overflow:auto;margin:0;white-space:pre"></pre>
  </div>
</div>
<div id="pkgModal" class="hidden" style="position:fixed;inset:0;background:rgba(0,0,0,.78);display:grid;place-items:center;z-index:85;padding:18px" onclick="if(event.target===this)this.classList.add('hidden')">
  <div class="card" style="max-width:520px;width:100%;animation:fadeSlideUp .18s ease">
    <h2><span>📦 PKG Preview</span><button class="btn sec" style="padding:4px 9px;font-size:12px" onclick="$('pkgModal').classList.add('hidden')">✕</button></h2>
    <div class="row" style="align-items:flex-start;gap:14px;margin-bottom:12px">
      <img id="pkgPrevIcon" style="width:88px;height:88px;border-radius:12px;object-fit:cover;background:var(--panel2);border:1px solid var(--border)">
      <div style="flex:1;min-width:0">
        <div id="pkgPrevTitle" style="font-size:15px;font-weight:700;margin-bottom:4px">--</div>
        <div id="pkgPrevMeta" class="sub" style="line-height:1.6"></div>
      </div>
    </div>
    <div id="pkgPrevEntries" class="list" style="max-height:150px;margin-bottom:12px"></div>
    <div class="row" style="justify-content:flex-end">
      <button class="btn sec" onclick="$('pkgModal').classList.add('hidden')">Close</button>
      <button class="btn sec hidden" id="pkgPrevMountBtn">💿 Mount (ps4mount)</button>
      <button class="btn" id="pkgPrevInstallBtn">📦 Install on PS5</button>
    </div>
  </div>
</div>
<div id="artModal" class="hidden" style="position:fixed;inset:0;background:rgba(0,0,0,.78);display:grid;place-items:center;z-index:87;padding:18px" onclick="if(event.target===this)this.classList.add('hidden')">
  <div class="card" style="max-width:400px;width:100%">
    <h2><span id="artTitle">🎨 Game Art</span><button class="btn sec" style="padding:4px 9px;font-size:12px" onclick="$('artModal').classList.add('hidden')">✕</button></h2>
    <div class="sub" style="margin-bottom:10px">Upload PNG to replace cover (icon0.png) or background (pic1.png). Originals are auto-backed up as .bak.</div>
    <div class="row" style="margin-bottom:10px">
      <select id="artKindSel" style="padding:6px 10px;border-radius:8px;flex:1">
        <option value="icon0">Cover Icon (icon0.png)</option>
        <option value="pic1">Background (pic1.png)</option>
      </select>
      <input id="artFileIn" type="file" accept="image/png" style="flex:2;font-size:12px">
    </div>
    <div class="row" style="justify-content:flex-end">
      <button class="btn" id="artSaveBtn">Upload &amp; Apply</button>
    </div>
  </div>
</div>
<div id="cmdModal" class="hidden" style="position:fixed;inset:0;background:rgba(0,0,0,.76);display:grid;place-items:center;z-index:90;padding:18px" onclick="if(event.target===this)this.classList.add('hidden')">
  <div class="card" style="max-width:460px;width:100%">
    <h2><span>⌘ Command Palette</span><button class="btn sec" style="padding:4px 9px;font-size:12px" onclick="$('cmdModal').classList.add('hidden')">✕</button></h2>
    <input id="cmdInput" type="text" placeholder="Type tab, game, or action (e.g. speedtest, cool, media)..." style="margin-bottom:10px">
    <div class="list" id="cmdList" style="max-height:260px"></div>
  </div>
</div>
<nav class="mob-bar" id="mobBar">
  <button data-mt="pkg" class="active"><span>📦</span>PKG</button>
  <button data-mt="fm"><span>📂</span>Files</button>
  <button data-mt="games"><span>🕹️</span>Games</button>
  <button data-mt="media"><span>📸</span>Media</button>
  <button data-mt="tools"><span>🔌</span>Tools</button>
</nav>
)HTML";

const char kIndexHtmlScript[] = R"HTML(<script>
const $=id=>document.getElementById(id);
const escHtml=s=>String(s||"").replace(/&/g,"&amp;").replace(/</g,"&lt;").replace(/>/g,"&gt;");
function toast(msg){const t=$("toast");t.textContent=msg;t.style.display="block";clearTimeout(t._tm);t._tm=setTimeout(()=>t.style.display="none",3500);}
function fmtBytes(b){if(!b)return"0 B";const u=["B","KB","MB","GB","TB"];const i=Math.min(u.length-1,Math.floor(Math.log(b)/Math.log(1024)));return(b/Math.pow(1024,i)).toFixed(i>1?2:0)+" "+u[i];}
function applyPrefs(){
  const th=localStorage.getItem("oh_theme")||"cyan";
  const dn=localStorage.getItem("oh_density")||"comfortable";
  document.documentElement.dataset.theme=th;
  document.documentElement.dataset.density=dn;
  $("densitySel").value=dn;
  $("quickTheme").value=th;
  document.querySelectorAll(".theme-card").forEach(s=>s.classList.toggle("active",s.dataset.t===th));
}
$("quickTheme").onchange=()=>{localStorage.setItem("oh_theme",$("quickTheme").value);applyPrefs();};
document.querySelectorAll(".tab").forEach(btn=>btn.onclick=()=>{
  document.querySelectorAll(".tab").forEach(b=>b.classList.toggle("active",b===btn));
  ["pkg","fm","games","media","music","cheats","tools","logs","cfg","ui"].forEach(k=>$("tab-"+k).classList.toggle("hidden",btn.dataset.tab!==k));
  if(btn.dataset.tab==="fm"){
    fmLoad(0,fmPanes[0].cur);if(fmDual)fmLoad(1,fmPanes[1].cur);
    fetch("/api/fs/task").then(r=>r.json()).then(t=>{if(t.active)fmStartTaskPoll();}).catch(()=>{});
  }
  if(btn.dataset.tab==="games")gamesLoad();
  if(btn.dataset.tab==="media")mediaLoad();
  if(btn.dataset.tab==="cheats")cheatsLoad();
  if(btn.dataset.tab==="tools")toolsLoad();
  if(btn.dataset.tab==="logs")logsLoadList();
  if(btn.dataset.tab==="cfg")rawCfgLoad();
});
document.querySelectorAll(".theme-card").forEach(s=>s.onclick=()=>{localStorage.setItem("oh_theme",s.dataset.t);applyPrefs();});
$("densitySel").onchange=()=>{localStorage.setItem("oh_density",$("densitySel").value);applyPrefs();};
$("cfgFanTemp").oninput=()=>$("fanVal").textContent=$("cfgFanTemp").value;
$("cfgOvX").oninput=()=>$("ovXVal").textContent=$("cfgOvX").value;
$("cfgOvY").oninput=()=>$("ovYVal").textContent=$("cfgOvY").value;

let chosenFile=null;
$("dropZone").onclick=()=>$("fileInput").click();
$("fileInput").onchange=e=>{if(e.target.files[0]){chosenFile=e.target.files[0];$("uploadBtn").disabled=false;$("upStat").textContent="Selected: "+chosenFile.name+" ("+fmtBytes(chosenFile.size)+")";}};
$("dropZone").ondragover=e=>{e.preventDefault();$("dropZone").classList.add("over");};
$("dropZone").ondragleave=()=>$("dropZone").classList.remove("over");
$("dropZone").ondrop=e=>{e.preventDefault();$("dropZone").classList.remove("over");if(e.dataTransfer.files[0]){chosenFile=e.dataTransfer.files[0];$("uploadBtn").disabled=false;$("upStat").textContent="Selected: "+chosenFile.name+" ("+fmtBytes(chosenFile.size)+")";}};

$("uploadBtn").onclick=()=>{
  if(!chosenFile)return;
  const xhr=new XMLHttpRequest();
  const auto=$("autoInstall").checked?1:0;
  const dir=$("pkgTargetDir").value||"/data/OnionHEN/pkgs";
  const t0=Date.now();
  xhr.open("POST","/api/upload?name="+encodeURIComponent(chosenFile.name)+"&dir="+encodeURIComponent(dir)+"&install="+auto);
  xhr.upload.onprogress=e=>{
    if(e.lengthComputable){
      const pct=(e.loaded*100/e.total).toFixed(1);
      const sec=Math.max(.1,(Date.now()-t0)/1000);
      const spd=fmtBytes(e.loaded/sec)+"/s";
      $("upBar").style.width=pct+"%";
      $("upStat").textContent=`Uploading ${pct}% • ${fmtBytes(e.loaded)} / ${fmtBytes(e.total)} (${spd})`;
    }
  };
  xhr.onload=()=>{
    try{const r=JSON.parse(xhr.responseText);toast(r.message||(r.ok?"Done":"Failed"));}catch{toast("HTTP "+xhr.status);}
    $("upStat").textContent="Complete";refresh();
  };
  xhr.onerror=()=>{toast("Upload failed");$("upStat").textContent="Error";};
  $("uploadBtn").disabled=true;
  xhr.send(chosenFile);
};

$("urlBtn").onclick=async()=>{
  const url=$("urlInput").value.trim();
  if(!url)return toast("Enter an http:// PKG URL");
  $("urlBtn").disabled=true;
  try{
    const res=await fetch("/api/install-url",{method:"POST",headers:{"Content-Type":"application/json"},body:JSON.stringify({url,install:true})});
    const d=await res.json();toast(d.message||(d.ok?"Started":"Failed"));
    if(d.async){
      const tm=setInterval(async()=>{
        const tr=await fetch("/api/fs/task");const t=await tr.json();
        const pct=t.total_bytes>0?Math.min(100,(t.done_bytes*100/t.total_bytes)):(t.active?0:100);
        $("upBar").style.width=pct.toFixed(1)+"%";
        const spd=t.speed_bps>0?(" ("+fmtBytes(t.speed_bps)+"/s)"):"";
        $("upStat").textContent=t.active?(`URL Download ${pct.toFixed(1)}% • ${fmtBytes(t.done_bytes)}${t.total_bytes?" / "+fmtBytes(t.total_bytes):""}${spd}`):(t.ok?"Downloaded & install started!":(t.error||"Failed"));
        if(!t.active){clearInterval(tm);refresh();}
      },400);
    }else{refresh();}
  }catch{toast("Request failed");}
  $("urlBtn").disabled=false;
};

$("saveCfgBtn").onclick=async()=>{
  const body={
    enable_fan_speed:$("cfgFanEn").checked,
    fan_threshold:Number($("cfgFanTemp").value),
    force_120hz:$("cfg120").checked,
    unlock_hfr_vrr:$("cfgHfrVrr").checked,
    display_tids:$("cfgTids").checked,
    overlay_enabled:$("cfgOverlay").checked,
    overlay_offset_x:Number($("cfgOvX").value),
    overlay_offset_y:Number($("cfgOvY").value),
    app_jailbreak_enabled:$("cfgAppJb").checked
  };
  const res=await fetch("/api/config",{method:"POST",headers:{"Content-Type":"application/json"},body:JSON.stringify(body)});
  const d=await res.json();toast(d.ok?"Settings saved":"Failed to save");refresh();
};

async function installPkg(path){
  const res=await fetch("/api/pkgs/install",{method:"POST",headers:{"Content-Type":"application/json"},body:JSON.stringify({path})});
  const d=await res.json();toast(d.message||(d.ok?"Install started":"Install failed"));
  if(d.ok && $("pkgAutoDel") && $("pkgAutoDel").checked && path.startsWith("/data/OnionHEN/pkgs/")){
    setTimeout(async()=>{await fetch("/api/pkgs/delete",{method:"POST",headers:{"Content-Type":"application/json"},body:JSON.stringify({path})});refresh();},1500);
  }
}
async function deletePkg(path){
  const res=await fetch("/api/pkgs/delete",{method:"POST",headers:{"Content-Type":"application/json"},body:JSON.stringify({path})});
  const d=await res.json();toast(d.ok?"Deleted":"Delete failed");refresh();
}

const tempHist=[];
function renderTempSpark(){
  const svg=$("tempSvg");if(!svg||tempHist.length<2)return;
  const pts=tempHist.map((v,i)=>{
    const x=Math.round((i/(Math.max(1,tempHist.length-1)))*292)+4;
    const y=Math.max(4,Math.min(50,50-Math.round(((v-40)/55)*44)));
    return x+","+y;
  }).join(" ");
  svg.innerHTML=`<polyline fill="none" stroke="var(--accent)" stroke-width="2" points="${pts}"/>`;
}

async function refresh(){
  try{
    const res=await fetch("/api/info");const d=await res.json();
    const up=d.uptimeSec||0;const upStr=Math.floor(up/3600)+"h "+Math.floor((up%3600)/60)+"m";
    $("subInfo").textContent=`OnionHEN ${d.version} • FW ${d.fw} • Up ${upStr} • PID ${d.daemonPid||"--"}`;
    $("gameState").textContent=d.gameTid?(d.gameTid+(d.fpsValid?` • ${d.fps} FPS`:"")):"Home";
    $("procMetaLine").textContent=d.gameTid?`Active Game: ${d.gameTid} (PID ${d.gamePid})`:"Active Game: Home / None";
    $("tempState").textContent=(d.cpuTemp||d.socTemp)?`${d.cpuTemp}°C / ${d.socTemp}°C`:"--";
    if(d.cpuTemp){tempHist.push(d.cpuTemp);if(tempHist.length>30)tempHist.shift();renderTempSpark();}
    window._ps4mActive=!!d.ps4mountActive;
    $("ps4mPill").classList.toggle("hidden",!d.ps4mountActive);
    if(d.ps4mountActive)$("ps4mPill").href="http://"+location.hostname+":8770/";
    $("freeSpace").textContent=fmtBytes(d.diskFree);
    $("bridgeState").textContent=d.shelluiConnected?"Ready":"Offline";
    const used=Math.max(0,d.diskTotal-d.diskFree);
    const pct=d.diskTotal?Math.round(used*100/d.diskTotal):0;
    $("diskBar").style.width=pct+"%";
    $("diskLabel").textContent=`/data: ${fmtBytes(used)} used / ${fmtBytes(d.diskTotal)} total`;
    const sb=[];
    if(d.userTotal)sb.push(`/user: ${fmtBytes(d.userFree)} free`);
    if(d.usbTotal)sb.push(`USB: ${fmtBytes(d.usbFree)} free`);
    $("storageBreakdown").textContent=sb.join(" • ");
    $("cfgFanEn").checked=!!d.cfg.enable_fan_speed;
    $("cfgFanTemp").value=d.cfg.fan_threshold||65;
    $("fanVal").textContent=$("cfgFanTemp").value;
    $("cfg120").checked=!!d.cfg.force_120hz;
    $("cfgHfrVrr").checked=!!d.cfg.unlock_hfr_vrr;
    $("cfgTids").checked=!!d.cfg.display_tids;
    $("cfgOverlay").checked=!!d.cfg.overlay_enabled;
    $("cfgOvX").value=d.cfg.overlay_offset_x||0;$("ovXVal").textContent=$("cfgOvX").value;
    $("cfgOvY").value=d.cfg.overlay_offset_y||0;$("ovYVal").textContent=$("cfgOvY").value;
    $("cfgAppJb").checked=!!d.cfg.app_jailbreak_enabled;
    const list=$("pkgList");list.innerHTML="";
    pkgSel.clear();$("pkgInstallSelBtn").disabled=true;
    fetch("/api/fs/list?path=%2Fdata").then(r=>r.json()).then(fd=>{
      const sel=$("pkgTargetDir"),prev=sel.value;
      sel.innerHTML='<option value="/data/OnionHEN/pkgs">/data/OnionHEN/pkgs</option>';
      for(const rt of (fd.root_info||[])){
        if(rt.path.startsWith("/mnt/usb")||rt.path.startsWith("/mnt/ext")){
          const opt=document.createElement("option");opt.value=rt.path;
          opt.textContent=rt.path+" ("+fmtBytes(rt.free_bytes)+" free)";
          sel.appendChild(opt);
        }
      }
      if([...sel.options].some(o=>o.value===prev))sel.value=prev;
    }).catch(()=>{});
    if(!d.pkgs.length){list.innerHTML='<div class="sub">No staged .pkg files in /data/OnionHEN/pkgs</div>';return;}
    for(const p of d.pkgs){
      const el=document.createElement("div");el.className="item";
      const chk=document.createElement("input");chk.type="checkbox";
      chk.onchange=()=>{if(chk.checked)pkgSel.add(p.path);else pkgSel.delete(p.path);$("pkgInstallSelBtn").disabled=pkgSel.size===0;};
      const info=document.createElement("div");info.style.flex="1";
      const nm=document.createElement("div");nm.className="name";nm.textContent=p.name;
      const mt=document.createElement("div");mt.className="meta";mt.textContent=fmtBytes(p.size)+" • "+p.path;
      info.append(nm,mt);
      const act=document.createElement("div");act.className="row";
      const pb=document.createElement("button");pb.className="btn sec";pb.style.cssText="padding:7px 10px;font-size:12px";pb.textContent="👁️";pb.title="Preview PKG";pb.onclick=()=>pkgPreview(p.path);
      const ib=document.createElement("button");ib.className="btn";ib.style.cssText="padding:7px 11px;font-size:12px";ib.textContent="Install";ib.onclick=()=>installPkg(p.path);
      const db=document.createElement("button");db.className="btn danger";db.style.cssText="padding:7px 11px;font-size:12px";db.textContent="Del";db.onclick=()=>deletePkg(p.path);
      act.append(pb,ib,db);el.append(chk,info,act);
      list.appendChild(el);
    }
  }catch(e){$("bridgeState").textContent="Err";}
}
const pkgSel=new Set();
$("pkgInstallSelBtn").onclick=async()=>{
  const arr=Array.from(pkgSel);if(!arr.length)return;
  for(const p of arr){await installPkg(p);await new Promise(r=>setTimeout(r,400));}
  toast("Queued "+arr.length+" PKG(s)");
};
$("refreshBtn").onclick=refresh;

const fmPanes=[{cur:"/data",entries:[],sel:new Set()},{cur:"/mnt/usb0",entries:[],sel:new Set()}];
let fmActive=0,fmDual=false,fmClip=null,fmEditTarget="",fmRootsInfo=[],fmPollTm=null;
function fmJoin(d,n){return d==="/"?"/"+n:d+"/"+n;}
function fmSetActive(p){
  fmActive=p;
  $("fmPane0").classList.toggle("active",p===0);
  $("fmPane1").classList.toggle("active",p===1);
  fmUpdateToolbar();
}
function fmSorted(entries){
  const mode=$("fmSort").value||"az";
  const arr=entries.slice();
  arr.sort((a,b)=>{
    if(a.dir!==b.dir)return a.dir?-1:1;
    if(mode==="za")return b.name.localeCompare(a.name);
    if(mode==="szd")return b.size-a.size||a.name.localeCompare(b.name);
    if(mode==="sza")return a.size-b.size||a.name.localeCompare(b.name);
    return a.name.localeCompare(b.name);
  });
  return arr;
}
function fmUpdateToolbar(){
  const pn=fmPanes[fmActive];
  const n=pn.sel.size;
  $("fmCopySelBtn").disabled=n===0;
  $("fmCutSelBtn").disabled=n===0;
  $("fmDelSelBtn").disabled=n===0;
  const selPkgs=Array.from(pn.sel).filter(x=>x.toLowerCase().endsWith(".pkg"));
  $("fmInstallPkgsBtn").classList.toggle("hidden",selPkgs.length===0);
  $("fmCopyOtherBtn").disabled=n===0||!fmDual;
  $("fmMoveOtherBtn").disabled=n===0||!fmDual;
  $("fmPasteBtn").disabled=!fmClip||!fmClip.items.length;
  const vis=pn.entries.filter(e=>{
    const q=($("fmSearch"+fmActive).value||"").toLowerCase();
    return !q||e.name.toLowerCase().includes(q);
  });
  $("fmSelAll").checked=vis.length>0&&vis.every(e=>pn.sel.has(e.name));
}
function fmIcon(e){
  if(e.dir)return"📁 ";
  const n=e.name.toLowerCase();
  if(n.endsWith(".pkg"))return"📦 ";
  if(/\.(ini|json|xml|cfg|yaml|yml)$/.test(n))return"⚙️ ";
  if(/\.(txt|log|md|sh)$/.test(n))return"📝 ";
  if(/\.(elf|prx|sprx|bin)$/.test(n))return"🧩 ";
  if(/\.(zip|7z|rar|tar|gz)$/.test(n))return"🗜️ ";
  if(/\.(png|jpg|jpeg|dds|webp)$/.test(n))return"🖼️ ";
  return"📄 ";
}
function fmRenderCrumbs(p){
  const box=$("fmCrumbs"+p);box.innerHTML="";
  const cur=fmPanes[p].cur||"/";
  const addC=(txt,target)=>{
    const b=document.createElement("button");b.className="crumb";b.textContent=txt;
    b.onclick=ev=>{ev.stopPropagation();fmSetActive(p);fmLoad(p,target);};
    box.appendChild(b);
  };
  addC("🏠 /","/");
  if(cur!=="/"){
    const parts=cur.split("/").filter(Boolean);
    let acc="";
    for(const seg of parts){
      acc+="/"+seg;
      const sep=document.createElement("span");sep.className="crumb-sep";sep.textContent="›";
      box.appendChild(sep);
      addC(seg,acc);
    }
  }
}
function fmRenderRoots(){
  const rb=$("fmRoots");rb.innerHTML="";
  const cur=fmPanes[fmActive].cur;
  for(const rt of fmRootsInfo){
    const b=document.createElement("button");
    const isUsb=rt.path.startsWith("/mnt/usb");
    const isExt=rt.path.startsWith("/mnt/ext");
    b.className="chip"+((isUsb||isExt)?" usb":"")+(cur===rt.path?" cur":"");
    const ico=isUsb?"🔌 ":isExt?"💿 ":rt.path==="/data"||rt.path==="/data/OnionHEN"?"💾 ":rt.path==="/user"?"🗂️ ":"🖥️ ";
    const freeTxt=rt.total_bytes?(" • "+fmtBytes(rt.free_bytes)+" free"):"";
    b.textContent=ico+rt.label+freeTxt;
    b.onclick=()=>fmLoad(fmActive,rt.path);
    rb.appendChild(b);
  }
}
function closeMediaModal(){
  const v=$("imgModalVid"),a=$("imgModalAud"),f=$("imgModalFrame");
  if(v){v.pause();v.removeAttribute("src");v.load();}
  if(a){a.pause();a.removeAttribute("src");a.load();}
  if(f)f.src="about:blank";
  $("imgModal").classList.add("hidden");
}
function fmMediaKind(name){
  const n=(name||"").toLowerCase();
  if(/\.(png|jpe?g|webp|gif|bmp|svg|ico|avif)$/.test(n))return "image";
  if(/\.(mp4|webm|mkv|mov|m4v|avi|ogv)$/.test(n))return "video";
  if(/\.(mp3|wav|ogg|flac|m4a|aac|opus)$/.test(n))return "audio";
  if(/\.pdf$/.test(n))return "pdf";
  if(/\.(txt|log|json|ini|xml|cfg|conf|sh|md|ya?ml|csv|js|css|html?|c|cpp|h|hpp|py|sfo)$/.test(n))return "text";
  return "";
}
function fmHideModalViews(){
  const v=$("imgModalVid"),a=$("imgModalAud");
  v.pause();v.classList.add("hidden");
  a.pause();a.classList.add("hidden");
  $("imgModalPic").classList.add("hidden");
  $("imgModalFrame").classList.add("hidden");
  $("imgModalTxt").classList.add("hidden");
}
async function fmPreviewList(items,idx,p){
  if(idx<0||idx>=items.length)return;
  const it=items[idx],kind=fmMediaKind(it.name);
  if(!kind)return;
  const url="/api/fs/download?path="+encodeURIComponent(it.full)+"&inline=1";
  fmHideModalViews();
  $("imgModalCap").textContent=`${it.name} (${fmtBytes(it.size)}) • ${idx+1}/${items.length}`;
  $("imgPrevBtn").disabled=idx<=0;$("imgNextBtn").disabled=idx>=items.length-1;
  $("imgPrevBtn").onclick=()=>fmPreviewList(items,idx-1,p);
  $("imgNextBtn").onclick=()=>fmPreviewList(items,idx+1,p);
  $("imgDlBtn").onclick=()=>location.href="/api/fs/download?path="+encodeURIComponent(it.full);
  $("imgDelBtn").onclick=async()=>{
    if(!confirm("Delete "+it.name+"?"))return;
    const r=await fetch("/api/fs/delete",{method:"POST",headers:{"Content-Type":"application/json"},body:JSON.stringify({path:it.full})});
    const d=await r.json();if(!d.ok)return toast(d.message||"Delete failed");
    closeMediaModal();fmLoad(p,fmPanes[p].cur);
  };
  if(kind==="image"){
    $("imgModalPic").classList.remove("hidden");$("imgModalPic").src=url;
  }else if(kind==="video"){
    $("imgModalVid").classList.remove("hidden");$("imgModalVid").src=url;$("imgModalVid").play().catch(()=>{});
  }else if(kind==="audio"){
    $("imgModalAud").classList.remove("hidden");$("imgModalAud").src=url;$("imgModalAud").play().catch(()=>{});
  }else if(kind==="pdf"){
    $("imgModalFrame").classList.remove("hidden");$("imgModalFrame").src=url;
  }else if(kind==="text"){
    $("imgModalTxt").classList.remove("hidden");
    if(it.size>2097152){$("imgModalTxt").textContent="File too large for inline text preview (>2 MB). Use Hex preview or Download.";}
    else{
      $("imgModalTxt").textContent="Loading...";
      try{const r=await fetch(url);$("imgModalTxt").textContent=await r.text();}
      catch(_){$("imgModalTxt").textContent="Failed to load text preview.";}
    }
  }
  $("imgModal").classList.remove("hidden");
}
function fmRender(p){
  fmRenderCrumbs(p);
  const pn=fmPanes[p];
  const q=($("fmSearch"+p).value||"").toLowerCase();
  const list=$("fmList"+p);list.innerHTML="";
  const filtered=fmSorted(pn.entries).filter(e=>!q||e.name.toLowerCase().includes(q));
  if(!filtered.length){list.innerHTML='<div class="sub" style="padding:14px;text-align:center">Empty folder — drop files here to upload</div>';fmUpdateToolbar();return;}
  const previewables=filtered.filter(e=>!e.dir&&fmMediaKind(e.name)!=="").map(e=>({name:e.name,size:e.size,full:fmJoin(pn.cur,e.name)}));
  for(const e of filtered){
    const full=fmJoin(pn.cur,e.name);
    const kind=!e.dir?fmMediaKind(e.name):"";
    const pIdx=kind?previewables.findIndex(x=>x.full===full):-1;
    const el=document.createElement("div");
    el.className="item"+(pn.sel.has(e.name)?" sel":"");
    const chk=document.createElement("input");
    chk.type="checkbox";chk.checked=pn.sel.has(e.name);
    chk.onclick=ev=>{
      ev.stopPropagation();fmSetActive(p);
      if(chk.checked)pn.sel.add(e.name);else pn.sel.delete(e.name);
      el.classList.toggle("sel",chk.checked);fmUpdateToolbar();
    };
    const left=document.createElement("div");left.style.cssText="flex:1;min-width:0;cursor:"+((e.dir||kind)?"pointer":"default");
    const nm=document.createElement("div");nm.className="name";nm.textContent=fmIcon(e)+e.name;
    const mt=document.createElement("div");mt.className="meta";mt.textContent=e.dir?"Folder":fmtBytes(e.size);
    left.append(nm,mt);
    if(e.dir)left.onclick=()=>{fmSetActive(p);fmLoad(p,full);};
    else if(kind)left.onclick=()=>{fmSetActive(p);fmPreviewList(previewables,pIdx,p);};
    else left.onclick=()=>fmSetActive(p);
    const act=document.createElement("div");act.className="row";
    const mkBtn=(txt,cls,title,fn)=>{const b=document.createElement("button");b.className=cls;b.style.cssText="padding:5px 8px;font-size:11px";b.textContent=txt;b.title=title;b.onclick=ev=>{ev.stopPropagation();fmSetActive(p);fn();};return b;};
    if(!e.dir && e.name.toLowerCase().endsWith(".pkg")){
      act.appendChild(mkBtn("👁️","btn sec","Preview PKG metadata & icon",()=>pkgPreview(full)));
      act.appendChild(mkBtn("📦 Install","btn","Install PKG on PS5",()=>installPkg(full)));
    }
    if(!e.dir && /\.(elf|bin)$/i.test(e.name)){
      act.appendChild(mkBtn("⚡","btn","Inject ELF/BIN payload",async()=>{
        if(!confirm("Inject payload "+e.name+"?"))return;
        const r=await fetch("/api/tools/payload",{method:"POST",headers:{"Content-Type":"application/json"},body:JSON.stringify({path:full})});
        const d=await r.json();toast(d.message||(d.ok?"Injected":"Inject failed"));
      }));
    }
    if(!e.dir && /\.(json|mc4|shn|zip)$/i.test(e.name)){
      act.appendChild(mkBtn("🎮","btn sec","Import to Cheats",async()=>{
        const r=await fetch("/api/cheats/import_file",{method:"POST",headers:{"Content-Type":"application/json"},body:JSON.stringify({path:full})});
        const d=await r.json();toast(d.ok?("Imported to cheats"+(d.extracted?" ("+d.extracted+")":"")):(d.message||"Import failed"));
      }));
    }
    if(!e.dir && e.name.toLowerCase().endsWith(".zip"))act.appendChild(mkBtn("📦 Unzip","btn sec","Extract ZIP here",async()=>{
      const dest=fmJoin(pn.cur,e.name.slice(0,-4));
      const r=await fetch("/api/fs/unzip",{method:"POST",headers:{"Content-Type":"application/json"},body:JSON.stringify({path:full,dest})});
      const d=await r.json();if(!d.ok)return toast(d.message||"Unzip failed");
      fmStartTaskPoll();
    }));
    act.appendChild(mkBtn("🗜️","btn sec","Compress to .zip",async()=>{
      const r=await fetch("/api/fs/zip",{method:"POST",headers:{"Content-Type":"application/json"},body:JSON.stringify({path:full,dest:full+".zip"})});
      const d=await r.json();if(!d.ok)return toast(d.message||"Zip failed");
      fmStartTaskPoll();
    }));
    act.appendChild(mkBtn("ℹ️","btn sec","Properties & SHA-256",async()=>{
      const wantSha=!e.dir&&confirm("Calculate SHA-256 checksum for "+e.name+"?\n(Click Cancel for quick size/info only)");
      if(wantSha)toast("Hashing "+e.name+"...");
      const r=await fetch("/api/fs/info?path="+encodeURIComponent(full)+(wantSha?"&sha256=1":""));
      const d=await r.json();if(!d.ok)return toast("Info failed");
      alert(e.name+"\nPath: "+d.path+"\nSize: "+fmtBytes(d.size)+" ("+d.size+" B)\nFiles: "+d.files+"\nMode: "+d.mode+(d.sha256?"\nSHA-256: "+d.sha256:""));
    }));
    if(!e.dir){
      if(kind==="video"||kind==="audio")act.appendChild(mkBtn("▶️ Play","btn","Stream & play without downloading",()=>fmPreviewList(previewables,pIdx,p)));
      else if(kind)act.appendChild(mkBtn("👁️ View","btn sec","Preview inline without downloading",()=>fmPreviewList(previewables,pIdx,p)));
      act.appendChild(mkBtn("🔍","btn sec","Hex preview (first 4 KB)",()=>openHex(full,e.name)));
      act.appendChild(mkBtn("⬇️","btn sec","Download",()=>location.href="/api/fs/download?path="+encodeURIComponent(full)));
      if(e.size<=524288)act.appendChild(mkBtn("📝","btn sec","Edit text",()=>fmOpenEdit(full)));
    }
    act.appendChild(mkBtn("📋","btn sec","Copy",()=>fmSetClip("copy",pn.cur,[e.name])));
    act.appendChild(mkBtn("✂️","btn sec","Move (Cut)",()=>fmSetClip("move",pn.cur,[e.name])));
    act.appendChild(mkBtn("✏️","btn sec","Rename",async()=>{
      const nn=prompt("Rename to:",e.name);if(!nn||nn===e.name)return;
      const ov=$("fmOverwrite").checked;
      let r=await fetch("/api/fs/rename",{method:"POST",headers:{"Content-Type":"application/json"},body:JSON.stringify({from:full,to:fmJoin(pn.cur,nn),overwrite:ov})});
      if(r.status===409&&confirm(nn+" already exists. Override it?")){
        r=await fetch("/api/fs/rename",{method:"POST",headers:{"Content-Type":"application/json"},body:JSON.stringify({from:full,to:fmJoin(pn.cur,nn),overwrite:true})});
      }
      const d=await r.json();toast(d.ok?"Renamed":(d.message||"Rename failed"));fmLoad(p,pn.cur);
    }));
    act.appendChild(mkBtn("🗑️","btn danger","Delete",async()=>{
      if(!confirm("Delete "+e.name+"?"))return;
      const r=await fetch("/api/fs/delete",{method:"POST",headers:{"Content-Type":"application/json"},body:JSON.stringify({path:full})});
      const d=await r.json();toast(d.ok?"Deleted":(d.message||"Delete failed"));fmLoad(p,pn.cur);
    }));
    el.append(chk,left,act);list.appendChild(el);
  }
  fmUpdateToolbar();
}
async function fmLoad(p,path){
  const res=await fetch("/api/fs/list?path="+encodeURIComponent(path));
  const d=await res.json();
  if(!d.ok){
    if(p===1&&path==="/mnt/usb0"){
      const fallback=(d.roots&&d.roots.find(x=>x.startsWith("/mnt/usb")))||"/data";
      if(fallback!==path)return fmLoad(p,fallback);
    }
    toast(d.message||"Cannot open "+path);return;
  }
  fmPanes[p].cur=d.path;fmPanes[p].entries=d.entries||[];fmPanes[p].sel.clear();
  $("fmPath"+p).value=d.path;
  const dirs=fmPanes[p].entries.filter(x=>x.dir).length;
  const files=fmPanes[p].entries.length-dirs;
  const sp=d.total_bytes?(" • Free "+fmtBytes(d.free_bytes)+" / "+fmtBytes(d.total_bytes)):"";
  $("fmDisk"+p).textContent=dirs+" folders, "+files+" files"+sp;
  fmRootsInfo=d.root_info||[];
  fmRenderRoots();
  fmRender(p);
}
function fmSetClip(mode,dir,names){
  fmClip={mode,items:names.map(n=>({from:fmJoin(dir,n),name:n}))};
  $("fmClipStat").textContent=(mode==="move"?"Cut ":"Copied ")+names.length+" item(s)";
  fmUpdateToolbar();
}
async function fmRunBatch(op,items,conflict){
  const body={op,conflict:conflict||($("fmOverwrite").checked?"overwrite":"ask"),items};
  let r=await fetch("/api/fs/batch",{method:"POST",headers:{"Content-Type":"application/json"},body:JSON.stringify(body)});
  let d=await r.json();
  if(r.status===409&&d.exists){
    const sample=(d.conflicts||[]).slice(0,5).join(", ");
    if(!confirm((d.conflicts||[]).length+" item(s) already exist ("+sample+").\nClick OK to OVERWRITE existing files, or Cancel to abort."))return false;
    body.conflict="overwrite";
    r=await fetch("/api/fs/batch",{method:"POST",headers:{"Content-Type":"application/json"},body:JSON.stringify(body)});
    d=await r.json();
  }
  if(!d.ok){toast(d.message||"Failed");return false;}
  fmStartTaskPoll();
  return true;
}
function fmStartTaskPoll(){
  if(fmPollTm)clearInterval(fmPollTm);
  $("fmTaskCard").classList.remove("hidden");
  const poll=async()=>{
    try{
      const r=await fetch("/api/fs/task");const t=await r.json();
      const pct=t.total_bytes>0?Math.min(100,(t.done_bytes*100/t.total_bytes)):(t.active?0:100);
      $("fmTaskTitle").textContent=(t.op||"task").toUpperCase()+" ("+(t.done_files||0)+"/"+(t.total_files||0)+" files)";
      $("fmTaskBar").style.width=pct.toFixed(1)+"%";
      const spd=t.speed_bps>0?(" • "+fmtBytes(t.speed_bps)+"/s"):"";
      const eta=t.eta_sec>0?(" • ETA "+t.eta_sec+"s"):"";
      $("fmTaskStat").textContent=(t.active?(pct.toFixed(1)+"% • "+fmtBytes(t.done_bytes)+" / "+fmtBytes(t.total_bytes)+spd+eta+(t.current_file?" • "+t.current_file:"")):(t.ok?"Completed":"Failed: "+(t.error||"cancelled")));
      if(!t.active){
        clearInterval(fmPollTm);fmPollTm=null;
        toast(t.ok?"Transfer complete!":(t.error||"Transfer stopped"));
        setTimeout(()=>$("fmTaskCard").classList.add("hidden"),2000);
        fmLoad(0,fmPanes[0].cur);
        if(fmDual)fmLoad(1,fmPanes[1].cur);
      }
    }catch{}
  };
  poll();
  fmPollTm=setInterval(poll,350);
}
async function fmOpenEdit(p){
  const res=await fetch("/api/fs/read?path="+encodeURIComponent(p));const d=await res.json();
  if(!d.ok){toast(d.message||"Cannot open");return;}
  fmEditTarget=p;$("fmEditPath").textContent=p;$("fmEditArea").value=d.content;$("fmEditorCard").classList.remove("hidden");
}
$("fmEditClose").onclick=()=>$("fmEditorCard").classList.add("hidden");
$("fmEditSave").onclick=async()=>{
  const res=await fetch("/api/fs/write",{method:"POST",headers:{"Content-Type":"application/json"},body:JSON.stringify({path:fmEditTarget,content:$("fmEditArea").value})});
  const d=await res.json();toast(d.ok?"Saved!":"Save failed");if(d.ok)fmLoad(fmActive,fmPanes[fmActive].cur);
};
let fmActiveXhr=null;
$("fmTaskCancelBtn").onclick=async()=>{
  if(fmActiveXhr){fmActiveXhr.abort();fmActiveXhr=null;toast("Upload cancelled");$("fmTaskCard").classList.add("hidden");return;}
  await fetch("/api/fs/task/cancel",{method:"POST"});toast("Cancelling...");
};
$("fmBackupSavesBtn").onclick=async()=>{
  const usb=(fmRootsInfo.find(x=>x.path.startsWith("/mnt/usb"))||{}).path;
  if(!usb)return toast("No USB drive detected");
  const dest=usb+"/ps5_savedata_backup";
  if(!confirm("Backup all /user/home/*/savedata to "+dest+"?"))return;
  const r=await fetch("/api/fs/backup_saves",{method:"POST",headers:{"Content-Type":"application/json"},body:JSON.stringify({dest})});
  const d=await r.json();if(!d.ok)return toast(d.message||"Backup failed");
  fmStartTaskPoll();
};
$("fmBackupLocalBtn").onclick=async()=>{
  const dest="/data/OnionHEN/backups/savedata";
  if(!confirm("Backup all /user/home/*/savedata locally to "+dest+"?"))return;
  const r=await fetch("/api/fs/backup_saves",{method:"POST",headers:{"Content-Type":"application/json"},body:JSON.stringify({dest})});
  const d=await r.json();if(!d.ok)return toast(d.message||"Backup failed");
  fmStartTaskPoll();
};
$("fmRefreshDrivesBtn").onclick=()=>{fmLoad(0,fmPanes[0].cur);if(fmDual)fmLoad(1,fmPanes[1].cur);};
$("fmDualBtn").onclick=()=>{
  fmDual=!fmDual;
  $("fmPanes").classList.toggle("dual",fmDual);
  $("fmPane1").classList.toggle("hidden",!fmDual);
  $("fmCopyOtherBtn").classList.toggle("hidden",!fmDual);
  $("fmMoveOtherBtn").classList.toggle("hidden",!fmDual);
  $("fmDualBtn").textContent=fmDual?"Single Pane":"Dual Pane (USB ↔ PS5)";
  if(fmDual){
    const usb=(fmRootsInfo.find(x=>x.path.startsWith("/mnt/usb"))||{}).path||"/mnt/usb0";
    fmLoad(1,fmPanes[1].cur==="/mnt/usb0"?usb:fmPanes[1].cur);
  }
  fmUpdateToolbar();
};
$("fmSort").onchange=()=>{fmRender(0);if(fmDual)fmRender(1);};
$("fmSelAll").onchange=()=>{
  const pn=fmPanes[fmActive];const q=($("fmSearch"+fmActive).value||"").toLowerCase();
  const vis=pn.entries.filter(e=>!q||e.name.toLowerCase().includes(q));
  if($("fmSelAll").checked)vis.forEach(e=>pn.sel.add(e.name));else pn.sel.clear();
  fmRender(fmActive);
};
$("fmCopySelBtn").onclick=()=>fmSetClip("copy",fmPanes[fmActive].cur,Array.from(fmPanes[fmActive].sel));
$("fmCutSelBtn").onclick=()=>fmSetClip("move",fmPanes[fmActive].cur,Array.from(fmPanes[fmActive].sel));
$("fmPasteBtn").onclick=async()=>{
  if(!fmClip||!fmClip.items.length)return;
  const dst=fmPanes[fmActive].cur;
  const items=fmClip.items.map(it=>({from:it.from,to:fmJoin(dst,it.name)}));
  const started=await fmRunBatch(fmClip.mode,items);
  if(started&&fmClip.mode==="move"){fmClip=null;$("fmClipStat").textContent="Clipboard empty";fmUpdateToolbar();}
};
$("fmDelSelBtn").onclick=async()=>{
  const pn=fmPanes[fmActive];const names=Array.from(pn.sel);
  if(!names.length||!confirm("Delete "+names.length+" selected item(s)?"))return;
  await fmRunBatch("delete",names.map(n=>({from:fmJoin(pn.cur,n),to:""})),"overwrite");
};
const fmSendOther=async(op)=>{
  if(!fmDual)return;
  const srcP=fmActive,dstP=1-fmActive;
  const names=Array.from(fmPanes[srcP].sel);
  if(!names.length)return;
  const items=names.map(n=>({from:fmJoin(fmPanes[srcP].cur,n),to:fmJoin(fmPanes[dstP].cur,n)}));
  await fmRunBatch(op,items);
};
$("fmCopyOtherBtn").onclick=()=>fmSendOther("copy");
$("fmMoveOtherBtn").onclick=()=>fmSendOther("move");

for(const p of [0,1]){
  const pane=$("fmPane"+p);
  pane.onclick=()=>fmSetActive(p);
  $("fmGo"+p).onclick=()=>{fmSetActive(p);fmLoad(p,$("fmPath"+p).value||"/data");};
  $("fmPath"+p).onkeydown=e=>{if(e.key==="Enter")$("fmGo"+p).click();};
  $("fmUp"+p).onclick=()=>{fmSetActive(p);const c=fmPanes[p].cur;if(c==="/")return;const i=c.lastIndexOf("/");fmLoad(p,i<=0?"/":c.slice(0,i));};
  $("fmSearch"+p).oninput=()=>fmRender(p);
  $("fmMkdir"+p).onclick=async()=>{
    fmSetActive(p);
    const n=prompt("New folder name:");if(!n)return;
    const r=await fetch("/api/fs/mkdir",{method:"POST",headers:{"Content-Type":"application/json"},body:JSON.stringify({path:fmJoin(fmPanes[p].cur,n)})});
    const d=await r.json();toast(d.ok?"Created":(d.message||"Failed"));fmLoad(p,fmPanes[p].cur);
  };
  $("fmTouch"+p).onclick=async()=>{
    fmSetActive(p);
    const n=prompt("New file name (e.g. notes.txt):");if(!n)return;
    const fp=fmJoin(fmPanes[p].cur,n);
    const r=await fetch("/api/fs/write",{method:"POST",headers:{"Content-Type":"application/json"},body:JSON.stringify({path:fp,content:""})});
    const d=await r.json();toast(d.ok?"Created":(d.message||"Failed"));
    if(d.ok){await fmLoad(p,fmPanes[p].cur);fmOpenEdit(fp);}
  };
  $("fmUpFile"+p).onclick=()=>{fmSetActive(p);$("fmFileInput"+p).click();};
  const doUpload=async(files)=>{
    $("fmTaskCard").classList.remove("hidden");
    for(let idx=0;idx<files.length;idx++){
      const f=files[idx];
      await new Promise((resolve)=>{
        const xhr=new XMLHttpRequest();fmActiveXhr=xhr;const t0=Date.now();
        xhr.open("POST","/api/fs/upload?dir="+encodeURIComponent(fmPanes[p].cur)+"&name="+encodeURIComponent(f.name));
        xhr.upload.onprogress=e=>{
          if(e.lengthComputable){
            const pct=(e.loaded*100/e.total).toFixed(1);
            const spd=fmtBytes(e.loaded/Math.max(.1,(Date.now()-t0)/1000))+"/s";
            $("fmTaskTitle").textContent="UPLOAD ("+(idx+1)+"/"+files.length+")";
            $("fmTaskBar").style.width=pct+"%";
            $("fmTaskStat").textContent=`${pct}% • ${fmtBytes(e.loaded)} / ${fmtBytes(e.total)} • ${spd} • ${f.name}`;
          }
        };
        xhr.onload=()=>{fmActiveXhr=null;resolve();};
        xhr.onerror=()=>{fmActiveXhr=null;resolve();};
        xhr.onabort=()=>{fmActiveXhr=null;resolve();};
        xhr.send(f);
      });
    }
    $("fmTaskCard").classList.add("hidden");
    toast("Upload complete");fmLoad(p,fmPanes[p].cur);
  };
  $("fmFileInput"+p).onchange=e=>doUpload(e.target.files);
  pane.ondragover=e=>{e.preventDefault();pane.classList.add("dropover");};
  pane.ondragleave=()=>pane.classList.remove("dropover");
  pane.ondrop=e=>{e.preventDefault();pane.classList.remove("dropover");if(e.dataTransfer.files.length)doUpload(e.dataTransfer.files);};
}

async function toolsLoad(){
  const r=await fetch("/api/tools/status");const d=await r.json();if(!d.ok)return;
  const pl=$("pluginList");pl.innerHTML="";
  if(!d.plugins.length)pl.innerHTML='<div class="sub">No plugins found</div>';
  for(const x of d.plugins){
    const el=document.createElement("div");el.className="item";
    el.innerHTML=`<div><div class="name">🔌 ${x.name||x.id}</div><div class="meta">${x.id} • ${x.running?"Running":"Stopped"}</div></div>`;
    const b=document.createElement("button");b.className=x.running?"btn danger":"btn";b.style.cssText="padding:6px 11px;font-size:12px";
    b.textContent=x.running?"Stop":"Start";
    b.onclick=async()=>{
      const rr=await fetch("/api/tools/plugin",{method:"POST",headers:{"Content-Type":"application/json"},body:JSON.stringify({id:x.id,action:x.running?"stop":"start"})});
      const dd=await rr.json();toast(dd.ok?"Done":(dd.message||"Failed"));toolsLoad();
    };
    el.appendChild(b);pl.appendChild(el);
  }
  const py=$("payloadList");py.innerHTML="";
  if(!d.payloads.length)py.innerHTML='<div class="sub">No .elf payloads in /data/OnionHEN/payloads or /data/payloads</div>';
  for(const p of d.payloads){
    const el=document.createElement("div");el.className="item";
    el.innerHTML=`<div><div class="name">🚀 ${p.name}</div><div class="meta">${p.path}</div></div>`;
    const b=document.createElement("button");b.className="btn";b.style.cssText="padding:6px 11px;font-size:12px";b.textContent="Launch";
    b.onclick=async()=>{
      const rr=await fetch("/api/tools/payload",{method:"POST",headers:{"Content-Type":"application/json"},body:JSON.stringify({path:p.path})});
      const dd=await rr.json();toast(dd.ok?("Launched PID "+dd.pid):(dd.message||"Failed"));
    };
    el.appendChild(b);py.appendChild(el);
  }
  const sp=$("sprxList");sp.innerHTML="";
  if(!(d.sprx||[]).length)sp.innerHTML='<div class="sub">No SPRX plugins found</div>';
  for(const s of (d.sprx||[])){
    const el=document.createElement("div");el.className="item";
    el.innerHTML=`<div><div class="name">🧩 ${s.id}</div><div class="meta">${s.target||"global"} • ${s.loaded?"Loaded":"Idle"}</div></div>`;
    const row=document.createElement("div");row.className="row";
    const eb=document.createElement("button");eb.className=s.enabled?"btn sec":"btn";eb.style.cssText="padding:5px 9px;font-size:11px";
    eb.textContent=s.enabled?"Disable":"Enable";
    eb.onclick=async()=>{
      const rr=await fetch("/api/tools/sprx",{method:"POST",headers:{"Content-Type":"application/json"},body:JSON.stringify({id:s.id,action:"enable",value:!s.enabled})});
      const dd=await rr.json();toast(dd.ok?"Updated":(dd.message||"Failed"));toolsLoad();
    };
    const lb=document.createElement("button");lb.className="btn";lb.style.cssText="padding:5px 9px;font-size:11px";lb.textContent="Load";
    lb.onclick=async()=>{
      const rr=await fetch("/api/tools/sprx",{method:"POST",headers:{"Content-Type":"application/json"},body:JSON.stringify({id:s.id,action:"load"})});
      const dd=await rr.json();toast(dd.ok?"Loaded":(dd.message||"Failed"));toolsLoad();
    };
    row.append(eb,lb);el.appendChild(row);sp.appendChild(el);
  }
}
$("toolsRefreshBtn").onclick=toolsLoad;

let logRaw="",logTm=null;
function logRender(){
  const q=($("logFilter").value||"").toLowerCase();
  const txt=q?logRaw.split("\n").filter(l=>l.toLowerCase().includes(q)).join("\n"):logRaw;
  $("logView").value=txt;
  $("logView").scrollTop=$("logView").scrollHeight;
}
async function logsLoadTail(){
  const p=$("logSel").value;if(!p)return;
  const r=await fetch("/api/logs/tail?path="+encodeURIComponent(p));const d=await r.json();
  if(d.ok){logRaw=d.content||"";logRender();}
}
async function logsLoadList(){
  const r=await fetch("/api/logs/list");const d=await r.json();if(!d.ok)return;
  const sel=$("logSel"),prev=sel.value;sel.innerHTML="";
  for(const l of d.logs){const o=document.createElement("option");o.value=l.path;o.textContent=l.path+" ("+fmtBytes(l.size)+")";sel.appendChild(o);}
  if(prev&&[...sel.options].some(o=>o.value===prev))sel.value=prev;
  logsLoadTail();
}
$("logSel").onchange=logsLoadTail;
$("logRefreshBtn").onclick=logsLoadTail;
$("logFilter").oninput=logRender;
$("logDlBtn").onclick=()=>{const p=$("logSel").value;if(p)location.href="/api/fs/download?path="+encodeURIComponent(p);};
$("logAuto").onchange=()=>{
  if(logTm){clearInterval(logTm);logTm=null;}
  if($("logAuto").checked)logTm=setInterval(logsLoadTail,2000);
};

async function cheatsLoad(){
  const r=await fetch("/api/cheats/list");const d=await r.json();
  const cl=$("cheatList"),pl=$("patchList");cl.innerHTML="";pl.innerHTML="";
  if(!d.running){$("cheatTidSub").textContent="No game running";cl.innerHTML='<div class="sub">Launch a game first</div>';pl.innerHTML='<div class="sub">Launch a game first</div>';return;}
  $("cheatTidSub").textContent=d.tid+" (PID "+d.pid+")";
  const cObj=d.cheats||{};const sid=cObj.sessionId||cObj.session_id||"";
  const cheats=cObj.cheats||cObj.entries||[];
  if(!cheats.length)cl.innerHTML='<div class="sub">No cheats found for '+d.tid+'</div>';
  for(const c of cheats){
    const el=document.createElement("div");el.className="item";
    const key=c.key||c.cheatKey||c.name;
    const nm=document.createElement("div");nm.innerHTML=`<div class="name">${c.name||key}</div><div class="meta">${c.author||""}</div>`;
    const cb=document.createElement("input");cb.type="checkbox";cb.checked=!!c.enabled;
    cb.onchange=async()=>{
      const rr=await fetch("/api/cheats/toggle",{method:"POST",headers:{"Content-Type":"application/json"},body:JSON.stringify({session_id:sid,cheat_key:key,enabled:cb.checked})});
      const dd=await rr.json();toast(dd.message||(dd.ok?"Toggled":"Failed"));if(!dd.ok)cb.checked=!cb.checked;
    };
    el.append(nm,cb);cl.appendChild(el);
  }
  const pObj=d.patches||{};const patches=pObj.patches||pObj.entries||[];
  if(!patches.length)pl.innerHTML='<div class="sub">No XML patches found for '+d.tid+'</div>';
  for(const p of patches){
    const el=document.createElement("div");el.className="item";
    const key=p.key||p.patchKey||p.name;
    const nm=document.createElement("div");nm.innerHTML=`<div class="name">${p.name||key}</div><div class="meta">${p.author||""}</div>`;
    const cb=document.createElement("input");cb.type="checkbox";cb.checked=!!p.enabled;
    cb.onchange=async()=>{
      const rr=await fetch("/api/patches/toggle",{method:"POST",headers:{"Content-Type":"application/json"},body:JSON.stringify({tid:d.tid,patch_key:key,enabled:cb.checked})});
      const dd=await rr.json();toast(dd.message||(dd.ok?"Toggled":"Failed"));if(!dd.ok)cb.checked=!cb.checked;
    };
    el.append(nm,cb);pl.appendChild(el);
  }
}
$("cheatRefreshBtn").onclick=cheatsLoad;
$("cheatSyncBtn").onclick=async()=>{
  const r=await fetch("/api/cheats/sync",{method:"POST"});const d=await r.json();
  toast(d.message||(d.ok?"Sync started":"Failed"));
};
$("killGameBtn").onclick=async()=>{
  if(!confirm("Force kill the currently running game?"))return;
  const r=await fetch("/api/tools/kill_game",{method:"POST"});const d=await r.json();
  toast(d.ok?("Killed PID "+d.pid):(d.message||"Failed"));refresh();
};
$("restartUiBtn").onclick=async()=>{
  if(!confirm("Restart SceShellUI?"))return;
  await fetch("/api/tools/restart_shellui",{method:"POST"});
  toast("ShellUI restarting...");
};

let gamesCache=[];
function gamesRender(){
  const q=($("gameSearch").value||"").toLowerCase();
  const gl=$("gamesList");gl.innerHTML="";
  const arr=gamesCache.filter(g=>!q||g.tid.toLowerCase().includes(q));
  if(!arr.length){gl.innerHTML='<div class="sub">No games found in /user/appmeta</div>';return;}
  for(const g of arr){
    const el=document.createElement("div");el.className="item";
    const left=document.createElement("div");left.className="row";
    if(g.hasIcon){
      const img=document.createElement("img");img.src="/api/fs/download?path="+encodeURIComponent("/user/appmeta/"+g.tid+"/icon0.png")+"&inline=1";
      img.style.cssText="width:44px;height:44px;border-radius:10px;object-fit:cover";left.appendChild(img);
    }
    const inf=document.createElement("div");
    inf.innerHTML=`<div class="name">${g.tid} <span class="sub">${g.isPs4?"PS4":"PS5"}</span></div><div class="meta">/user/appmeta/${g.tid}</div>`;
    left.appendChild(inf);
    const act=document.createElement("div");act.className="row";
    const lb=document.createElement("button");lb.className="btn";lb.style.cssText="padding:6px 10px;font-size:11px";lb.textContent="▶️ Launch";
    lb.onclick=async()=>{const r=await fetch("/api/games/launch",{method:"POST",headers:{"Content-Type":"application/json"},body:JSON.stringify({tid:g.tid})});const d=await r.json();toast(d.message||(d.ok?"Launched":"Failed"));};
    const usbBtn=document.createElement("button");usbBtn.className="btn sec";usbBtn.style.cssText="padding:6px 9px;font-size:11px";usbBtn.textContent="💾 Save→USB";
    usbBtn.onclick=async()=>{
      const usb=(fmRootsInfo.find(x=>x.path.startsWith("/mnt/usb"))||{}).path||"/mnt/usb0";
      const r=await fetch("/api/fs/backup_saves",{method:"POST",headers:{"Content-Type":"application/json"},body:JSON.stringify({tid:g.tid,dest:usb+"/ps5_savedata_backup"})});
      const d=await r.json();if(!d.ok)return toast(d.message||"No savedata");
      document.querySelector('.tab[data-tab="fm"]').click();fmStartTaskPoll();
    };
    const locBtn=document.createElement("button");locBtn.className="btn sec";locBtn.style.cssText="padding:6px 9px;font-size:11px";locBtn.textContent="📁 Save→Local";
    locBtn.onclick=async()=>{
      const r=await fetch("/api/fs/backup_saves",{method:"POST",headers:{"Content-Type":"application/json"},body:JSON.stringify({tid:g.tid,dest:"/data/OnionHEN/backups/savedata"})});
      const d=await r.json();if(!d.ok)return toast(d.message||"No savedata");
      document.querySelector('.tab[data-tab="fm"]').click();fmStartTaskPoll();
    };
    act.append(lb,usbBtn,locBtn);el.append(left,act);gl.appendChild(el);
  }
}
async function saveBackupsLoad(){
  const r=await fetch("/api/saves/backups");const d=await r.json();
  const bl=$("saveBackupsList");bl.innerHTML="";
  if(!d.ok||!(d.backups||[]).length){bl.innerHTML='<div class="sub">No save backups found on USB or Local</div>';return;}
  for(const b of d.backups){
    const el=document.createElement("div");el.className="item";
    const nm=document.createElement("div");
    nm.innerHTML=`<div class="name">${escHtml(b.tid)} <span class="sub">${escHtml(b.source.toUpperCase())} • ${escHtml(b.uid)}</span></div><div class="meta">${escHtml(b.path)}</div>`;
    const rb=document.createElement("button");rb.className="btn";rb.style.cssText="padding:5px 9px;font-size:11px";rb.textContent="♻️ Restore";
    rb.onclick=async()=>{
      if(!confirm("Restore "+b.tid+" save for "+b.uid+"?\n(Current save will be auto-snapshotted first)"))return;
      const rr=await fetch("/api/saves/restore",{method:"POST",headers:{"Content-Type":"application/json"},body:JSON.stringify(b)});
      const dd=await rr.json();if(!dd.ok)return toast(dd.message||"Restore failed");
      document.querySelector('.tab[data-tab="fm"]').click();fmStartTaskPoll();
    };
    el.append(nm,rb);bl.appendChild(el);
  }
}
async function ps4mGamesLoad(){
  const r=await fetch("/api/ps4mount/games");const d=await r.json();
  const gl=$("ps4mGamesList");gl.innerHTML="";
  if(d.offline){$("ps4mStatusSub").textContent="Offline (:8770)";gl.innerHTML='<div class="sub">Load ps4mount.elf separately to manage mounted PS4 games here.</div>';return;}
  $("ps4mStatusSub").textContent="Online (:8770)";
  const arr=Array.isArray(d)?d:(d.games||[]);
  if(!arr.length){gl.innerHTML='<div class="sub">No games reported by ps4mount</div>';return;}
  for(const g of arr){
    const tid=g.title_id||g.tid||g.id||"";const nmStr=g.title||g.name||tid;
    const mounted=!!g.mounted;
    const el=document.createElement("div");el.className="item";
    const inf=document.createElement("div");inf.innerHTML=`<div class="name">${escHtml(nmStr)}</div><div class="meta">${escHtml(tid)} • ${mounted?"Mounted":"Unmounted"}</div>`;
    const act=document.createElement("div");act.className="row";
    if(mounted){
      const lb=document.createElement("button");lb.className="btn";lb.style.cssText="padding:5px 8px;font-size:11px";lb.textContent="▶️ Launch";
      lb.onclick=async()=>{
        const r=await fetch("/api/ps4mount/action",{method:"POST",headers:{"Content-Type":"application/json"},body:JSON.stringify({endpoint:"/api/launch?title_id="+encodeURIComponent(tid)})});
        const dd=await r.json();toast(dd.msg||dd.message||(dd.ok?"Launched":"Launch failed"));
      };
      act.append(lb);
    }
    const mb=document.createElement("button");mb.className=mounted?"btn sec":"btn";mb.style.cssText="padding:5px 8px;font-size:11px";mb.textContent=mounted?"Unmount":"Mount";
    mb.onclick=async()=>{
      const ep=(mounted?"/api/unmount?title_id=":"/api/mount?title_id=")+encodeURIComponent(tid);
      const r=await fetch("/api/ps4mount/action",{method:"POST",headers:{"Content-Type":"application/json"},body:JSON.stringify({endpoint:ep})});
      const dd=await r.json();toast(dd.msg||dd.message||((mounted?"Unmounted ":"Mounted ")+tid));setTimeout(ps4mGamesLoad,400);
    };
    act.append(mb);el.append(inf,act);gl.appendChild(el);
  }
}
async function setFanPreset(temp){
  const res=await fetch("/api/config",{method:"POST",headers:{"Content-Type":"application/json"},body:JSON.stringify({enable_fan_speed:true,fan_threshold:temp})});
  const d=await res.json();toast(d.ok?"Fan target set to "+temp+"°C":"Failed");if(d.ok)refresh();
}
async function backupDb(where){
  const usb=(fmRootsInfo.find(x=>x.path.startsWith("/mnt/usb"))||{}).path||"/mnt/usb0";
  const dest=where==="usb"?usb+"/OnionHEN/backups/db":"/data/OnionHEN/backups/db";
  const r=await fetch("/api/system/backup_db",{method:"POST",headers:{"Content-Type":"application/json"},body:JSON.stringify({dest})});
  const d=await r.json();if(!d.ok)return toast(d.message||"DB backup failed");
  document.querySelector('.tab[data-tab="fm"]').click();fmStartTaskPoll();
}
async function restoreDb(){
  const usb=(fmRootsInfo.find(x=>x.path.startsWith("/mnt/usb"))||{}).path||"/mnt/usb0";
  const useUsb=confirm("Restore PS5 DB from USB ("+usb+"/OnionHEN/backups/db)?\nClick Cancel to restore from Local (/data/OnionHEN/backups/db).");
  const src=useUsb?(usb+"/OnionHEN/backups/db"):"/data/OnionHEN/backups/db";
  const r=await fetch("/api/system/restore_db",{method:"POST",headers:{"Content-Type":"application/json"},body:JSON.stringify({src})});
  const d=await r.json();if(!d.ok)return toast(d.message||"DB restore failed");
  document.querySelector('.tab[data-tab="fm"]').click();fmStartTaskPoll();
}
async function cleanTmp(){
  const r=await fetch("/api/system/clean_tmp",{method:"POST"});const d=await r.json();
  toast(d.ok?("Cleaned "+fmtBytes(d.freed||0)):"Clean failed");refresh();
}
$("notifySendBtn").onclick=async()=>{
  const m=$("notifyMsgInput").value.trim();if(!m)return;
  const r=await fetch("/api/tools/notify",{method:"POST",headers:{"Content-Type":"application/json"},body:JSON.stringify({message:m})});
  const d=await r.json();toast(d.ok?"Notification sent!":(d.message||"Failed"));if(d.ok)$("notifyMsgInput").value="";
};
$("fmInstallPkgsBtn").onclick=async()=>{
  const pn=fmPanes[fmActive];const pkgs=Array.from(pn.sel).filter(x=>x.toLowerCase().endsWith(".pkg"));
  if(!pkgs.length)return;
  for(const n of pkgs){await installPkg(fmJoin(pn.cur,n));await new Promise(r=>setTimeout(r,400));}
  toast("Queued "+pkgs.length+" PKG(s) from File Manager");
};
$("cheatImportBtn").onclick=async()=>{
  const url=$("cheatImportUrl").value.trim();if(!url)return toast("Enter a URL");
  toast("Importing cheat pack...");
  const r=await fetch("/api/cheats/import_url",{method:"POST",headers:{"Content-Type":"application/json"},body:JSON.stringify({url})});
  const d=await r.json();toast(d.ok?("Imported ("+(d.extracted||1)+" file(s))"):(d.message||"Import failed"));
  if(d.ok)cheatsLoad();
};
$("saveBackupsRefreshBtn").onclick=saveBackupsLoad;
$("ps4mRefreshBtn").onclick=ps4mGamesLoad;
$("ps4mRescanBtn").onclick=async()=>{await fetch("/api/ps4mount/action",{method:"POST",headers:{"Content-Type":"application/json"},body:JSON.stringify({endpoint:"/api/rescan"})});toast("ps4mount rescanning...");setTimeout(ps4mGamesLoad,600);};
async function gamesLoad(){
  saveBackupsLoad();ps4mGamesLoad();
  const r=await fetch("/api/games/list");const d=await r.json();if(!d.ok)return;
  gamesCache=d.games||[];gamesRender();
}
$("gamesRefreshBtn").onclick=gamesLoad;
$("gameSearch").oninput=gamesRender;

async function rawCfgLoad(){
  const r=await fetch("/api/config/raw");const d=await r.json();
  if(d.ok)$("rawCfgArea").value=d.content||"";
}
$("rawCfgLoadBtn").onclick=rawCfgLoad;
$("rawCfgDlBtn").onclick=()=>location.href="/api/fs/download?path=%2Fdata%2FOnionHEN%2Fconfig.ini";
$("rawCfgSaveBtn").onclick=async()=>{
  const r=await fetch("/api/config/raw",{method:"POST",headers:{"Content-Type":"application/json"},body:JSON.stringify({content:$("rawCfgArea").value})});
  const d=await r.json();toast(d.ok?"config.ini saved & reloaded":"Save failed");if(d.ok)refresh();
};

document.addEventListener("keydown",e=>{
  if($("tab-fm").classList.contains("hidden"))return;
  const tag=(e.target&&e.target.tagName)||"";
  if(tag==="INPUT"||tag==="TEXTAREA"||tag==="SELECT")return;
  if(e.key==="Backspace"){e.preventDefault();$("fmUp"+fmActive).click();}
  else if(e.key==="Delete"){$("fmDelSelBtn").click();}
  else if(e.key==="F2"){
    const sel=Array.from(fmPanes[fmActive].sel);
    if(sel.length===1){
      const cur=fmPanes[fmActive].cur,old=sel[0],nn=prompt("Rename to:",old);
      if(nn&&nn!==old)fetch("/api/fs/rename",{method:"POST",headers:{"Content-Type":"application/json"},body:JSON.stringify({from:fmJoin(cur,old),to:fmJoin(cur,nn),overwrite:$("fmOverwrite").checked})}).then(()=>fmLoad(fmActive,cur));
    }
  }else if((e.ctrlKey||e.metaKey)&&e.key.toLowerCase()==="a"){e.preventDefault();$("fmSelAll").checked=true;$("fmSelAll").onchange();}
  else if((e.ctrlKey||e.metaKey)&&e.key.toLowerCase()==="c"){$("fmCopySelBtn").click();}
  else if((e.ctrlKey||e.metaKey)&&e.key.toLowerCase()==="x"){$("fmCutSelBtn").click();}
  else if((e.ctrlKey||e.metaKey)&&e.key.toLowerCase()==="v"){$("fmPasteBtn").click();}
});

async function pkgPreview(p){
  const r=await fetch("/api/pkg/preview?path="+encodeURIComponent(p));
  const d=await r.json();if(!d.ok)return toast(d.message||"Cannot read PKG");
  $("pkgPrevTitle").textContent=d.title||d.title_id||p.split("/").pop();
  $("pkgPrevMeta").innerHTML=`<b>Title ID:</b> ${escHtml(d.title_id||"--")}<br><b>Content ID:</b> ${escHtml(d.content_id||"--")}<br><b>Type:</b> ${escHtml(d.category||"--")} • <b>Ver:</b> ${escHtml(d.version||"--")}<br><b>Size:</b> ${fmtBytes(d.size)}`;
  $("pkgPrevIcon").src="";
  $("pkgPrevIcon").style.display=d.has_icon?"block":"none";
  if(d.has_icon)$("pkgPrevIcon").src="/api/pkg/icon?path="+encodeURIComponent(p);
  $("pkgPrevMountBtn").classList.toggle("hidden",!window._ps4mActive||!d.title_id);
  $("pkgPrevMountBtn").onclick=async()=>{const rr=await fetch("/api/ps4mount/action",{method:"POST",headers:{"Content-Type":"application/json"},body:JSON.stringify({endpoint:"/api/mount?title_id="+encodeURIComponent(d.title_id)})});const dd=await rr.json();toast(dd.msg||dd.message||"Mount requested via ps4mount");};
  $("pkgPrevInstallBtn").onclick=()=>{$("pkgModal").classList.add("hidden");installPkg(p);};
  const el=$("pkgPrevEntries");el.innerHTML="";
  for(const en of (d.entries||[])){
    const row=document.createElement("div");row.className="item";row.style.padding="6px 10px";
    row.innerHTML=`<div class="meta"><b>${escHtml(en.name)}</b> (0x${en.id.toString(16)}) • ${fmtBytes(en.size)}</div>`;
    const db=document.createElement("button");db.className="btn sec";db.style.cssText="padding:4px 8px;font-size:11px";db.textContent="⬇️";
    db.onclick=()=>location.href="/api/pkg/entry?path="+encodeURIComponent(p)+"&id="+en.id;
    row.appendChild(db);el.appendChild(row);
  }
  $("pkgModal").classList.remove("hidden");
}
</script>
)HTML";

const char kIndexHtmlScript2[] = R"HTML(<script>
let gameGridMode=false;
$("gameViewBtn").onclick=()=>{gameGridMode=!gameGridMode;$("gameViewBtn").textContent=gameGridMode?"☰ List":"▦ Grid";gamesRender();};
gamesRender=function(){
  const q=($("gameSearch").value||"").toLowerCase();
  const gl=$("gamesList");gl.innerHTML="";
  gl.className=gameGridMode?"ggrid":"list";
  const arr=gamesCache.filter(g=>!q||g.tid.toLowerCase().includes(q)||(g.title||"").toLowerCase().includes(q));
  if(!arr.length){gl.innerHTML='<div class="sub">No games found in /user/appmeta</div>';return;}
  for(const g of arr){
    const title=g.title||g.tid;const ver=g.ver?("v"+g.ver+" • "):"";
    const mkSave=(tid,where)=>async()=>{
      const usb=(fmRootsInfo.find(x=>x.path.startsWith("/mnt/usb"))||{}).path||"/mnt/usb0";
      const dest=where==="usb"?(usb+"/ps5_savedata_backup"):"/data/OnionHEN/backups/savedata";
      const r=await fetch("/api/fs/backup_saves",{method:"POST",headers:{"Content-Type":"application/json"},body:JSON.stringify({tid,dest})});
      const d=await r.json();if(!d.ok)return toast(d.message||"No savedata");
      document.querySelector('.tab[data-tab="fm"]').click();fmStartTaskPoll();
    };
    const mkLaunch=tid=>async()=>{
      const r=await fetch("/api/games/launch",{method:"POST",headers:{"Content-Type":"application/json"},body:JSON.stringify({tid})});
      const d=await r.json();toast(d.message||(d.ok?"Launched":"Failed"));
    };
    if(gameGridMode){
      const c=document.createElement("div");c.className="gcard";
      if(g.hasIcon){
        const img=document.createElement("img");img.loading="lazy";
        img.src="/api/fs/download?path="+encodeURIComponent("/user/appmeta/"+g.tid+"/icon0.png")+"&inline=1";
        img.style.cssText="width:100%;aspect-ratio:1;border-radius:9px;object-fit:cover";c.appendChild(img);
      }
      const t=document.createElement("div");t.className="name";t.textContent=title;t.title=title;
      const m=document.createElement("div");m.className="meta";m.textContent=ver+g.tid;
      const row=document.createElement("div");row.className="row";row.style.marginTop="auto";
      const lb=document.createElement("button");lb.className="btn";lb.style.cssText="padding:5px 8px;font-size:11px;flex:1";lb.textContent="▶";lb.onclick=mkLaunch(g.tid);
      const ab=document.createElement("button");ab.className="btn sec";ab.style.cssText="padding:5px 7px;font-size:11px";ab.textContent="🎨";ab.title="Customize Art";ab.onclick=()=>openArtModal(g.tid,title);
      const ub=document.createElement("button");ub.className="btn sec";ub.style.cssText="padding:5px 7px;font-size:11px";ub.textContent="💾";ub.title="Save→USB";ub.onclick=mkSave(g.tid,"usb");
      const sb=document.createElement("button");sb.className="btn sec";sb.style.cssText="padding:5px 7px;font-size:11px";sb.textContent="📁";sb.title="Save→Local";sb.onclick=mkSave(g.tid,"local");
      row.append(lb,ab,ub,sb);c.append(t,m,row);gl.appendChild(c);
    }else{
      const el=document.createElement("div");el.className="item";
      const left=document.createElement("div");left.className="row";
      if(g.hasIcon){
        const img=document.createElement("img");img.loading="lazy";
        img.src="/api/fs/download?path="+encodeURIComponent("/user/appmeta/"+g.tid+"/icon0.png")+"&inline=1";
        img.style.cssText="width:44px;height:44px;border-radius:10px;object-fit:cover";left.appendChild(img);
      }
      const inf=document.createElement("div");
      inf.innerHTML=`<div class="name">${escHtml(title)} <span class="sub">${g.isPs4?"PS4":"PS5"}</span></div><div class="meta">${escHtml(ver+g.tid)}</div>`;
      left.appendChild(inf);
      const act=document.createElement("div");act.className="row";
      const lb=document.createElement("button");lb.className="btn";lb.style.cssText="padding:6px 10px;font-size:11px";lb.textContent="▶️ Launch";lb.onclick=mkLaunch(g.tid);
      const ab=document.createElement("button");ab.className="btn sec";ab.style.cssText="padding:6px 9px;font-size:11px";ab.textContent="🎨 Art";ab.onclick=()=>openArtModal(g.tid,title);
      const ub=document.createElement("button");ub.className="btn sec";ub.style.cssText="padding:6px 9px;font-size:11px";ub.textContent="💾 Save→USB";ub.onclick=mkSave(g.tid,"usb");
      const sb=document.createElement("button");sb.className="btn sec";sb.style.cssText="padding:6px 9px;font-size:11px";sb.textContent="📁 Save→Local";sb.onclick=mkSave(g.tid,"local");
      act.append(lb,ab,ub,sb);el.append(left,act);gl.appendChild(el);
    }
  }
};
async function trophiesLoad(){
  const r=await fetch("/api/trophies/list");const d=await r.json();
  const tl=$("trophyList");tl.innerHTML="";
  const arr=d.trophies||[];$("trophySub").textContent=arr.length?("("+arr.length+")"):"";
  if(!arr.length){tl.innerHTML='<div class="sub">No trophy sets found</div>';return;}
  for(const t of arr.slice(0,40)){
    const el=document.createElement("div");el.className="item";
    el.innerHTML=`<div class="name">${escHtml(t.name)} <span class="sub">${escHtml(t.kind)} • ${escHtml(t.uid)}</span></div>`;
    tl.appendChild(el);
  }
}
async function backupTrophies(where){
  const usb=(fmRootsInfo.find(x=>x.path.startsWith("/mnt/usb"))||{}).path||"/mnt/usb0";
  const dest=where==="usb"?(usb+"/OnionHEN/backups/trophies"):"/data/OnionHEN/backups/trophies";
  const r=await fetch("/api/trophies/backup",{method:"POST",headers:{"Content-Type":"application/json"},body:JSON.stringify({dest})});
  const d=await r.json();if(!d.ok)return toast(d.message||"Trophy backup failed");
  document.querySelector('.tab[data-tab="fm"]').click();fmStartTaskPoll();
}
const origGamesLoad=gamesLoad;
gamesLoad=async function(){trophiesLoad();return origGamesLoad();};

let mediaCache=[],mediaVis=[],mediaIdx=-1;const mediaSel=new Set();
function mediaUpdateBtns(){
  $("mediaZipBtn").disabled=mediaSel.size===0;
  $("mediaDelBtn").disabled=mediaSel.size===0;
  $("mediaSelAll").checked=mediaVis.length>0&&mediaVis.every(m=>mediaSel.has(m.path));
}
function mediaOpenIdx(idx){
  if(idx<0||idx>=mediaVis.length)return;
  mediaIdx=idx;const m=mediaVis[idx];
  const url="/api/fs/download?path="+encodeURIComponent(m.path)+"&inline=1";
  $("imgModalCap").textContent=`${m.name} (${fmtBytes(m.size)}) • ${idx+1}/${mediaVis.length}`;
  $("imgPrevBtn").disabled=idx<=0;$("imgNextBtn").disabled=idx>=mediaVis.length-1;
  $("imgPrevBtn").onclick=()=>mediaOpenIdx(mediaIdx-1);
  $("imgNextBtn").onclick=()=>mediaOpenIdx(mediaIdx+1);
  $("imgDlBtn").onclick=()=>location.href="/api/fs/download?path="+encodeURIComponent(m.path);
  $("imgDelBtn").onclick=async()=>{
    if(!confirm("Delete "+m.name+"?"))return;
    const r=await fetch("/api/fs/delete",{method:"POST",headers:{"Content-Type":"application/json"},body:JSON.stringify({path:m.path})});
    const d=await r.json();if(!d.ok)return toast(d.message||"Delete failed");
    closeMediaModal();mediaLoad();
  };
  fmHideModalViews();
  if(m.type==="video"){
    $("imgModalVid").classList.remove("hidden");
    $("imgModalVid").src=url;$("imgModalVid").play().catch(()=>{});
  }else{
    $("imgModalPic").classList.remove("hidden");$("imgModalPic").src=url;
  }
  $("imgModal").classList.remove("hidden");
}
$("imgPrevBtn").onclick=()=>mediaOpenIdx(mediaIdx-1);
$("imgNextBtn").onclick=()=>mediaOpenIdx(mediaIdx+1);
function mediaRender(){
  const q=($("mediaSearch").value||"").toLowerCase(),tp=$("mediaTypeSel").value||"all";
  const mg=$("mediaGrid");mg.innerHTML="";
  mediaVis=mediaCache.filter(m=>(tp==="all"||m.type===tp)&&(!q||m.name.toLowerCase().includes(q)));
  $("mediaCount").textContent=`(${mediaVis.length})`;
  if(!mediaVis.length){mg.innerHTML='<div class="sub">No captures found</div>';mediaUpdateBtns();return;}
  mediaVis.forEach((m,idx)=>{
    const c=document.createElement("div");c.className="mcard";
    if(m.type==="video"){
      const vd=document.createElement("div");vd.style.cssText="width:100%;aspect-ratio:16/9;display:grid;place-items:center;background:#070b12;font-size:28px";
      vd.textContent="🎬";vd.onclick=()=>mediaOpenIdx(idx);c.appendChild(vd);
    }else{
      const img=document.createElement("img");img.loading="lazy";
      img.src="/api/fs/download?path="+encodeURIComponent(m.path)+"&inline=1";
      img.style.cssText="width:100%;aspect-ratio:16/9;object-fit:cover;display:block";
      img.onclick=()=>mediaOpenIdx(idx);c.appendChild(img);
    }
    const bar=document.createElement("div");bar.className="row";bar.style.cssText="padding:6px 8px;justify-content:space-between";
    const chk=document.createElement("input");chk.type="checkbox";chk.checked=mediaSel.has(m.path);
    chk.onchange=()=>{if(chk.checked)mediaSel.add(m.path);else mediaSel.delete(m.path);mediaUpdateBtns();};
    const nm=document.createElement("span");nm.className="sub";nm.style.cssText="overflow:hidden;text-overflow:ellipsis;white-space:nowrap;max-width:85px";nm.textContent=m.name;
    const dl=document.createElement("button");dl.className="btn sec";dl.style.cssText="padding:3px 7px;font-size:11px";dl.textContent="⬇️";
    dl.onclick=()=>location.href="/api/fs/download?path="+encodeURIComponent(m.path);
    bar.append(chk,nm,dl);c.appendChild(bar);mg.appendChild(c);
  });
  mediaUpdateBtns();
}
async function mediaLoad(){
  const r=await fetch("/api/media/list");const d=await r.json();
  mediaCache=d.items||[];mediaSel.clear();mediaRender();
}
$("mediaRefreshBtn").onclick=mediaLoad;
$("mediaSearch").oninput=mediaRender;$("mediaTypeSel").onchange=mediaRender;
$("mediaSelAll").onchange=()=>{if($("mediaSelAll").checked)mediaVis.forEach(m=>mediaSel.add(m.path));else mediaSel.clear();mediaRender();};
$("mediaZipBtn").onclick=async()=>{
  const paths=Array.from(mediaSel);if(!paths.length)return;
  toast("Packing "+paths.length+" file(s)...");
  const r=await fetch("/api/media/zip",{method:"POST",headers:{"Content-Type":"application/json"},body:JSON.stringify({paths})});
  const d=await r.json();if(!d.ok)return toast(d.message||"Zip failed");
  location.href="/api/fs/download?path="+encodeURIComponent(d.path);
};
$("mediaDelBtn").onclick=async()=>{
  const paths=Array.from(mediaSel);if(!paths.length||!confirm("Delete "+paths.length+" capture(s)?"))return;
  for(const p of paths)await fetch("/api/fs/delete",{method:"POST",headers:{"Content-Type":"application/json"},body:JSON.stringify({path:p})});
  toast("Deleted "+paths.length+" capture(s)");mediaLoad();
};

let hexState={path:"",name:"",off:0,size:0,lines:[]};
function hexFilterRender(){
  const q=($("hexFilterInput").value||"").toLowerCase();
  const arr=q?hexState.lines.filter(l=>l.toLowerCase().includes(q)):hexState.lines;
  $("hexBody").textContent=arr.join("\n")||"(no matching lines)";
}
async function openHex(path,name,offset=0){
  hexState.path=path;hexState.name=name;hexState.off=Math.max(0,offset);
  const r=await fetch("/api/fs/hex?path="+encodeURIComponent(path)+"&offset="+hexState.off);
  const d=await r.json();if(!d.ok)return toast(d.message||"Hex read failed");
  hexState.size=d.size||0;hexState.off=d.offset||0;
  const h=d.hex||"";hexState.lines=[];
  for(let i=0;i<h.length;i+=32){
    const off=(hexState.off+i/2).toString(16).padStart(8,"0");
    let cols="",asc="";
    for(let j=0;j<32;j+=2){
      if(i+j<h.length){
        const byteHex=h.slice(i+j,i+j+2);const v=parseInt(byteHex,16);
        cols+=byteHex+" ";asc+=(v>=32&&v<127)?String.fromCharCode(v):".";
      }else cols+="   ";
    }
    hexState.lines.push(off+"  "+cols+" |"+asc+"|");
  }
  $("hexTitle").textContent="🔍 "+name+" ("+fmtBytes(hexState.size)+")";
  $("hexPageInfo").textContent=`Offset 0x${hexState.off.toString(16)} (${hexState.off}) — ${Math.min(hexState.size,hexState.off+4096)} / ${hexState.size} bytes`;
  $("hexPrevBtn").disabled=hexState.off<=0;
  $("hexNextBtn").disabled=hexState.off+4096>=hexState.size;
  $("hexDlBtn").onclick=()=>location.href="/api/fs/download?path="+encodeURIComponent(path);
  hexFilterRender();$("hexModal").classList.remove("hidden");
}
$("hexPrevBtn").onclick=()=>openHex(hexState.path,hexState.name,Math.max(0,hexState.off-4096));
$("hexNextBtn").onclick=()=>openHex(hexState.path,hexState.name,hexState.off+4096);
$("hexGoBtn").onclick=()=>{
  const v=$("hexOffInput").value.trim();if(!v)return;
  const off=v.startsWith("0x")?parseInt(v,16):parseInt(v,10);
  if(!isNaN(off)&&off>=0)openHex(hexState.path,hexState.name,off);
};
$("hexFilterInput").oninput=hexFilterRender;

function renderRecentElfs(){
  const box=$("elfRecentList");if(!box)return;box.innerHTML="";
  let arr=[];try{arr=JSON.parse(localStorage.getItem("oh_recent_elfs")||"[]");}catch{}
  for(const p of arr){
    const b=document.createElement("button");b.className="chip";b.textContent="⚡ "+p.split("/").pop();b.title="Re-run "+p;
    b.onclick=async()=>{
      const r=await fetch("/api/tools/payload",{method:"POST",headers:{"Content-Type":"application/json"},body:JSON.stringify({path:p})});
      const d=await r.json();toast(d.message||(d.ok?"Executed "+p.split("/").pop():"Inject failed"));
    };
    box.appendChild(b);
  }
}
async function runDroppedElfs(files){
  const list=[...files].filter(f=>/\.(elf|bin)$/i.test(f.name));
  if(!list.length)return toast("Drop .elf or .bin files");
  $("elfDropProg").classList.remove("hidden");
  for(const file of list){
    const t0=Date.now();
    await new Promise(resolve=>{
      const xhr=new XMLHttpRequest();
      xhr.open("POST","/api/fs/upload?dir="+encodeURIComponent("/data/OnionHEN/tmp")+"&name="+encodeURIComponent(file.name));
      xhr.upload.onprogress=e=>{if(e.lengthComputable){
        const pct=(e.loaded*100/e.total).toFixed(0),spd=fmtBytes(e.loaded/Math.max(.1,(Date.now()-t0)/1000))+"/s";
        $("elfDropBar").style.width=pct+"%";$("elfDropStat").textContent=`${file.name}: ${pct}% (${spd})`;
      }};
      xhr.onload=resolve;xhr.onerror=resolve;xhr.send(file);
    });
    const dst="/data/OnionHEN/tmp/"+file.name;
    const r=await fetch("/api/tools/payload",{method:"POST",headers:{"Content-Type":"application/json"},body:JSON.stringify({path:dst})});
    const d=await r.json();toast(d.message||(d.ok?("Executed "+file.name):"Inject failed"));
    if(d.ok){
      let arr=[];try{arr=JSON.parse(localStorage.getItem("oh_recent_elfs")||"[]");}catch{}
      arr=[dst,...arr.filter(x=>x!==dst)].slice(0,6);
      localStorage.setItem("oh_recent_elfs",JSON.stringify(arr));renderRecentElfs();
    }
  }
  $("elfDropProg").classList.add("hidden");
}
renderRecentElfs();
$("elfDropZone").onclick=()=>$("elfDropInput").click();
$("elfDropInput").onchange=e=>{if(e.target.files.length)runDroppedElfs(e.target.files);};
$("elfDropZone").ondragover=e=>{e.preventDefault();$("elfDropZone").classList.add("drag");};
$("elfDropZone").ondragleave=()=>$("elfDropZone").classList.remove("drag");
$("elfDropZone").ondrop=e=>{e.preventDefault();$("elfDropZone").classList.remove("drag");if(e.dataTransfer.files.length)runDroppedElfs(e.dataTransfer.files);};

document.addEventListener("keydown",e=>{
  if(!$("imgModal").classList.contains("hidden")){
    if(e.key==="ArrowLeft"&&!$("imgPrevBtn").disabled)$("imgPrevBtn").click();
    else if(e.key==="ArrowRight"&&!$("imgNextBtn").disabled)$("imgNextBtn").click();
    else if(e.key==="Escape")closeMediaModal();
  }else if(!$("hexModal").classList.contains("hidden")){
    if(e.key==="ArrowLeft"&&!$("hexPrevBtn").disabled)$("hexPrevBtn").click();
    else if(e.key==="ArrowRight"&&!$("hexNextBtn").disabled)$("hexNextBtn").click();
    else if(e.key==="Escape")$("hexModal").classList.add("hidden");
  }
});

$("shutdownStackBtn").onclick=async()=>{
  if(!confirm("Stop OnionHEN daemon and restart ShellUI?"))return;
  const r=await fetch("/api/system/shutdown_stack",{method:"POST"});const d=await r.json();
  toast(d.message||"Shutting down...");
};

/* Remote Music Player (Web Audio -> 48kHz S16 PCM -> PS5 sceAudioOut) */
let rmQueue=[],rmIdx=-1,rmGen=0,rmPaused=false,rmLoop=0,rmShuf=false,rmCtx=null,rmPcmL=null,rmPcmR=null,rmTotal=0,rmSent=0,rmBaseFrame=0,rmPumpTmr=null,rmBusy=false;
let rmLiveMode=false,rmAudEl=null,rmAudUrl="",rmProcNode=null,rmGainNode=null,rmSrcNode=null,rmLiveChunks=[],rmLiveSentSec=0;
function rmFmtTime(sec){sec=Math.max(0,Math.floor(sec));const m=Math.floor(sec/60),s=sec%60;return m+":"+(s<10?"0":"")+s;}
function rmCleanupLive(){
  rmLiveMode=false;rmLiveChunks=[];
  if(rmAudEl){try{rmAudEl.pause();}catch(_){}rmAudEl.src="";rmAudEl=null;}
  if(rmAudUrl){try{URL.revokeObjectURL(rmAudUrl);}catch(_){}rmAudUrl="";}
  if(rmProcNode){try{rmProcNode.disconnect();}catch(_){}rmProcNode.onaudioprocess=null;rmProcNode=null;}
  if(rmSrcNode){try{rmSrcNode.disconnect();}catch(_){}rmSrcNode=null;}
  if(rmGainNode){try{rmGainNode.disconnect();}catch(_){}rmGainNode=null;}
}
function rmEnsureCtx(){
  if(!rmCtx)rmCtx=new (window.AudioContext||window.webkitAudioContext)();
  if(rmCtx.state==="suspended")rmCtx.resume().catch(()=>{});
  return rmCtx;
}
function rmRenderQueue(){
  const ql=$("rmQueue");ql.innerHTML="";$("rmCount").textContent=`(${rmQueue.length})`;
  if(!rmQueue.length){ql.innerHTML='<div class="sub" style="padding:14px;text-align:center">No songs yet — tap "+ Add Songs" to pick music from your phone or PC</div>';return;}
  rmQueue.forEach((f,i)=>{
    const el=document.createElement("div");el.className="item"+(i===rmIdx?" sel":"");
    const left=document.createElement("div");left.style.cssText="flex:1;min-width:0;cursor:pointer";
    const nm=document.createElement("div");nm.className="name";nm.textContent=(i===rmIdx?"🔊 ":"🎵 ")+f.name;
    const mt=document.createElement("div");mt.className="meta";mt.textContent=fmtBytes(f.size);
    left.append(nm,mt);left.onclick=()=>rmPlayIdx(i);
    const rm=document.createElement("button");rm.className="btn danger";rm.style.cssText="padding:4px 8px;font-size:11px";rm.textContent="✕";
    rm.onclick=ev=>{ev.stopPropagation();rmQueue.splice(i,1);if(i===rmIdx)rmStop();else if(i<rmIdx)rmIdx--;rmRenderQueue();};
    el.append(left,rm);ql.appendChild(el);
  });
}
function rmAddFiles(files){
  const startEmpty=rmQueue.length===0;
  const picked=Array.from(files).filter(f=>!/^\._/.test(f.name)&&(f.type.startsWith("audio/")||/\.(mp3|m4a|aac|flac|ogg|wav|opus|webm|mp4|aiff?|alac|wma)$/i.test(f.name)));
  picked.sort((a,b)=>(a.webkitRelativePath||a.name).localeCompare(b.webkitRelativePath||b.name));
  for(const f of picked)rmQueue.push(f);
  rmRenderQueue();
  if(picked.length)toast(`Added ${picked.length} track(s)`);
  else toast("No supported audio files found");
  if(startEmpty&&rmQueue.length>0)rmPlayIdx(0);
}
async function rmCollectDropped(items){
  const out=[];
  async function walk(entry){
    if(entry.isFile){
      await new Promise(res=>entry.file(f=>{out.push(f);res();},()=>res()));
    }else if(entry.isDirectory){
      const rd=entry.createReader();
      await new Promise(res=>{
        const readBatch=()=>rd.readEntries(async ents=>{
          if(!ents.length)return res();
          for(const en of ents)await walk(en);
          readBatch();
        },()=>res());
        readBatch();
      });
    }
  }
  for(const it of items){
    const en=it.webkitGetAsEntry?it.webkitGetAsEntry():null;
    if(en)await walk(en);
    else{const f=it.getAsFile&&it.getAsFile();if(f)out.push(f);}
  }
  return out;
}
function rmDecodeTo48k(ab){
  const ctx=rmEnsureCtx();
  return ctx.decodeAudioData(ab).then(buf=>{
    const sr=buf.sampleRate,len=buf.length,c0=buf.getChannelData(0),c1=buf.numberOfChannels>1?buf.getChannelData(1):c0;
    if(sr===48000)return {l:c0,r:c1,len};
    const outLen=Math.floor(len*48000/sr),ol=new Float32Array(outLen),or=new Float32Array(outLen);
    for(let i=0;i<outLen;i++){const p=i*sr/48000,i0=Math.floor(p),i1=Math.min(i0+1,len-1),t=p-i0;ol[i]=c0[i0]*(1-t)+c0[i1]*t;or[i]=c1[i0]*(1-t)+c1[i1]*t;}
    return {l:ol,r:or,len:outLen};
  });
}
async function rmStartLiveFallback(f,myGen){
  const ctx=rmEnsureCtx();
  rmAudEl=document.createElement("audio");
  rmAudEl.preload="auto";
  rmAudUrl=URL.createObjectURL(f);
  rmAudEl.src=rmAudUrl;
  await new Promise((res,rej)=>{
    rmAudEl.oncanplay=()=>res();
    rmAudEl.onerror=()=>rej(new Error("Audio element load error"));
  });
  if(myGen!==rmGen)return;
  const r=await fetch("/api/audio/control",{method:"POST",headers:{"Content-Type":"application/json"},body:JSON.stringify({cmd:"start",gen:myGen,title:f.name})});
  const d=await r.json();if(!d.ok){$("rmState").textContent=d.error||"Audio Error";return toast(d.error||"PS5 AudioOut failed");}
  rmLiveMode=true;rmLiveSentSec=0;rmLiveChunks=[];
  rmSrcNode=ctx.createMediaElementSource(rmAudEl);
  rmProcNode=ctx.createScriptProcessor(4096,2,2);
  rmGainNode=ctx.createGain();rmGainNode.gain.value=0;
  const sr=ctx.sampleRate;
  rmProcNode.onaudioprocess=ev=>{
    if(!rmLiveMode||myGen!==rmGen||rmPaused)return;
    const ib=ev.inputBuffer,c0=ib.getChannelData(0),c1=ib.numberOfChannels>1?ib.getChannelData(1):c0,len=ib.length;
    const outLen=sr===48000?len:Math.floor(len*48000/sr);
    const pcm=new Int16Array(outLen*2);
    for(let k=0;k<outLen;k++){
      const p=sr===48000?k:(k*sr/48000),i0=Math.floor(p),i1=Math.min(i0+1,len-1),t=p-i0;
      const l=Math.max(-1,Math.min(1,c0[i0]*(1-t)+c0[i1]*t)),rr=Math.max(-1,Math.min(1,c1[i0]*(1-t)+c1[i1]*t));
      pcm[k*2]=l<0?l*32768:l*32767;pcm[k*2+1]=rr<0?rr*32768:rr*32767;
    }
    rmLiveChunks.push(pcm);
  };
  rmSrcNode.connect(rmProcNode);rmProcNode.connect(rmGainNode);rmGainNode.connect(ctx.destination);
  rmAudEl.onended=()=>{if(myGen===rmGen){if(rmLoop===2)rmPlayIdx(rmIdx);else rmNext(true);}};
  await rmAudEl.play();
  $("rmPlayBtn").textContent="⏸️ Pause";$("rmState").textContent="Streaming Hi-Res";
  if(!rmPumpTmr)rmPumpTmr=setInterval(rmPump,120);
}
async function rmPlayIdx(i){
  if(i<0||i>=rmQueue.length)return;
  rmCleanupLive();
  rmIdx=i;rmGen++;const myGen=rmGen;rmPaused=false;rmPcmL=rmPcmR=null;rmTotal=rmSent=0;rmRenderQueue();
  const f=rmQueue[i];$("rmTitle").textContent=f.name;$("rmState").textContent="Loading...";
  try{
    const dec=await rmDecodeTo48k(await f.arrayBuffer());
    if(myGen!==rmGen)return;
    rmPcmL=dec.l;rmPcmR=dec.r;rmTotal=dec.len;rmSent=0;rmBaseFrame=0;
    const r=await fetch("/api/audio/control",{method:"POST",headers:{"Content-Type":"application/json"},body:JSON.stringify({cmd:"start",gen:myGen,title:f.name})});
    const d=await r.json();if(!d.ok){$("rmState").textContent=d.error||"Audio Error";return toast(d.error||"PS5 AudioOut failed");}
    $("rmPlayBtn").textContent="⏸️ Pause";$("rmState").textContent="Streaming";
    if(!rmPumpTmr)rmPumpTmr=setInterval(rmPump,180);
    rmPump();
  }catch(_){
    if(myGen!==rmGen)return;
    try{await rmStartLiveFallback(f,myGen);}
    catch(e2){$("rmState").textContent="Decode failed";toast("Cannot play "+f.name);if(rmQueue.length>1&&i+1<rmQueue.length)setTimeout(()=>rmPlayIdx(i+1),300);}
  }
}
async function rmPump(){
  if(rmBusy||rmIdx<0)return;
  if(!rmLiveMode&&!rmPcmL)return;
  rmBusy=true;
  try{
    if(rmLiveMode){
      if(rmLiveChunks.length){
        const batch=rmLiveChunks.splice(0,rmLiveChunks.length);
        let tot=0;for(const b of batch)tot+=b.length;
        const merged=new Int16Array(tot);let off=0;
        for(const b of batch){merged.set(b,off);off+=b.length;}
        await fetch("/api/audio/push?gen="+rmGen,{method:"POST",body:merged.buffer});
      }
      const r=await fetch("/api/audio/status");const st=await r.json();
      if(st.ok&&st.gen===rmGen&&rmAudEl){
        const curSec=rmAudEl.currentTime||0,totSec=rmAudEl.duration||0;
        $("rmTime").textContent=rmFmtTime(curSec)+" / "+rmFmtTime(totSec);
        $("rmBuf").textContent="Buffer: "+(st.buffered_ms/1000).toFixed(1)+"s";
        $("rmSeek").value=totSec>0?Math.min(1000,Math.floor(curSec*1000/totSec)):0;
        $("rmState").textContent=st.paused?"Paused":(st.error?"Error: "+st.error:"Playing Hi-Res on PS5");
      }
      rmBusy=false;return;
    }
    const r=await fetch("/api/audio/status");const st=await r.json();
    if(!st.ok||!st.playing||st.gen!==rmGen){rmBusy=false;return;}
    const curSec=(rmBaseFrame/48000)+(st.played_ms/1000),totSec=rmTotal/48000;
    $("rmTime").textContent=rmFmtTime(curSec)+" / "+rmFmtTime(totSec);
    $("rmBuf").textContent="Buffer: "+(st.buffered_ms/1000).toFixed(1)+"s";
    $("rmSeek").value=totSec>0?Math.min(1000,Math.floor(curSec*1000/totSec)):0;
    $("rmState").textContent=st.paused?"Paused":(st.error?"Error: "+st.error:"Playing on PS5");
    if(!st.paused&&st.buffered_ms<2500&&rmSent<rmTotal){
      const frames=Math.min(24000,rmTotal-rmSent); // 0.5s @ 48kHz
      const buf=new Int16Array(frames*2);
      for(let k=0;k<frames;k++){
        const l=Math.max(-1,Math.min(1,rmPcmL[rmSent+k])),rr=Math.max(-1,Math.min(1,rmPcmR[rmSent+k]));
        buf[k*2]=l<0?l*32768:l*32767;buf[k*2+1]=rr<0?rr*32768:rr*32767;
      }
      const pr=await fetch("/api/audio/push?gen="+rmGen,{method:"POST",body:buf.buffer});
      const pd=await pr.json();
      if(pd.ok)rmSent+=frames;
    }else if(rmSent>=rmTotal&&st.buffered_ms===0&&!st.paused){
      if(rmLoop===2)rmPlayIdx(rmIdx);
      else rmNext(true);
    }
  }catch(_){}
  rmBusy=false;
}
function rmNext(auto){
  if(!rmQueue.length)return;
  if(rmShuf&&rmQueue.length>1){let n=rmIdx;while(n===rmIdx)n=Math.floor(Math.random()*rmQueue.length);rmPlayIdx(n);}
  else if(rmIdx+1<rmQueue.length)rmPlayIdx(rmIdx+1);
  else if(rmLoop===1||!auto)rmPlayIdx(0);
  else rmStop();
}
async function rmStop(){
  rmGen++;rmPcmL=rmPcmR=null;rmTotal=rmSent=0;rmCleanupLive();
  if(rmPumpTmr){clearInterval(rmPumpTmr);rmPumpTmr=null;}
  await fetch("/api/audio/control",{method:"POST",headers:{"Content-Type":"application/json"},body:JSON.stringify({cmd:"stop"})}).catch(()=>{});
  $("rmState").textContent="Stopped";$("rmPlayBtn").textContent="▶️ Play";$("rmSeek").value=0;$("rmTime").textContent="0:00 / 0:00";$("rmBuf").textContent="Buffer: 0.0s";
}
async function rmPickFolder(){
  if(window.showDirectoryPicker){
    try{
      const dir=await window.showDirectoryPicker();
      const out=[];
      async function walkDir(d,prefix){
        for await(const [name,h] of d.entries()){
          if(h.kind==="file"){
            const f=await h.getFile();
            out.push(f);
          }else if(h.kind==="directory"){
            await walkDir(h,prefix+name+"/");
          }
        }
      }
      await walkDir(dir,"");
      rmAddFiles(out);
      return;
    }catch(e){
      if(e&&e.name==="AbortError")return;
    }
  }
  $("rmFolderIn").click();
}
$("rmDrop").onclick=ev=>{if(ev.target.tagName!=="BUTTON")$("rmFileIn").click();};
$("rmPickFilesBtn").onclick=ev=>{ev.stopPropagation();$("rmFileIn").click();};
$("rmPickFolderBtn").onclick=ev=>{ev.stopPropagation();rmPickFolder();};
$("rmAddBtn").onclick=()=>$("rmFileIn").click();
$("rmAddDirBtn").onclick=()=>rmPickFolder();
$("rmFileIn").onchange=e=>{if(e.target.files.length)rmAddFiles(e.target.files);e.target.value="";};
$("rmFolderIn").onchange=e=>{if(e.target.files.length)rmAddFiles(e.target.files);e.target.value="";};
$("rmDrop").ondragover=e=>{e.preventDefault();$("rmDrop").classList.add("drag");};
$("rmDrop").ondragleave=()=>$("rmDrop").classList.remove("drag");
$("rmDrop").ondrop=async e=>{
  e.preventDefault();$("rmDrop").classList.remove("drag");
  if(e.dataTransfer.items&&e.dataTransfer.items.length){
    const list=await rmCollectDropped(e.dataTransfer.items);
    if(list.length)rmAddFiles(list);
  }else if(e.dataTransfer.files.length){
    rmAddFiles(e.dataTransfer.files);
  }
};
$("rmPlayBtn").onclick=async()=>{
  if(rmIdx<0){if(rmQueue.length)rmPlayIdx(0);return;}
  rmPaused=!rmPaused;
  if(rmLiveMode&&rmAudEl){if(rmPaused)rmAudEl.pause();else rmAudEl.play().catch(()=>{});}
  await fetch("/api/audio/control",{method:"POST",headers:{"Content-Type":"application/json"},body:JSON.stringify({cmd:rmPaused?"pause":"resume"})});
  $("rmPlayBtn").textContent=rmPaused?"▶️ Resume":"⏸️ Pause";
};
$("rmStopBtn").onclick=rmStop;
$("rmPrevBtn").onclick=()=>rmPlayIdx(rmIdx>0?rmIdx-1:rmQueue.length-1);
$("rmNextBtn").onclick=()=>rmNext(false);
$("rmLoopBtn").onclick=()=>{rmLoop=(rmLoop+1)%3;$("rmLoopBtn").textContent=rmLoop===0?"🔁 Off":(rmLoop===1?"🔁 All":"🔂 One");};
$("rmShufBtn").onclick=()=>{rmShuf=!rmShuf;$("rmShufBtn").textContent=rmShuf?"🔀 On":"🔀 Off";};
$("rmClrBtn").onclick=()=>{rmQueue=[];rmIdx=-1;rmStop();rmRenderQueue();};
$("rmVol").oninput=async()=>{
  const v=+$("rmVol").value;$("rmVolTxt").textContent=v+"%";
  await fetch("/api/audio/control",{method:"POST",headers:{"Content-Type":"application/json"},body:JSON.stringify({cmd:"volume",volume:v})}).catch(()=>{});
};
$("rmSeek").onchange=async()=>{
  if(rmIdx<0)return;
  if(rmLiveMode&&rmAudEl&&rmAudEl.duration){
    rmAudEl.currentTime=(+$("rmSeek").value/1000)*rmAudEl.duration;
    rmLiveChunks=[];rmGen++;
    await fetch("/api/audio/control",{method:"POST",headers:{"Content-Type":"application/json"},body:JSON.stringify({cmd:"start",gen:rmGen,title:rmQueue[rmIdx].name})});
    return;
  }
  if(!rmTotal)return;
  rmGen++;const f=Math.floor((+$("rmSeek").value/1000)*rmTotal);
  rmSent=f;rmBaseFrame=f;
  await fetch("/api/audio/control",{method:"POST",headers:{"Content-Type":"application/json"},body:JSON.stringify({cmd:"start",gen:rmGen,title:rmQueue[rmIdx].name})});
  rmPump();
};
rmRenderQueue();

function makeQrSvg(text){
  const b=[];const u=new TextEncoder().encode(text);
  if(u.length>53)return '<div style="color:#000;font-size:12px">URL too long for QR</div>';
  b.push(0x40|(u.length>>4),((u.length&0xf)<<4)|(u[0]>>4));
  for(let i=0;i<u.length-1;i++)b.push(((u[i]&0xf)<<4)|(u[i+1]>>4));
  b.push((u[u.length-1]&0xf)<<4);
  for(let i=0;b.length<55;i++)b.push(i%2?0x11:0xec);
  const gfExp=new Uint8Array(512),gfLog=new Uint8Array(256);
  let x=1;for(let i=0;i<255;i++){gfExp[i]=x;gfLog[x]=i;x<<=1;if(x&256)x^=0x11d;}
  for(let i=255;i<512;i++)gfExp[i]=gfExp[i-255];
  const mul=(a,b)=>(!a||!b)?0:gfExp[gfLog[a]+gfLog[b]];
  let g=[1];for(let i=0;i<15;i++){const ng=new Array(g.length+1).fill(0);for(let j=0;j<g.length;j++){ng[j]^=g[j];ng[j+1]^=mul(g[j],gfExp[i]);}g=ng;}
  const ec=new Array(15).fill(0);
  for(const d of b){const f=d^ec.shift();ec.push(0);if(f)for(let j=0;j<15;j++)ec[j]^=mul(g[j+1],f);}
  const cw=b.concat(ec);const N=29;
  const m=Array.from({length:N},()=>Array(N).fill(-1));
  const res=Array.from({length:N},()=>Array(N).fill(false));
  const set=(r,c,v)=>{m[r][c]=v?1:0;res[r][c]=true;};
  const finder=(r0,c0)=>{for(let r=-1;r<=7;r++)for(let c=-1;c<=7;c++){const rr=r0+r,cc=c0+c;if(rr<0||rr>=N||cc<0||cc>=N)continue;const on=r>=0&&r<=6&&c>=0&&c<=6&&(r===0||r===6||c===0||c===6||(r>=2&&r<=4&&c>=2&&c<=4));set(rr,cc,on);}};
  finder(0,0);finder(0,N-7);finder(N-7,0);
  for(let r=20;r<=24;r++)for(let c=20;c<=24;c++)set(r,c,r===20||r===24||c===20||c===24||(r===22&&c===22));
  for(let i=8;i<N-8;i++){if(!res[6][i])set(6,i,i%2===0);if(!res[i][6])set(i,6,i%2===0);}
  for(let i=0;i<9;i++){if(!res[8][i])res[8][i]=true;if(!res[i][8])res[i][8]=true;}
  for(let i=0;i<8;i++){res[8][N-1-i]=true;res[N-1-i][8]=true;}
  set(N-8,8,true);
  let bi=0,up=true;
  for(let c=N-1;c>=1;c-=2){
    if(c===6)c=5;
    for(let k=0;k<N;k++){
      const r=up?N-1-k:k;
      for(let dc=0;dc<2;dc++){
        const cc=c-dc;
        if(!res[r][cc]){const bit=bi<cw.length*8?((cw[bi>>3]>>(7-(bi&7)))&1):0;m[r][cc]=bit^((r+cc)%2===0?1:0);bi++;}
      }
    }
    up=!up;
  }
  const fmt=0x77C4;
  for(let i=0;i<15;i++){
    const v=(fmt>>i)&1;
    if(i<6)m[i][8]=v;else if(i<8)m[i+1][8]=v;else m[N-15+i][8]=v;
    if(i<8)m[8][N-1-i]=v;else if(i<9)m[8][15-i]=v;else m[8][14-i]=v;
  }
  let rects="";
  for(let r=0;r<N;r++)for(let c=0;c<N;c++)if(m[r][c]===1)rects+=`<rect x="${c+2}" y="${r+2}" width="1" height="1"/>`;
  return `<svg viewBox="0 0 ${N+4} ${N+4}" width="210" height="210" shape-rendering="crispEdges"><rect width="${N+4}" height="${N+4}" fill="#fff"/><g fill="#000">${rects}</g></svg>`;
}
$("qrBtn").onclick=()=>{
  const u=location.origin+"/";
  $("qrBox").innerHTML=makeQrSvg(u);
  $("qrUrlText").textContent=u;
  $("qrModal").classList.remove("hidden");
};

let artTid="";
function openArtModal(tid,title){
  artTid=tid;$("artTitle").textContent="🎨 "+title+" ("+tid+")";
  $("artFileIn").value="";$("artModal").classList.remove("hidden");
}
$("artSaveBtn").onclick=async()=>{
  const f=$("artFileIn").files[0];if(!f||!artTid)return toast("Pick a PNG image");
  $("artSaveBtn").disabled=true;
  try{
    const kind=$("artKindSel").value;
    const r=await fetch("/api/games/set_art?tid="+encodeURIComponent(artTid)+"&kind="+encodeURIComponent(kind),{method:"POST",body:f});
    const d=await r.json();toast(d.message||(d.ok?"Updated!":"Failed"));
    if(d.ok){$("artModal").classList.add("hidden");gamesLoad();}
  }catch{toast("Upload failed");}
  $("artSaveBtn").disabled=false;
};

$("spdBtn").onclick=async()=>{
  $("spdBtn").disabled=true;$("spdRes").textContent="Testing Download (16 MB)...";
  try{
    const t0=performance.now();
    const r=await fetch("/api/system/speedtest_dl?mb=16");const ab=await r.arrayBuffer();
    const dlSec=Math.max(.05,(performance.now()-t0)/1000);
    const dlMbps=((ab.byteLength/1048576)/dlSec).toFixed(1);
    $("spdRes").textContent=`DL: ${dlMbps} MB/s • Testing Upload (16 MB)...`;
    const u0=performance.now();
    await fetch("/api/system/speedtest_ul",{method:"POST",body:new Uint8Array(16*1024*1024)});
    const ulSec=Math.max(.05,(performance.now()-u0)/1000);
    const ulMbps=(16/ulSec).toFixed(1);
    $("spdRes").textContent=`⚡ DL: ${dlMbps} MB/s (${(dlMbps*8).toFixed(0)} Mbps) • UL: ${ulMbps} MB/s (${(ulMbps*8).toFixed(0)} Mbps)`;
  }catch{toast("Speedtest failed");}
  $("spdBtn").disabled=false;
};

async function mountsLoad(){
  const r=await fetch("/api/system/mounts");const d=await r.json();
  const ml=$("mountsList");ml.innerHTML="";
  for(const m of (d.mounts||[])){
    const used=Math.max(0,m.total-m.free),pct=m.total?Math.round(used*100/m.total):0;
    const el=document.createElement("div");el.className="item";
    el.innerHTML=`<div class="name">${escHtml(m.path)}</div><div class="meta">${fmtBytes(m.free)} free / ${fmtBytes(m.total)} (${pct}% used)</div>`;
    ml.appendChild(el);
  }
}
const origToolsLoad=toolsLoad;
toolsLoad=async function(){mountsLoad();return origToolsLoad();};

async function fmGlobalSearch(minMb){
  const root=fmPanes[fmActive].cur||"/data";
  const q=$("fmGlobalQ").value.trim();
  if(!q&&!minMb)return toast("Enter search query or click >100MB");
  const box=$("fmSearchRes");box.classList.remove("hidden");box.innerHTML='<div class="sub">Searching '+escHtml(root)+'...</div>';
  const r=await fetch("/api/fs/search?root="+encodeURIComponent(root)+"&q="+encodeURIComponent(q)+(minMb?("&min_mb="+minMb):""));
  const d=await r.json();box.innerHTML="";
  const arr=d.items||[];
  if(!arr.length){box.innerHTML='<div class="sub">No matches found</div>';return;}
  for(const it of arr){
    const row=document.createElement("div");row.className="item";row.style.padding="6px 10px";
    row.innerHTML=`<div style="min-width:0;flex:1"><div class="name">${it.dir?"📁 ":"📄 "}${escHtml(it.name)}</div><div class="meta">${escHtml(it.path)} • ${it.dir?"Folder":fmtBytes(it.size)}</div></div>`;
    const go=document.createElement("button");go.className="btn sec";go.style.cssText="padding:4px 8px;font-size:11px";go.textContent="Open";
    go.onclick=()=>{const dir=it.dir?it.path:(it.path.slice(0,it.path.lastIndexOf("/"))||"/");fmLoad(fmActive,dir);box.classList.add("hidden");};
    row.appendChild(go);box.appendChild(row);
  }
}
$("fmGlobalGoBtn").onclick=()=>fmGlobalSearch(0);
$("fmBigFilesBtn").onclick=()=>fmGlobalSearch(100);

function ovPreviewUpdate(){
  const x=Number($("cfgOvX").value||0),y=Number($("cfgOvY").value||0);
  const bx=$("ovPreviewBox"),bd=$("ovPreviewBadge");if(!bx||!bd)return;
  const px=Math.max(4,Math.min(bx.clientWidth-80,Math.round((bx.clientWidth/2)+(x/300)*(bx.clientWidth/2-40))));
  const py=Math.max(4,Math.min(bx.clientHeight-22,Math.round((bx.clientHeight/2)+(y/300)*(bx.clientHeight/2-12))));
  bd.style.left=px+"px";bd.style.top=py+"px";
}
function setOvPreset(x,y){$("cfgOvX").value=x;$("cfgOvY").value=y;$("ovXVal").textContent=x;$("ovYVal").textContent=y;ovPreviewUpdate();}
$("cfgOvX").addEventListener("input",ovPreviewUpdate);
$("cfgOvY").addEventListener("input",ovPreviewUpdate);

$("feedFetchBtn").onclick=async()=>{
  const url=$("feedUrlInput").value.trim();if(!url)return toast("Enter a http:// feed.json URL");
  const fl=$("feedList");fl.innerHTML='<div class="sub">Loading feed...</div>';
  const r=await fetch("/api/store/fetch",{method:"POST",headers:{"Content-Type":"application/json"},body:JSON.stringify({url})});
  const d=await r.json();fl.innerHTML="";
  const arr=Array.isArray(d)?d:(d.items||d.apps||d.packages||[]);
  if(!arr.length){fl.innerHTML='<div class="sub">'+(escHtml(d.message||"No items in feed"))+'</div>';return;}
  for(const it of arr){
    const el=document.createElement("div");el.className="item";
    const nm=it.title||it.name||"Homebrew",u=it.url||it.pkg||"";
    el.innerHTML=`<div style="min-width:0;flex:1"><div class="name">${escHtml(nm)}</div><div class="meta">${escHtml(it.desc||it.version||u)}</div></div>`;
    const ib=document.createElement("button");ib.className="btn";ib.style.cssText="padding:5px 9px;font-size:11px";ib.textContent="Install";
    ib.onclick=async()=>{
      if(!u)return;
      toast("Fetching "+nm+"...");
      const rr=await fetch("/api/install-url",{method:"POST",headers:{"Content-Type":"application/json"},body:JSON.stringify({url:u,install:true})});
      const dd=await rr.json();toast(dd.message||(dd.ok?"Queued!":"Failed"));
    };
    el.appendChild(ib);fl.appendChild(el);
  }
};

function cmdRender(){
  const q=($("cmdInput").value||"").toLowerCase(),cl=$("cmdList");cl.innerHTML="";
  const cmds=[
    {n:"📦 Go to Remote PKG",fn:()=>document.querySelector('.tab[data-tab="pkg"]').click()},
    {n:"📂 Go to File Manager",fn:()=>document.querySelector('.tab[data-tab="fm"]').click()},
    {n:"🕹️ Go to Installed Games",fn:()=>document.querySelector('.tab[data-tab="games"]').click()},
    {n:"📸 Go to Media Gallery",fn:()=>document.querySelector('.tab[data-tab="media"]').click()},
    {n:"🔌 Go to Tools & Speedtest",fn:()=>document.querySelector('.tab[data-tab="tools"]').click()},
    {n:"⚡ Run LAN Speedtest",fn:()=>{document.querySelector('.tab[data-tab="tools"]').click();$("spdBtn").click();}},
    {n:"🐘 Find Files >100MB",fn:()=>{document.querySelector('.tab[data-tab="fm"]').click();$("fmBigFilesBtn").click();}},
    {n:"❄️ Fan Preset: Cool (62°C)",fn:()=>setFanPreset(62)},
    {n:"📦 Export Diagnostics .zip",fn:()=>location.href="/api/system/diag_zip"},
    {n:"📱 Show Mobile QR Code",fn:()=>$("qrBtn").click()}
  ];
  for(const c of cmds.filter(x=>!q||x.n.toLowerCase().includes(q))){
    const el=document.createElement("div");el.className="item";el.style.cursor="pointer";
    el.innerHTML=`<div class="name">${escHtml(c.n)}</div>`;
    el.onclick=()=>{$("cmdModal").classList.add("hidden");c.fn();};
    cl.appendChild(el);
  }
}
function cmdOpen(){$("cmdInput").value="";cmdRender();$("cmdModal").classList.remove("hidden");$("cmdInput").focus();}
$("cmdBtn").onclick=cmdOpen;$("cmdInput").oninput=cmdRender;
document.addEventListener("keydown",e=>{
  if((e.ctrlKey||e.metaKey)&&e.key.toLowerCase()==="k"){e.preventDefault();cmdOpen();}
  else if(e.key==="Escape"&&!$("cmdModal").classList.contains("hidden")){$("cmdModal").classList.add("hidden");}
});
document.querySelectorAll(".tab").forEach(tb=>tb.addEventListener("click",()=>{
  const t=tb.dataset.tab;
  document.querySelectorAll("#mobBar button").forEach(x=>x.classList.toggle("active",x.dataset.mt===t));
}));
document.querySelectorAll("#mobBar button").forEach(b=>b.onclick=()=>{
  const t=b.dataset.mt;
  document.querySelectorAll("#mobBar button").forEach(x=>x.classList.toggle("active",x===b));
  const btn=document.querySelector(`.tab[data-tab="${t}"]`);if(btn)btn.click();
});

const origCheatsLoad=cheatsLoad;
cheatsLoad=async function(){
  await origCheatsLoad();
  try{
    const r=await fetch("/api/cheats/list");const d=await r.json();
    const fl=$("cheatFilesList");fl.innerHTML="";
    const arr=d.files||[];
    if(!arr.length){fl.innerHTML='<div class="sub">No files in /data/OnionHEN/cheats</div>';return;}
    for(const f of arr){
      const el=document.createElement("div");el.className="item";el.style.padding="6px 10px";
      el.innerHTML=`<div style="min-width:0;flex:1"><div class="name">${escHtml(f.name)}</div><div class="meta">${fmtBytes(f.size)}</div></div>`;
      const act=document.createElement("div");act.className="row";
      const hb=document.createElement("button");hb.className="btn sec";hb.style.cssText="padding:4px 8px;font-size:11px";hb.textContent="🔍";hb.onclick=()=>openHex(f.path,f.name);
      const db=document.createElement("button");db.className="btn danger";db.style.cssText="padding:4px 8px;font-size:11px";db.textContent="🗑️";
      db.onclick=async()=>{if(!confirm("Delete "+f.name+"?"))return;await fetch("/api/fs/delete",{method:"POST",headers:{"Content-Type":"application/json"},body:JSON.stringify({path:f.path})});cheatsLoad();};
      act.append(hb,db);el.append(act);fl.appendChild(el);
    }
  }catch{}
};
$("cheatRefreshBtn").onclick=cheatsLoad;
$("cheatFileUpBtn").onclick=()=>$("cheatFileUpIn").click();
$("cheatFileUpIn").onchange=async e=>{
  const files=e.target.files;if(!files||!files.length)return;
  for(const f of files){
    await fetch("/api/fs/upload?dir="+encodeURIComponent("/data/OnionHEN/cheats")+"&name="+encodeURIComponent(f.name),{method:"POST",body:f});
    if(f.name.toLowerCase().endsWith(".zip")){
      await fetch("/api/cheats/import_file",{method:"POST",headers:{"Content-Type":"application/json"},body:JSON.stringify({path:"/data/OnionHEN/cheats/"+f.name})});
    }
  }
  $("cheatFileUpIn").value="";toast("Uploaded "+files.length+" cheat file(s)");cheatsLoad();
};

applyPrefs();refresh().then(ovPreviewUpdate);
</script>
</body>
</html>
)HTML";

void send_response(int fd, int status, const char *status_text,
                   const char *content_type, const char *body, size_t len) {
  char hdr[512];
  const int n = std::snprintf(
      hdr, sizeof(hdr),
      "HTTP/1.1 %d %s\r\nContent-Type: %s\r\nContent-Length: %zu\r\n"
      "Connection: close\r\nAccess-Control-Allow-Origin: *\r\n\r\n",
      status, status_text, content_type, len);
  if (n > 0) {
    (void)send(fd, hdr, static_cast<size_t>(n), 0);
  }
  size_t off = 0;
  while (off < len) {
    const ssize_t w = send(fd, body + off, len - off, 0);
    if (w <= 0)
      break;
    off += static_cast<size_t>(w);
  }
}

void send_json(int fd, int status, const std::string &json) {
  send_response(fd, status, status == 200 ? "OK" : "Bad Request",
                "application/json", json.data(), json.size());
}

std::string json_escape(std::string_view s) {
  std::string out;
  out.reserve(s.size() + 8);
  for (char c : s) {
    if (c == '"' || c == '\\') {
      out.push_back('\\');
      out.push_back(c);
    } else if (c == '\n') {
      out += "\\n";
    } else if (static_cast<unsigned char>(c) >= 0x20) {
      out.push_back(c);
    }
  }
  return out;
}

std::string url_decode(std::string_view s) {
  std::string out;
  out.reserve(s.size());
  for (size_t i = 0; i < s.size(); ++i) {
    if (s[i] == '%' && i + 2 < s.size() &&
        std::isxdigit(static_cast<unsigned char>(s[i + 1])) &&
        std::isxdigit(static_cast<unsigned char>(s[i + 2]))) {
      char hex[3] = {s[i + 1], s[i + 2], '\0'};
      out.push_back(static_cast<char>(std::strtol(hex, nullptr, 16)));
      i += 2;
    } else if (s[i] == '+') {
      out.push_back(' ');
    } else {
      out.push_back(s[i]);
    }
  }
  return out;
}

std::string query_param(std::string_view query, std::string_view key) {
  size_t pos = 0;
  while (pos < query.size()) {
    const size_t amp = query.find('&', pos);
    const std::string_view pair =
        query.substr(pos, amp == std::string_view::npos ? query.size() - pos
                                                        : amp - pos);
    const size_t eq = pair.find('=');
    if (eq != std::string_view::npos && pair.substr(0, eq) == key) {
      return url_decode(pair.substr(eq + 1));
    }
    if (amp == std::string_view::npos)
      break;
    pos = amp + 1;
  }
  return {};
}

std::string sanitize_file_name(std::string raw) {
  const size_t slash = raw.find_last_of("/\\");
  if (slash != std::string::npos)
    raw = raw.substr(slash + 1);
  std::string out;
  for (char c : raw) {
    if (std::isalnum(static_cast<unsigned char>(c)) || c == '.' || c == '-' ||
        c == '_' || c == ' ') {
      out.push_back(c);
    } else {
      out.push_back('_');
    }
  }
  if (out.empty() || out == "." || out == "..")
    out = "upload.bin";
  return out;
}

std::string sanitize_pkg_name(std::string raw) {
  std::string out = sanitize_file_name(std::move(raw));
  if (out.size() < 5 || out.substr(out.size() - 4) != ".pkg") {
    out += ".pkg";
  }
  return out;
}

bool is_valid_tid(std::string_view tid) {
  if (tid.size() != 9)
    return false;
  for (unsigned char c : tid) {
    if (!std::isalnum(c))
      return false;
  }
  return true;
}

bool is_safe_segment(std::string_view s) {
  return !s.empty() && s != "." && s != ".." &&
         s.find('/') == std::string_view::npos &&
         s.find('\\') == std::string_view::npos &&
         s.find("..") == std::string_view::npos;
}

bool is_safe_abs_path(const std::string &p) {
  if (p.empty() || p.front() != '/' || p.size() >= 1024)
    return false;
  if (p.find("..") != std::string::npos) {
    size_t i = 0;
    while (i < p.size()) {
      const size_t sl = p.find('/', i);
      const std::string_view seg(
          p.data() + i, (sl == std::string::npos ? p.size() : sl) - i);
      if (seg == "." || seg == "..")
        return false;
      if (sl == std::string::npos)
        break;
      i = sl + 1;
    }
  }
  return true;
}

bool is_protected_root(const std::string &p) {
  return p == "/" || p == "/data" || p == "/user" || p == "/mnt" ||
         p == "/system" || p == "/system_ex" || p == "/dev";
}

bool path_exists(const std::string &p) {
  struct stat st {};
  return ::lstat(p.c_str(), &st) == 0;
}

bool is_same_or_subpath(const std::string &src, const std::string &dst) {
  if (src == dst)
    return true;
  if (src == "/")
    return true;
  return dst.size() > src.size() && dst.compare(0, src.size(), src) == 0 &&
         dst[src.size()] == '/';
}

uint64_t mono_ns() {
  struct timespec ts {};
  clock_gettime(CLOCK_MONOTONIC, &ts);
  return static_cast<uint64_t>(ts.tv_sec) * 1000000000ULL +
         static_cast<uint64_t>(ts.tv_nsec);
}

void get_fs_space(const std::string &p, uint64_t &free_b, uint64_t &total_b) {
  free_b = 0;
  total_b = 0;
  struct statvfs sv {};
  if (::statvfs(p.c_str(), &sv) == 0) {
    free_b = static_cast<uint64_t>(sv.f_bavail) * sv.f_frsize;
    total_b = static_cast<uint64_t>(sv.f_blocks) * sv.f_frsize;
  }
}

struct FsTaskItem {
  std::string from;
  std::string to;
};

struct FsTaskState {
  pthread_mutex_t mu = PTHREAD_MUTEX_INITIALIZER;
  bool active = false;
  std::atomic<bool> cancel{false};
  std::string op;
  bool overwrite = false;
  bool auto_install = false;
  std::vector<FsTaskItem> items;
  uint64_t total_bytes = 0;
  uint64_t done_bytes = 0;
  uint64_t total_files = 0;
  uint64_t done_files = 0;
  std::string current_file;
  std::string error;
  bool ok = true;
  uint64_t start_ns = 0;
};

FsTaskState g_fs_task;

void *fs_task_worker(void *);

bool start_fs_task(const std::string &op, bool overwrite,
                   std::vector<FsTaskItem> items, bool auto_install,
                   int &http_status, std::string &err_out) {
  pthread_mutex_lock(&g_fs_task.mu);
  if (g_fs_task.active) {
    pthread_mutex_unlock(&g_fs_task.mu);
    http_status = 409;
    err_out = "Another transfer is already running";
    return false;
  }
  g_fs_task.active = true;
  g_fs_task.cancel.store(false, std::memory_order_release);
  g_fs_task.op = op;
  g_fs_task.overwrite = overwrite;
  g_fs_task.auto_install = auto_install;
  g_fs_task.items = std::move(items);
  g_fs_task.total_bytes = 0;
  g_fs_task.done_bytes = 0;
  g_fs_task.total_files = 0;
  g_fs_task.done_files = 0;
  g_fs_task.current_file.clear();
  g_fs_task.error.clear();
  g_fs_task.ok = true;
  g_fs_task.start_ns = 0;
  pthread_mutex_unlock(&g_fs_task.mu);

  pthread_t wt{};
  if (pthread_create(&wt, nullptr, fs_task_worker, nullptr) != 0) {
    pthread_mutex_lock(&g_fs_task.mu);
    g_fs_task.active = false;
    pthread_mutex_unlock(&g_fs_task.mu);
    http_status = 500;
    err_out = "Failed to start worker";
    return false;
  }
  pthread_detach(wt);
  return true;
}

void fs_task_set_file(const std::string &name) {
  pthread_mutex_lock(&g_fs_task.mu);
  g_fs_task.current_file = name;
  pthread_mutex_unlock(&g_fs_task.mu);
}

void fs_task_add_progress(uint64_t bytes, uint64_t files) {
  pthread_mutex_lock(&g_fs_task.mu);
  g_fs_task.done_bytes += bytes;
  g_fs_task.done_files += files;
  pthread_mutex_unlock(&g_fs_task.mu);
}

void scan_size_recursive(const std::string &path, uint64_t &bytes,
                         uint64_t &files) {
  struct stat st {};
  if (::lstat(path.c_str(), &st) != 0)
    return;
  if (S_ISDIR(st.st_mode)) {
    DIR *d = ::opendir(path.c_str());
    if (!d)
      return;
    struct dirent *de = nullptr;
    while ((de = ::readdir(d)) != nullptr) {
      if (std::strcmp(de->d_name, ".") == 0 ||
          std::strcmp(de->d_name, "..") == 0)
        continue;
      scan_size_recursive((path == "/" ? "/" : path + "/") + de->d_name, bytes,
                          files);
    }
    ::closedir(d);
    return;
  }
  bytes += static_cast<uint64_t>(st.st_size);
  files += 1;
}

bool write_all_fd(int fd, const void *buf, size_t len);

struct PipeRing {
  static constexpr int kSlots = 4;
  int in_fd = -1;
  bool track_task = false;
  std::vector<std::vector<char>> bufs;
  size_t len[kSlots] = {};
  int head = 0;
  int tail = 0;
  int count = 0;
  bool eof = false;
  bool read_err = false;
  pthread_mutex_t mu = PTHREAD_MUTEX_INITIALIZER;
  pthread_cond_t not_full = PTHREAD_COND_INITIALIZER;
  pthread_cond_t not_empty = PTHREAD_COND_INITIALIZER;
};

void *copy_reader_thread(void *arg) {
  auto *r = static_cast<PipeRing *>(arg);
  off_t read_off = 0;
  for (;;) {
    pthread_mutex_lock(&r->mu);
    while (r->count == PipeRing::kSlots && !r->read_err &&
           !(r->track_task && g_fs_task.cancel.load(std::memory_order_acquire))) {
      pthread_cond_wait(&r->not_full, &r->mu);
    }
    if (r->read_err ||
        (r->track_task && g_fs_task.cancel.load(std::memory_order_acquire))) {
      r->eof = true;
      pthread_cond_signal(&r->not_empty);
      pthread_mutex_unlock(&r->mu);
      break;
    }
    const int slot = r->head;
    pthread_mutex_unlock(&r->mu);

    char *dst_buf = r->bufs[static_cast<size_t>(slot)].data();
    size_t got = 0;
    bool hit_eof = false;
    bool err = false;
    while (got < kCopyBufBytes) {
      if (r->track_task && g_fs_task.cancel.load(std::memory_order_acquire)) {
        err = true;
        break;
      }
      const ssize_t n =
          ::read(r->in_fd, dst_buf + got, kCopyBufBytes - got);
      if (n == 0) {
        hit_eof = true;
        break;
      }
      if (n < 0) {
        if (errno == EINTR)
          continue;
        err = true;
        break;
      }
      got += static_cast<size_t>(n);
    }
    if (got > 0) {
      (void)posix_fadvise(r->in_fd, read_off, static_cast<off_t>(got),
                          POSIX_FADV_DONTNEED);
      read_off += static_cast<off_t>(got);
    }

    pthread_mutex_lock(&r->mu);
    if (got > 0) {
      r->len[slot] = got;
      r->head = (r->head + 1) % PipeRing::kSlots;
      r->count++;
    }
    if (err)
      r->read_err = true;
    if (hit_eof || err)
      r->eof = true;
    pthread_cond_signal(&r->not_empty);
    pthread_mutex_unlock(&r->mu);
    if (hit_eof || err)
      break;
  }
  return nullptr;
}

bool copy_file_buf(const std::string &src, const std::string &dst,
                   bool overwrite = true, bool track_task = false) {
  if (!overwrite && path_exists(dst))
    return false;
  const int in_fd = ::open(src.c_str(), O_RDONLY);
  if (in_fd < 0)
    return false;
  struct stat src_st {};
  const off_t src_size = (::fstat(in_fd, &src_st) == 0) ? src_st.st_size : 0;
  (void)posix_fadvise(in_fd, 0, 0, POSIX_FADV_SEQUENTIAL);

  const int out_fd = ::open(dst.c_str(), O_WRONLY | O_CREAT | O_TRUNC, 0666);
  if (out_fd < 0) {
    ::close(in_fd);
    return false;
  }
  if (src_size > 0)
    (void)posix_fallocate(out_fd, 0, src_size);

  if (track_task) {
    const size_t sl = src.find_last_of('/');
    fs_task_set_file(sl == std::string::npos ? src : src.substr(sl + 1));
  }

  bool ok = true;
  if (src_size < static_cast<off_t>(kCopyBufBytes)) {
    std::vector<char> buf(
        src_size > 0 ? static_cast<size_t>(src_size) : 65536);
    for (;;) {
      if (track_task && g_fs_task.cancel.load(std::memory_order_acquire)) {
        ok = false;
        break;
      }
      const ssize_t n = ::read(in_fd, buf.data(), buf.size());
      if (n == 0)
        break;
      if (n < 0) {
        if (errno == EINTR)
          continue;
        ok = false;
        break;
      }
      if (!write_all_fd(out_fd, buf.data(), static_cast<size_t>(n))) {
        ok = false;
        break;
      }
      if (track_task)
        fs_task_add_progress(static_cast<uint64_t>(n), 0);
    }
  } else {
    constexpr off_t kSyncWindowBytes = 256 * 1024 * 1024;
    PipeRing ring;
    ring.in_fd = in_fd;
    ring.track_task = track_task;
    ring.bufs.resize(PipeRing::kSlots);
    for (int i = 0; i < PipeRing::kSlots; ++i)
      ring.bufs[static_cast<size_t>(i)].resize(kCopyBufBytes);

    pthread_t rt{};
    if (pthread_create(&rt, nullptr, copy_reader_thread, &ring) != 0) {
      ::close(out_fd);
      ::close(in_fd);
      (void)::unlink(dst.c_str());
      return false;
    }

    off_t sync_off = 0;
    off_t since_sync = 0;
    for (;;) {
      pthread_mutex_lock(&ring.mu);
      while (ring.count == 0 && !ring.eof)
        pthread_cond_wait(&ring.not_empty, &ring.mu);
      if (ring.count == 0 && ring.eof) {
        if (ring.read_err)
          ok = false;
        pthread_mutex_unlock(&ring.mu);
        break;
      }
      const int slot = ring.tail;
      const size_t n = ring.len[slot];
      pthread_mutex_unlock(&ring.mu);

      if (track_task && g_fs_task.cancel.load(std::memory_order_acquire)) {
        ok = false;
        pthread_mutex_lock(&ring.mu);
        ring.read_err = true;
        pthread_cond_signal(&ring.not_full);
        pthread_mutex_unlock(&ring.mu);
        break;
      }

      if (!write_all_fd(out_fd, ring.bufs[static_cast<size_t>(slot)].data(),
                        n)) {
        ok = false;
        pthread_mutex_lock(&ring.mu);
        ring.read_err = true;
        pthread_cond_signal(&ring.not_full);
        pthread_mutex_unlock(&ring.mu);
        break;
      }

      pthread_mutex_lock(&ring.mu);
      ring.tail = (ring.tail + 1) % PipeRing::kSlots;
      ring.count--;
      pthread_cond_signal(&ring.not_full);
      pthread_mutex_unlock(&ring.mu);

      if (track_task)
        fs_task_add_progress(static_cast<uint64_t>(n), 0);

      since_sync += static_cast<off_t>(n);
      if (since_sync >= kSyncWindowBytes) {
        (void)posix_fadvise(out_fd, sync_off, since_sync, POSIX_FADV_DONTNEED);
        sync_off += since_sync;
        since_sync = 0;
      }
    }
    pthread_join(rt, nullptr);
    if (ok && since_sync > 0) {
      (void)fdatasync(out_fd);
      (void)posix_fadvise(out_fd, sync_off, since_sync, POSIX_FADV_DONTNEED);
    }
  }

  ::close(out_fd);
  ::close(in_fd);
  if (!ok) {
    (void)::unlink(dst.c_str());
  } else if (track_task) {
    fs_task_add_progress(0, 1);
  }
  return ok;
}

bool copy_recursive(const std::string &src, const std::string &dst,
                    bool overwrite = true, bool track_task = false) {
  if (is_same_or_subpath(src, dst))
    return false;
  struct stat st {};
  if (::lstat(src.c_str(), &st) != 0)
    return false;
  if (S_ISDIR(st.st_mode)) {
    (void)::mkdir(dst.c_str(), 0777);
    DIR *d = ::opendir(src.c_str());
    if (!d)
      return false;
    bool ok = true;
    struct dirent *de = nullptr;
    while ((de = ::readdir(d)) != nullptr) {
      if (track_task && g_fs_task.cancel.load(std::memory_order_acquire)) {
        ok = false;
        break;
      }
      if (std::strcmp(de->d_name, ".") == 0 || std::strcmp(de->d_name, "..") == 0)
        continue;
      const std::string sp = (src == "/" ? "/" : src + "/") + de->d_name;
      const std::string dp = (dst == "/" ? "/" : dst + "/") + de->d_name;
      if (!copy_recursive(sp, dp, overwrite, track_task)) {
        ok = false;
        break;
      }
    }
    ::closedir(d);
    return ok;
  }
  return copy_file_buf(src, dst, overwrite, track_task);
}

bool remove_recursive(const std::string &path, bool track_task = false) {
  struct stat st {};
  if (::lstat(path.c_str(), &st) != 0)
    return false;
  if (S_ISDIR(st.st_mode)) {
    DIR *d = ::opendir(path.c_str());
    if (!d)
      return false;
    bool ok = true;
    struct dirent *de = nullptr;
    while ((de = ::readdir(d)) != nullptr) {
      if (track_task && g_fs_task.cancel.load(std::memory_order_acquire)) {
        ok = false;
        break;
      }
      if (std::strcmp(de->d_name, ".") == 0 || std::strcmp(de->d_name, "..") == 0)
        continue;
      if (!remove_recursive((path == "/" ? "/" : path + "/") + de->d_name,
                            track_task)) {
        ok = false;
        break;
      }
    }
    ::closedir(d);
    return ok && (::rmdir(path.c_str()) == 0);
  }
  if (track_task) {
    const size_t sl = path.find_last_of('/');
    fs_task_set_file(sl == std::string::npos ? path : path.substr(sl + 1));
  }
  const bool ok = (::unlink(path.c_str()) == 0);
  if (ok && track_task)
    fs_task_add_progress(static_cast<uint64_t>(st.st_size), 1);
  return ok;
}

bool unzip_archive(const std::string &zip_path_in, const std::string &dest_dir,
                   int &out_files, std::string &err, bool track_task = false);
bool zip_create_archive(const std::string &src, const std::string &dst_zip,
                        std::string &err, bool track_task = false);
bool download_http_pkg(const std::string &url, const std::string &dest_path,
                       std::string &err_out, bool track_task = false);

void *fs_task_worker(void *) {
  pthread_mutex_lock(&g_fs_task.mu);
  const std::string op = g_fs_task.op;
  const bool overwrite = g_fs_task.overwrite;
  const bool auto_install = g_fs_task.auto_install;
  const std::vector<FsTaskItem> items = g_fs_task.items;
  pthread_mutex_unlock(&g_fs_task.mu);

  uint64_t tot_b = 0, tot_f = 0;
  if (op == "copy" || op == "move" || op == "delete" || op == "zip") {
    for (const auto &it : items)
      scan_size_recursive(it.from, tot_b, tot_f);
  }

  pthread_mutex_lock(&g_fs_task.mu);
  g_fs_task.total_bytes = tot_b;
  g_fs_task.total_files = tot_f;
  g_fs_task.start_ns = mono_ns();
  pthread_mutex_unlock(&g_fs_task.mu);

  bool ok = true;
  std::string err;
  for (const auto &it : items) {
    if (g_fs_task.cancel.load(std::memory_order_acquire)) {
      ok = false;
      err = "Cancelled";
      break;
    }
    if (op == "delete") {
      if (!remove_recursive(it.from, true)) {
        ok = false;
        err = "Delete failed: " + it.from;
        break;
      }
    } else if (op == "copy") {
      if (!copy_recursive(it.from, it.to, overwrite, true)) {
        ok = false;
        err = g_fs_task.cancel.load(std::memory_order_acquire)
                  ? "Cancelled"
                  : ("Copy failed: " + it.from);
        break;
      }
    } else if (op == "move") {
      if (!overwrite && path_exists(it.to)) {
        ok = false;
        err = "Destination exists: " + it.to;
        break;
      }
      if (overwrite && path_exists(it.to) && it.from != it.to)
        (void)remove_recursive(it.to, false);
      if (::rename(it.from.c_str(), it.to.c_str()) == 0) {
        uint64_t b = 0, f = 0;
        scan_size_recursive(it.to, b, f);
        fs_task_add_progress(b, f);
      } else if (errno == EXDEV) {
        if (!copy_recursive(it.from, it.to, overwrite, true) ||
            !remove_recursive(it.from, false)) {
          ok = false;
          err = g_fs_task.cancel.load(std::memory_order_acquire)
                    ? "Cancelled"
                    : ("Move failed: " + it.from);
          break;
        }
      } else {
        ok = false;
        err = "Move failed: " + it.from;
        break;
      }
    } else if (op == "unzip") {
      int cnt = 0;
      if (!unzip_archive(it.from, it.to, cnt, err, true)) {
        ok = false;
        break;
      }
    } else if (op == "zip") {
      if (!zip_create_archive(it.from, it.to, err, true)) {
        ok = false;
        break;
      }
    } else if (op == "url_dl") {
      fs_task_set_file(it.to);
      if (!download_http_pkg(it.from, it.to, err, true)) {
        ok = false;
        break;
      }
      fs_task_add_progress(0, 1);
      if (auto_install)
        (void)plugin_ui_bridge::install_pkg(it.to);
    }
  }

  pthread_mutex_lock(&g_fs_task.mu);
  g_fs_task.ok = ok;
  g_fs_task.error = err;
  g_fs_task.active = false;
  pthread_mutex_unlock(&g_fs_task.mu);
  return nullptr;
}

bool write_all_fd(int fd, const void *buf, size_t len) {
  const auto *p = static_cast<const unsigned char *>(buf);
  size_t off = 0;
  while (off < len) {
    const ssize_t n = ::write(fd, p + off, len - off);
    if (n < 0) {
      if (errno == EINTR)
        continue;
      return false;
    }
    if (n == 0)
      return false;
    off += static_cast<size_t>(n);
  }
  return true;
}

bool extract_json_string(std::string_view json, std::string_view key,
                         std::string &out) {
  const std::string pat = "\"" + std::string(key) + "\"";
  const size_t p = json.find(pat);
  if (p == std::string_view::npos)
    return false;
  const size_t colon = json.find(':', p + pat.size());
  if (colon == std::string_view::npos)
    return false;
  const size_t q1 = json.find('"', colon + 1);
  if (q1 == std::string_view::npos)
    return false;
  out.clear();
  for (size_t i = q1 + 1; i < json.size(); ++i) {
    const char c = json[i];
    if (c == '"')
      return true;
    if (c == '\\' && i + 1 < json.size()) {
      const char esc = json[++i];
      if (esc == 'n')
        out.push_back('\n');
      else if (esc == 'r')
        out.push_back('\r');
      else if (esc == 't')
        out.push_back('\t');
      else
        out.push_back(esc);
    } else {
      out.push_back(c);
    }
  }
  return false;
}

bool extract_json_bool(std::string_view json, std::string_view key, bool &out) {
  const std::string pat = "\"" + std::string(key) + "\"";
  const size_t p = json.find(pat);
  if (p == std::string_view::npos)
    return false;
  const size_t colon = json.find(':', p + pat.size());
  if (colon == std::string_view::npos)
    return false;
  const std::string_view rest = json.substr(colon + 1);
  const size_t t = rest.find("true");
  const size_t f = rest.find("false");
  const size_t comma = rest.find_first_of(",}");
  if (t != std::string_view::npos && (comma == std::string_view::npos || t < comma)) {
    out = true;
    return true;
  }
  if (f != std::string_view::npos && (comma == std::string_view::npos || f < comma)) {
    out = false;
    return true;
  }
  return false;
}

bool extract_json_int(std::string_view json, std::string_view key, int &out) {
  const std::string pat = "\"" + std::string(key) + "\"";
  const size_t p = json.find(pat);
  if (p == std::string_view::npos)
    return false;
  const size_t colon = json.find(':', p + pat.size());
  if (colon == std::string_view::npos)
    return false;
  char *end = nullptr;
  const long v = std::strtol(json.data() + colon + 1, &end, 10);
  if (end == json.data() + colon + 1)
    return false;
  out = static_cast<int>(v);
  return true;
}

bool download_http_pkg(const std::string &url, const std::string &dest_path,
                       std::string &err_out, bool track_task) {
  if (url.rfind("http://", 0) != 0) {
    err_out = "Only http:// local network URLs are supported";
    return false;
  }
  const std::string_view rest = std::string_view(url).substr(7);
  const size_t slash = rest.find('/');
  const std::string_view hostport =
      slash == std::string_view::npos ? rest : rest.substr(0, slash);
  const std::string req_path =
      slash == std::string_view::npos ? "/" : std::string(rest.substr(slash));
  const size_t colon = hostport.find(':');
  const std::string host(
      colon == std::string_view::npos ? hostport : hostport.substr(0, colon));
  const std::string port(
      colon == std::string_view::npos ? "80" : hostport.substr(colon + 1));

  struct addrinfo hints {};
  hints.ai_family = AF_INET;
  hints.ai_socktype = SOCK_STREAM;
  struct addrinfo *res = nullptr;
  if (getaddrinfo(host.c_str(), port.c_str(), &hints, &res) != 0 || !res) {
    err_out = "DNS/host lookup failed";
    return false;
  }
  const int s = socket(res->ai_family, res->ai_socktype, res->ai_protocol);
  if (s < 0 || connect(s, res->ai_addr, res->ai_addrlen) != 0) {
    if (s >= 0)
      close(s);
    freeaddrinfo(res);
    err_out = "Connection failed";
    return false;
  }
  freeaddrinfo(res);

  char req[1024];
  const int rn = std::snprintf(
      req, sizeof(req),
      "GET %s HTTP/1.1\r\nHost: %s\r\nConnection: close\r\n\r\n",
      req_path.c_str(), host.c_str());
  if (rn <= 0 || send(s, req, static_cast<size_t>(rn), 0) != rn) {
    close(s);
    err_out = "Send failed";
    return false;
  }

  std::vector<char> buf(kIoBufBytes);
  std::string hdr;
  ssize_t first_n = 0;
  size_t body_start = std::string::npos;
  while (hdr.size() < kMaxHeaderBytes) {
    first_n = recv(s, buf.data(), 4096, 0);
    if (first_n <= 0)
      break;
    hdr.append(buf.data(), static_cast<size_t>(first_n));
    body_start = hdr.find("\r\n\r\n");
    if (body_start != std::string::npos)
      break;
  }
  if (body_start == std::string::npos) {
    close(s);
    err_out = "Invalid HTTP response";
    return false;
  }
  const size_t sp = hdr.find(' ');
  const int http_status =
      sp != std::string::npos ? std::atoi(hdr.c_str() + sp + 1) : 0;
  if (http_status != 200 && http_status != 206) {
    close(s);
    err_out = "HTTP status " + std::to_string(http_status);
    return false;
  }
  const size_t body_off = body_start + 4;
  if (track_task) {
    uint64_t cl = 0;
    const size_t cl_pos = hdr.find("Content-Length:");
    if (cl_pos != std::string::npos)
      cl = std::strtoull(hdr.c_str() + cl_pos + 15, nullptr, 10);
    pthread_mutex_lock(&g_fs_task.mu);
    g_fs_task.total_bytes = cl;
    g_fs_task.total_files = 1;
    pthread_mutex_unlock(&g_fs_task.mu);
  }
  (void)mkdir(kPkgStageDir, 0777);
  const int fd =
      ::open(dest_path.c_str(), O_WRONLY | O_CREAT | O_TRUNC, 0666);
  if (fd < 0) {
    close(s);
    err_out = "Failed to open destination file";
    return false;
  }
  bool ok = true;
  if (hdr.size() > body_off) {
    const size_t init_len = hdr.size() - body_off;
    ok = write_all_fd(fd, hdr.data() + body_off, init_len);
    if (ok && track_task)
      fs_task_add_progress(static_cast<uint64_t>(init_len), 0);
  }
  while (ok) {
    if (track_task && g_fs_task.cancel.load(std::memory_order_acquire)) {
      ok = false;
      err_out = "Cancelled";
      break;
    }
    const ssize_t n = recv(s, buf.data(), buf.size(), 0);
    if (n == 0)
      break;
    if (n < 0) {
      if (errno == EINTR)
        continue;
      ok = false;
      break;
    }
    ok = write_all_fd(fd, buf.data(), static_cast<size_t>(n));
    if (ok && track_task)
      fs_task_add_progress(static_cast<uint64_t>(n), 0);
  }
  close(fd);
  close(s);
  if (!ok) {
    (void)::unlink(dest_path.c_str());
    err_out = "Download write failed";
  }
  return ok;
}

bool is_port_open_local(uint16_t port) {
  const int s = socket(AF_INET, SOCK_STREAM, 0);
  if (s < 0)
    return false;
  int flags = fcntl(s, F_GETFL, 0);
  if (flags >= 0)
    (void)fcntl(s, F_SETFL, flags | O_NONBLOCK);
  struct sockaddr_in addr {};
  addr.sin_family = AF_INET;
  addr.sin_port = htons(port);
  addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
  const int rc = connect(s, reinterpret_cast<struct sockaddr *>(&addr), sizeof(addr));
  bool ok = (rc == 0);
  if (!ok && rc < 0 && errno == EINPROGRESS) {
    struct pollfd pfd {s, POLLOUT, 0};
    if (poll(&pfd, 1, 25) > 0 && (pfd.revents & POLLOUT)) {
      int soerr = 0;
      socklen_t sl = sizeof(soerr);
      if (getsockopt(s, SOL_SOCKET, SO_ERROR, &soerr, &sl) == 0 && soerr == 0)
        ok = true;
    }
  }
  close(s);
  return ok;
}

void handle_info(int fd) {
  struct statvfs sv {};
  uint64_t disk_free = 0;
  uint64_t disk_total = 0;
  if (statvfs("/data", &sv) == 0) {
    disk_free = static_cast<uint64_t>(sv.f_bavail) * sv.f_frsize;
    disk_total = static_cast<uint64_t>(sv.f_blocks) * sv.f_frsize;
  }
  uint64_t user_free = 0, user_total = 0, usb_free = 0, usb_total = 0;
  if (statvfs("/user", &sv) == 0) {
    user_free = static_cast<uint64_t>(sv.f_bavail) * sv.f_frsize;
    user_total = static_cast<uint64_t>(sv.f_blocks) * sv.f_frsize;
  }
  struct stat st_usb {}, st_mnt {};
  if (::stat("/mnt/usb0", &st_usb) == 0 && ::stat("/mnt", &st_mnt) == 0 &&
      st_usb.st_dev != st_mnt.st_dev && statvfs("/mnt/usb0", &sv) == 0) {
    usb_free = static_cast<uint64_t>(sv.f_bavail) * sv.f_frsize;
    usb_total = static_cast<uint64_t>(sv.f_blocks) * sv.f_frsize;
  }
  const onion::Settings cfg = g_settings.snapshot();
  std::string json = "{";
  json += "\"ok\":true,\"version\":\"" + json_escape(ONIONHEN_VERSION) +
          "\",";
  json += "\"fw\":\"PS5\",";
  json += "\"uptimeSec\":" + std::to_string(g_start_time > 0 ? static_cast<long long>(std::time(nullptr) - g_start_time) : 0LL) + ",";
  json += "\"daemonPid\":" + std::to_string(static_cast<long long>(::getpid())) + ",";
  json += "\"diskFree\":" + std::to_string(disk_free) + ",";
  json += "\"diskTotal\":" + std::to_string(disk_total) + ",";
  json += "\"userFree\":" + std::to_string(user_free) + ",";
  json += "\"userTotal\":" + std::to_string(user_total) + ",";
  json += "\"usbFree\":" + std::to_string(usb_free) + ",";
  json += "\"usbTotal\":" + std::to_string(usb_total) + ",";
  json += std::string("\"shelluiConnected\":") +
          (plugin_ui_bridge::is_client_connected() ? "true" : "false") + ",";
  std::string gtid;
  int gappid = 0;
  const bool has_game = get_running_app_tid(gtid, gappid);
  const int gpid = has_game ? get_game_pid() : -1;
  OnionFpsSample fps_s{};
  const bool fps_ok = (onion_fps_read(&fps_s) == 0 && fps_s.valid != 0);
  json += "\"gameTid\":\"" + json_escape(gtid) + "\",";
  json += "\"gamePid\":" + std::to_string(gpid) + ",";
  json += "\"fpsValid\":" + std::string(fps_ok ? "true" : "false") + ",";
  json += "\"fps\":" + std::to_string(fps_ok ? static_cast<int>(fps_s.fps + 0.5f) : 0) + ",";
  int cpu_t = 0, soc_t = 0;
  (void)sceKernelGetCpuTemperature(&cpu_t);
  (void)sceKernelGetSocSensorTemperature(0, &soc_t);
  json += "\"cpuTemp\":" + std::to_string(cpu_t) + ",";
  json += "\"socTemp\":" + std::to_string(soc_t) + ",";
  json += "\"ps4mountActive\":" + std::string(is_port_open_local(8770) ? "true" : "false") + ",";
  json += "\"cfg\":{";
  json += "\"enable_fan_speed\":" +
          std::string(cfg.enable_fan_speed ? "true" : "false") + ",";
  json += "\"fan_threshold\":" + std::to_string(cfg.fan_threshold) + ",";
  json +=
      "\"force_120hz\":" + std::string(cfg.force_120hz ? "true" : "false") + ",";
  json +=
      "\"unlock_hfr_vrr\":" + std::string(cfg.unlock_hfr_vrr ? "true" : "false") + ",";
  json += "\"display_tids\":" +
          std::string(cfg.display_tids ? "true" : "false") + ",";
  json += "\"overlay_enabled\":" +
          std::string(cfg.overlay_enabled ? "true" : "false") + ",";
  json += "\"overlay_offset_x\":" + std::to_string(cfg.overlay_offset_x) + ",";
  json += "\"overlay_offset_y\":" + std::to_string(cfg.overlay_offset_y) + ",";
  json += "\"app_jailbreak_enabled\":" +
          std::string(cfg.app_jailbreak_enabled ? "true" : "false");
  json += "},\"pkgs\":[";

  (void)mkdir(kPkgStageDir, 0777);
  DIR *dir = opendir(kPkgStageDir);
  bool first = true;
  if (dir) {
    struct dirent *de = nullptr;
    while ((de = readdir(dir)) != nullptr) {
      const std::string name = de->d_name;
      if (name.size() < 5 || name == "." || name == "..")
        continue;
      const size_t ext_off = name.size() - 4;
      if (std::tolower(static_cast<unsigned char>(name[ext_off])) != '.' ||
          std::tolower(static_cast<unsigned char>(name[ext_off + 1])) != 'p' ||
          std::tolower(static_cast<unsigned char>(name[ext_off + 2])) != 'k' ||
          std::tolower(static_cast<unsigned char>(name[ext_off + 3])) != 'g')
        continue;
      const std::string full = std::string(kPkgStageDir) + "/" + name;
      struct stat st {};
      if (stat(full.c_str(), &st) != 0 || !S_ISREG(st.st_mode))
        continue;
      if (!first)
        json += ",";
      first = false;
      json += "{\"name\":\"" + json_escape(name) + "\",\"path\":\"" +
              json_escape(full) + "\",\"size\":" +
              std::to_string(static_cast<uint64_t>(st.st_size)) + "}";
    }
    closedir(dir);
  }
  json += "]}";
  send_json(fd, 200, json);
}

// Compact self-contained SHA-256 for verifying large PKGs/files on PS5.
struct Sha256 {
  uint32_t s[8] = {0x6a09e667u, 0xbb67ae85u, 0x3c6ef372u, 0xa54ff53au,
                   0x510e527fu, 0x9b05688cu, 0x1f83d9abu, 0x5be0cd19u};
  uint64_t total = 0;
  uint8_t buf[64] = {};
  size_t len = 0;

  static uint32_t rotr(uint32_t x, uint32_t n) { return (x >> n) | (x << (32 - n)); }

  void block(const uint8_t *p) {
    static constexpr uint32_t K[64] = {
        0x428a2f98u, 0x71374491u, 0xb5c0fbcfu, 0xe9b5dba5u, 0x3956c25bu, 0x59f111f1u, 0x923f82a4u, 0xab1c5ed5u,
        0xd807aa98u, 0x12835b01u, 0x243185beu, 0x550c7dc3u, 0x72be5d74u, 0x80deb1feu, 0x9bdc06a7u, 0xc19bf174u,
        0xe49b69c1u, 0xefbe4786u, 0x0fc19dc6u, 0x240ca1ccu, 0x2de92c6fu, 0x4a7484aau, 0x5cb0a9dcu, 0x76f988dau,
        0x983e5152u, 0xa831c66du, 0xb00327c8u, 0xbf597fc7u, 0xc6e00bf3u, 0xd5a79147u, 0x06ca6351u, 0x14292967u,
        0x27b70a85u, 0x2e1b2138u, 0x4d2c6dfcu, 0x53380d13u, 0x650a7354u, 0x766a0abbu, 0x81c2c92eu, 0x92722c85u,
        0xa2bfe8a1u, 0xa81a664bu, 0xc24b8b70u, 0xc76c51a3u, 0xd192e819u, 0xd6990624u, 0xf40e3585u, 0x106aa070u,
        0x19a4c116u, 0x1e376c08u, 0x2748774cu, 0x34b0bcb5u, 0x391c0cb3u, 0x4ed8aa4au, 0x5b9cca4fu, 0x682e6ff3u,
        0x748f82eeu, 0x78a5636fu, 0x84c87814u, 0x8cc70208u, 0x90befffau, 0xa4506cebu, 0xbef9a3f7u, 0xc67178f2u};
    uint32_t w[64];
    for (int i = 0; i < 16; ++i)
      w[i] = (uint32_t(p[i * 4]) << 24) | (uint32_t(p[i * 4 + 1]) << 16) |
             (uint32_t(p[i * 4 + 2]) << 8) | uint32_t(p[i * 4 + 3]);
    for (int i = 16; i < 64; ++i) {
      const uint32_t s0 = rotr(w[i - 15], 7) ^ rotr(w[i - 15], 18) ^ (w[i - 15] >> 3);
      const uint32_t s1 = rotr(w[i - 2], 17) ^ rotr(w[i - 2], 19) ^ (w[i - 2] >> 10);
      w[i] = w[i - 16] + s0 + w[i - 7] + s1;
    }
    uint32_t a = s[0], b = s[1], c = s[2], d = s[3], e = s[4], f = s[5], g = s[6], h = s[7];
    for (int i = 0; i < 64; ++i) {
      const uint32_t S1 = rotr(e, 6) ^ rotr(e, 11) ^ rotr(e, 25);
      const uint32_t ch = (e & f) ^ ((~e) & g);
      const uint32_t t1 = h + S1 + ch + K[i] + w[i];
      const uint32_t S0 = rotr(a, 2) ^ rotr(a, 13) ^ rotr(a, 22);
      const uint32_t maj = (a & b) ^ (a & c) ^ (b & c);
      const uint32_t t2 = S0 + maj;
      h = g; g = f; f = e; e = d + t1; d = c; c = b; b = a; a = t1 + t2;
    }
    s[0] += a; s[1] += b; s[2] += c; s[3] += d;
    s[4] += e; s[5] += f; s[6] += g; s[7] += h;
  }

  void update(const uint8_t *data, size_t n) {
    total += n;
    while (n > 0) {
      const size_t take = std::min(n, 64 - len);
      std::memcpy(buf + len, data, take);
      len += take;
      data += take;
      n -= take;
      if (len == 64) {
        block(buf);
        len = 0;
      }
    }
  }

  std::string finish() {
    const uint64_t bits = total * 8;
    const uint8_t pad = 0x80;
    update(&pad, 1);
    const uint8_t zero = 0;
    while (len != 56)
      update(&zero, 1);
    uint8_t lbuf[8];
    for (int i = 0; i < 8; ++i)
      lbuf[i] = static_cast<uint8_t>(bits >> ((7 - i) * 8));
    update(lbuf, 8);
    char hex[65];
    for (int i = 0; i < 8; ++i)
      std::snprintf(hex + i * 8, 9, "%08x", s[i]);
    hex[64] = '\0';
    return std::string(hex);
  }
};

bool sha256_file_hex(const std::string &path, std::string &out_hex) {
  const int fd = ::open(path.c_str(), O_RDONLY);
  if (fd < 0)
    return false;
  (void)posix_fadvise(fd, 0, 0, POSIX_FADV_SEQUENTIAL);
  Sha256 ctx;
  std::vector<uint8_t> buf(kCopyBufBytes);
  off_t off = 0;
  for (;;) {
    const ssize_t n = ::read(fd, buf.data(), buf.size());
    if (n == 0)
      break;
    if (n < 0) {
      if (errno == EINTR)
        continue;
      ::close(fd);
      return false;
    }
    ctx.update(buf.data(), static_cast<size_t>(n));
    (void)posix_fadvise(fd, off, static_cast<off_t>(n), POSIX_FADV_DONTNEED);
    off += static_cast<off_t>(n);
  }
  ::close(fd);
  out_hex = ctx.finish();
  return true;
}

void mkdirs_for_parent(const std::string &file_path) {
  for (size_t i = 1; i < file_path.size(); ++i) {
    if (file_path[i] == '/')
      (void)::mkdir(file_path.substr(0, i).c_str(), 0777);
  }
}

bool unzip_archive(const std::string &zip_path_in, const std::string &dest_dir,
                   int &out_files, std::string &err, bool track_task) {
  out_files = 0;
  mz_zip_archive za{};
  if (!mz_zip_reader_init_file(&za, zip_path_in.c_str(), 0)) {
    err = "Cannot open ZIP archive";
    return false;
  }
  (void)::mkdir(dest_dir.c_str(), 0777);
  const mz_uint num = mz_zip_reader_get_num_files(&za);
  if (track_task) {
    uint64_t tot_b = 0;
    for (mz_uint i = 0; i < num; ++i) {
      mz_zip_archive_file_stat st{};
      if (mz_zip_reader_file_stat(&za, i, &st) && !mz_zip_reader_is_file_a_directory(&za, i))
        tot_b += st.m_uncomp_size;
    }
    pthread_mutex_lock(&g_fs_task.mu);
    g_fs_task.total_bytes = tot_b;
    g_fs_task.total_files = num;
    pthread_mutex_unlock(&g_fs_task.mu);
  }
  bool ok = true;
  for (mz_uint i = 0; i < num; ++i) {
    if (track_task && g_fs_task.cancel.load(std::memory_order_acquire)) {
      err = "Cancelled";
      ok = false;
      break;
    }
    mz_zip_archive_file_stat st{};
    if (!mz_zip_reader_file_stat(&za, i, &st))
      continue;
    std::string rel = st.m_filename;
    while (!rel.empty() && rel.front() == '/')
      rel.erase(rel.begin());
    if (rel.empty() || rel.find("..") != std::string::npos)
      continue;
    const std::string full =
        (dest_dir == "/" ? "/" : dest_dir + "/") + rel;
    if (mz_zip_reader_is_file_a_directory(&za, i)) {
      mkdirs_for_parent(full + "/x");
      (void)::mkdir(full.c_str(), 0777);
      if (track_task)
        fs_task_add_progress(0, 1);
      continue;
    }
    if (track_task)
      fs_task_set_file(rel);
    mkdirs_for_parent(full);
    if (!mz_zip_reader_extract_to_file(&za, i, full.c_str(), 0)) {
      err = "Extract failed: " + rel;
      ok = false;
      break;
    }
    if (track_task)
      fs_task_add_progress(st.m_uncomp_size, 1);
    out_files++;
  }
  mz_zip_reader_end(&za);
  return ok;
}

bool zip_add_recursive(mz_zip_archive &za, const std::string &src,
                       const std::string &rel_base, bool track_task) {
  if (track_task && g_fs_task.cancel.load(std::memory_order_acquire))
    return false;
  struct stat st {};
  if (::lstat(src.c_str(), &st) != 0)
    return false;
  if (S_ISDIR(st.st_mode)) {
    DIR *d = ::opendir(src.c_str());
    if (!d)
      return false;
    bool ok = true;
    struct dirent *de = nullptr;
    while ((de = ::readdir(d)) != nullptr) {
      if (std::strcmp(de->d_name, ".") == 0 || std::strcmp(de->d_name, "..") == 0)
        continue;
      const std::string sp = (src == "/" ? "/" : src + "/") + de->d_name;
      const std::string rp = rel_base.empty() ? de->d_name : (rel_base + "/" + de->d_name);
      if (!zip_add_recursive(za, sp, rp, track_task)) {
        ok = false;
        break;
      }
    }
    ::closedir(d);
    return ok;
  }
  if (track_task)
    fs_task_set_file(rel_base);
  const bool ok = mz_zip_writer_add_file(&za, rel_base.c_str(), src.c_str(), nullptr, 0,
                                         MZ_DEFAULT_COMPRESSION) != 0;
  if (ok && track_task)
    fs_task_add_progress(static_cast<uint64_t>(st.st_size), 1);
  return ok;
}

bool zip_create_archive(const std::string &src, const std::string &dst_zip,
                        std::string &err, bool track_task) {
  mz_zip_archive za{};
  if (!mz_zip_writer_init_file(&za, dst_zip.c_str(), 0)) {
    err = "Cannot create ZIP file";
    return false;
  }
  const size_t sl = src.find_last_of('/');
  const std::string base = sl == std::string::npos ? src : src.substr(sl + 1);
  const bool ok = zip_add_recursive(za, src, base, track_task) &&
                  mz_zip_writer_finalize_archive(&za);
  mz_zip_writer_end(&za);
  if (!ok) {
    (void)::unlink(dst_zip.c_str());
    err = (track_task && g_fs_task.cancel.load(std::memory_order_acquire))
              ? "Cancelled"
              : "ZIP compression failed";
  }
  return ok;
}

void handle_fs_list(int fd, std::string dir_path) {
  if (dir_path.empty())
    dir_path = "/data";
  while (dir_path.size() > 1 && dir_path.back() == '/')
    dir_path.pop_back();
  if (!is_safe_abs_path(dir_path)) {
    send_json(fd, 400, "{\"ok\":false,\"message\":\"Invalid path\"}");
    return;
  }

  DIR *d = ::opendir(dir_path.c_str());
  if (!d) {
    send_json(fd, 404, "{\"ok\":false,\"message\":\"Cannot open directory\"}");
    return;
  }

  struct FsItem {
    std::string name;
    bool is_dir;
    uint64_t size;
  };
  std::vector<FsItem> items;
  struct dirent *de = nullptr;
  while ((de = ::readdir(d)) != nullptr) {
    if (std::strcmp(de->d_name, ".") == 0 || std::strcmp(de->d_name, "..") == 0)
      continue;
    const std::string full =
        (dir_path == "/" ? "/" : dir_path + "/") + de->d_name;
    struct stat st {};
    bool is_dir = (de->d_type == DT_DIR);
    uint64_t sz = 0;
    if (::stat(full.c_str(), &st) == 0) {
      is_dir = S_ISDIR(st.st_mode);
      sz = is_dir ? 0 : static_cast<uint64_t>(st.st_size);
    }
    items.push_back({de->d_name, is_dir, sz});
  }
  ::closedir(d);

  std::sort(items.begin(), items.end(), [](const FsItem &a, const FsItem &b) {
    if (a.is_dir != b.is_dir)
      return a.is_dir > b.is_dir;
    return a.name < b.name;
  });

  uint64_t cur_free = 0, cur_total = 0;
  get_fs_space(dir_path, cur_free, cur_total);

  struct RootMeta {
    std::string path;
    std::string label;
    uint64_t free_b;
    uint64_t total_b;
  };
  std::vector<RootMeta> rmetas;
  struct stat st_mnt {};
  const bool has_mnt = (::stat("/mnt", &st_mnt) == 0);
  auto add_root = [&](const std::string &rp, const std::string &lbl) {
    struct stat st {};
    if (::stat(rp.c_str(), &st) == 0 && S_ISDIR(st.st_mode)) {
      if (rp.rfind("/mnt/", 0) == 0 && has_mnt && st.st_dev == st_mnt.st_dev)
        return;
      uint64_t fb = 0, tb = 0;
      get_fs_space(rp, fb, tb);
      rmetas.push_back({rp, lbl, fb, tb});
    }
  };
  add_root("/", "/");
  add_root("/data", "/data");
  add_root("/data/OnionHEN", "OnionHEN");
  add_root("/user", "/user");
  for (int i = 0; i <= 7; ++i)
    add_root("/mnt/usb" + std::to_string(i), "USB" + std::to_string(i));
  for (int i = 0; i <= 3; ++i)
    add_root("/mnt/ext" + std::to_string(i), "EXT" + std::to_string(i));

  std::string json = "{\"ok\":true,\"path\":\"" + json_escape(dir_path) +
                     "\",\"free_bytes\":" + std::to_string(cur_free) +
                     ",\"total_bytes\":" + std::to_string(cur_total) +
                     ",\"roots\":[";
  for (size_t i = 0; i < rmetas.size(); ++i) {
    if (i > 0)
      json += ",";
    json += "\"" + json_escape(rmetas[i].path) + "\"";
  }
  json += "],\"root_info\":[";
  for (size_t i = 0; i < rmetas.size(); ++i) {
    if (i > 0)
      json += ",";
    json += "{\"path\":\"" + json_escape(rmetas[i].path) +
            "\",\"label\":\"" + json_escape(rmetas[i].label) +
            "\",\"free_bytes\":" + std::to_string(rmetas[i].free_b) +
            ",\"total_bytes\":" + std::to_string(rmetas[i].total_b) + "}";
  }
  json += "],\"entries\":[";
  for (size_t i = 0; i < items.size(); ++i) {
    if (i > 0)
      json += ",";
    json += "{\"name\":\"" + json_escape(items[i].name) + "\",\"dir\":" +
            (items[i].is_dir ? "true" : "false") +
            ",\"size\":" + std::to_string(items[i].size) + "}";
  }
  json += "]}";
  send_json(fd, 200, json);
}

const char *guess_mime(const std::string &p) {
  auto ends = [&](const char *ext) {
    const size_t el = std::strlen(ext);
    if (p.size() < el)
      return false;
    for (size_t i = 0; i < el; ++i) {
      if (std::tolower(static_cast<unsigned char>(p[p.size() - el + i])) != ext[i])
        return false;
    }
    return true;
  };
  if (ends(".png")) return "image/png";
  if (ends(".jpg") || ends(".jpeg")) return "image/jpeg";
  if (ends(".webp")) return "image/webp";
  if (ends(".gif")) return "image/gif";
  if (ends(".bmp")) return "image/bmp";
  if (ends(".svg")) return "image/svg+xml";
  if (ends(".ico")) return "image/x-icon";
  if (ends(".avif")) return "image/avif";
  if (ends(".mp4") || ends(".m4v")) return "video/mp4";
  if (ends(".webm")) return "video/webm";
  if (ends(".mkv")) return "video/x-matroska";
  if (ends(".mov")) return "video/quicktime";
  if (ends(".avi")) return "video/x-msvideo";
  if (ends(".ogv")) return "video/ogg";
  if (ends(".mp3")) return "audio/mpeg";
  if (ends(".wav")) return "audio/wav";
  if (ends(".ogg") || ends(".opus")) return "audio/ogg";
  if (ends(".flac")) return "audio/flac";
  if (ends(".m4a") || ends(".aac")) return "audio/mp4";
  if (ends(".pdf")) return "application/pdf";
  if (ends(".html") || ends(".htm")) return "text/html; charset=utf-8";
  if (ends(".json")) return "application/json; charset=utf-8";
  if (ends(".xml")) return "application/xml; charset=utf-8";
  if (ends(".txt") || ends(".log") || ends(".ini") || ends(".cfg") ||
      ends(".conf") || ends(".sh") || ends(".md") || ends(".yml") ||
      ends(".yaml") || ends(".csv"))
    return "text/plain; charset=utf-8";
  return "application/octet-stream";
}

void handle_fs_download(int fd, const std::string &file_path, bool inline_view = false,
                        const std::string &range_hdr = "") {
  if (!is_safe_abs_path(file_path)) {
    send_json(fd, 400, "{\"ok\":false,\"message\":\"Invalid path\"}");
    return;
  }
  struct stat st {};
  if (::stat(file_path.c_str(), &st) != 0 || !S_ISREG(st.st_mode)) {
    send_json(fd, 404, "{\"ok\":false,\"message\":\"File not found\"}");
    return;
  }
  const uint64_t total_sz = static_cast<uint64_t>(st.st_size);
  uint64_t r_start = 0;
  uint64_t r_end = total_sz > 0 ? (total_sz - 1) : 0;
  bool is_range = false;
  if (total_sz > 0 && range_hdr.rfind("bytes=", 0) == 0) {
    const std::string spec = range_hdr.substr(6);
    const size_t dash = spec.find('-');
    if (dash != std::string::npos) {
      const std::string s1 = spec.substr(0, dash);
      const std::string s2 = spec.substr(dash + 1);
      if (!s1.empty()) {
        r_start = std::strtoull(s1.c_str(), nullptr, 10);
        r_end = s2.empty() ? (total_sz - 1) : std::strtoull(s2.c_str(), nullptr, 10);
      } else if (!s2.empty()) {
        const uint64_t suf = std::strtoull(s2.c_str(), nullptr, 10);
        r_start = suf >= total_sz ? 0 : (total_sz - suf);
        r_end = total_sz - 1;
      }
      if (r_start <= r_end && r_end < total_sz)
        is_range = true;
    }
  }
  const int in_fd = ::open(file_path.c_str(), O_RDONLY);
  if (in_fd < 0) {
    send_json(fd, 500, "{\"ok\":false,\"message\":\"Failed to open file\"}");
    return;
  }
  if (is_range && r_start > 0 && ::lseek(in_fd, static_cast<off_t>(r_start), SEEK_SET) < 0) {
    ::close(in_fd);
    send_json(fd, 500, "{\"ok\":false,\"message\":\"Seek failed\"}");
    return;
  }
  const uint64_t send_len = total_sz == 0 ? 0 : (is_range ? (r_end - r_start + 1) : total_sz);
  const size_t sl = file_path.find_last_of('/');
  const std::string fname =
      sl == std::string::npos ? file_path : file_path.substr(sl + 1);
  char hdr[640];
  int hn = 0;
  if (is_range) {
    hn = std::snprintf(
        hdr, sizeof(hdr),
        "HTTP/1.1 206 Partial Content\r\nContent-Type: %s\r\n"
        "Accept-Ranges: bytes\r\nContent-Range: bytes %llu-%llu/%llu\r\n"
        "Content-Length: %llu\r\nCache-Control: max-age=60\r\n"
        "Connection: close\r\nAccess-Control-Allow-Origin: *\r\n\r\n",
        guess_mime(file_path), static_cast<unsigned long long>(r_start),
        static_cast<unsigned long long>(r_end), static_cast<unsigned long long>(total_sz),
        static_cast<unsigned long long>(send_len));
  } else if (inline_view) {
    hn = std::snprintf(
        hdr, sizeof(hdr),
        "HTTP/1.1 200 OK\r\nContent-Type: %s\r\nAccept-Ranges: bytes\r\n"
        "Content-Length: %llu\r\nCache-Control: max-age=60\r\n"
        "Connection: close\r\nAccess-Control-Allow-Origin: *\r\n\r\n",
        guess_mime(file_path), static_cast<unsigned long long>(send_len));
  } else {
    hn = std::snprintf(
        hdr, sizeof(hdr),
        "HTTP/1.1 200 OK\r\nContent-Type: application/octet-stream\r\nAccept-Ranges: bytes\r\n"
        "Content-Length: %llu\r\nContent-Disposition: attachment; filename=\"%s\"\r\n"
        "Connection: close\r\nAccess-Control-Allow-Origin: *\r\n\r\n",
        static_cast<unsigned long long>(send_len), fname.c_str());
  }
  if (hn > 0 && !write_all_fd(fd, hdr, static_cast<size_t>(hn))) {
    ::close(in_fd);
    return;
  }

  std::vector<char> buf(kIoBufBytes);
  uint64_t rem = send_len;
  while (rem > 0) {
    const size_t want = rem > buf.size() ? buf.size() : static_cast<size_t>(rem);
    const ssize_t n = ::read(in_fd, buf.data(), want);
    if (n <= 0)
      break;
    size_t off = 0;
    while (off < static_cast<size_t>(n)) {
      const ssize_t w = send(fd, buf.data() + off, static_cast<size_t>(n) - off, 0);
      if (w <= 0) {
        ::close(in_fd);
        return;
      }
      off += static_cast<size_t>(w);
    }
    rem -= static_cast<uint64_t>(n);
  }
  ::close(in_fd);
}

inline uint32_t read_be32(const uint8_t *p) {
  return (static_cast<uint32_t>(p[0]) << 24) |
         (static_cast<uint32_t>(p[1]) << 16) |
         (static_cast<uint32_t>(p[2]) << 8) |
         static_cast<uint32_t>(p[3]);
}

inline uint16_t read_le16(const uint8_t *p) {
  return static_cast<uint16_t>(p[0]) | (static_cast<uint16_t>(p[1]) << 8);
}

inline uint32_t read_le32(const uint8_t *p) {
  return static_cast<uint32_t>(p[0]) |
         (static_cast<uint32_t>(p[1]) << 8) |
         (static_cast<uint32_t>(p[2]) << 16) |
         (static_cast<uint32_t>(p[3]) << 24);
}

bool read_at(int fd, uint64_t offset, void *buf, size_t len) {
  if (::lseek(fd, static_cast<off_t>(offset), SEEK_SET) < 0)
    return false;
  size_t got = 0;
  auto *dst = static_cast<uint8_t *>(buf);
  while (got < len) {
    const ssize_t n = ::read(fd, dst + got, len - got);
    if (n <= 0)
      return false;
    got += static_cast<size_t>(n);
  }
  return true;
}

struct SfoFields {
  std::string title;
  std::string title_id;
  std::string category;
  std::string version;
};

void parse_sfo_bytes(const uint8_t *sfo, size_t sfo_sz, SfoFields &out) {
  if (!sfo || sfo_sz < 20u || read_le32(sfo) != 0x46535000u)
    return;
  const uint32_t key_tbl = read_le32(sfo + 8);
  const uint32_t data_tbl = read_le32(sfo + 12);
  const uint32_t cnt = read_le32(sfo + 16);
  std::string app_ver;
  std::string pkg_ver;
  for (uint32_t i = 0; i < cnt; ++i) {
    const size_t idx_off = 20u + static_cast<size_t>(i) * 16u;
    if (idx_off + 16u > sfo_sz)
      break;
    const uint16_t k_off = read_le16(sfo + idx_off);
    const uint16_t fmt = read_le16(sfo + idx_off + 2);
    const uint32_t d_len = read_le32(sfo + idx_off + 4);
    const uint32_t d_off = read_le32(sfo + idx_off + 12);
    const size_t k_abs = static_cast<size_t>(key_tbl) + k_off;
    const size_t d_abs = static_cast<size_t>(data_tbl) + d_off;
    if (k_abs >= sfo_sz || d_abs >= sfo_sz)
      continue;
    size_t k_end = k_abs;
    while (k_end < sfo_sz && sfo[k_end] != 0)
      ++k_end;
    const std::string key(reinterpret_cast<const char *>(sfo + k_abs), k_end - k_abs);
    if (fmt == 0x0204u && d_abs + d_len <= sfo_sz) {
      size_t v_len = d_len;
      while (v_len > 0 && sfo[d_abs + v_len - 1] == 0)
        --v_len;
      const std::string val(reinterpret_cast<const char *>(sfo + d_abs), v_len);
      if (key == "TITLE")
        out.title = val;
      else if (key == "TITLE_ID" && !val.empty())
        out.title_id = val;
      else if (key == "CATEGORY")
        out.category = val;
      else if (key == "APP_VER")
        app_ver = val;
      else if (key == "VERSION")
        pkg_ver = val;
    }
  }
  out.version = !app_ver.empty() ? app_ver : pkg_ver;
}

const char *pkg_entry_name(uint32_t id) {
  switch (id) {
    case 0x1000u: return "param.sfo";
    case 0x1001u: return "playgo-chunk.dat";
    case 0x1002u: return "playgo-chunk.sha";
    case 0x1003u: return "playgo-manifest.xml";
    case 0x1004u: return "pronunciation.xml";
    case 0x1005u: return "pronunciation.sig";
    case 0x1006u: return "pic1.png";
    case 0x1007u: return "pubtoolinfo.dat";
    case 0x1008u: return "app_playgo-chunk.dat";
    case 0x1200u: return "icon0.png";
    case 0x1220u: return "pic0.png";
    case 0x1240u: return "pic1.png";
    case 0x1260u: return "snd0.at9";
    case 0x1280u: return "changeinfo.xml";
    default: return nullptr;
  }
}

struct PkgEntryInfo {
  uint32_t id = 0;
  std::string name;
  uint32_t offset = 0;
  uint32_t size = 0;
};

struct PkgMeta {
  bool valid = false;
  uint64_t file_size = 0;
  std::string content_id;
  std::string title_id;
  std::string title;
  std::string category;
  std::string version;
  bool has_sfo = false;
  uint32_t sfo_off = 0;
  uint32_t sfo_size = 0;
  bool has_icon = false;
  uint32_t icon_off = 0;
  uint32_t icon_size = 0;
  std::vector<PkgEntryInfo> entries;
};

PkgMeta inspect_pkg_file(const std::string &file_path) {
  PkgMeta meta;
  struct stat st {};
  if (::stat(file_path.c_str(), &st) != 0 || !S_ISREG(st.st_mode))
    return meta;
  meta.file_size = static_cast<uint64_t>(st.st_size);
  if (meta.file_size < 0x80)
    return meta;

  const int in_fd = ::open(file_path.c_str(), O_RDONLY);
  if (in_fd < 0)
    return meta;

  uint8_t hdr[0x80] = {};
  if (!read_at(in_fd, 0, hdr, sizeof(hdr)) || read_be32(hdr) != 0x7F434E54u) {
    ::close(in_fd);
    return meta;
  }
  meta.valid = true;

  const char *cid_ptr = reinterpret_cast<const char *>(hdr + 0x40);
  size_t cid_len = 0;
  while (cid_len < 36 && cid_ptr[cid_len] != '\0')
    ++cid_len;
  meta.content_id.assign(cid_ptr, cid_len);

  const char *tid_ptr = reinterpret_cast<const char *>(hdr + 0x47);
  size_t tid_len = 0;
  while (tid_len < 9 && tid_ptr[tid_len] != '\0')
    ++tid_len;
  meta.title_id.assign(tid_ptr, tid_len);

  const uint32_t entry_count = read_be32(hdr + 0x10);
  const uint32_t table_off = read_be32(hdr + 0x18);
  const uint32_t max_entries = entry_count > 4096u ? 4096u : entry_count;
  if (static_cast<uint64_t>(table_off) + static_cast<uint64_t>(max_entries) * 32ULL <= meta.file_size) {
    std::vector<uint8_t> table(static_cast<size_t>(max_entries) * 32u);
    if (read_at(in_fd, table_off, table.data(), table.size())) {
      for (uint32_t i = 0; i < max_entries; ++i) {
        const uint8_t *e = table.data() + static_cast<size_t>(i) * 32u;
        const uint32_t id = read_be32(e);
        const uint32_t off = read_be32(e + 16);
        const uint32_t sz = read_be32(e + 20);
        if (id == 0x1000u && sz > 0 && static_cast<uint64_t>(off) + sz <= meta.file_size) {
          meta.has_sfo = true;
          meta.sfo_off = off;
          meta.sfo_size = sz;
        } else if (id == 0x1200u && sz > 0 && static_cast<uint64_t>(off) + sz <= meta.file_size) {
          meta.has_icon = true;
          meta.icon_off = off;
          meta.icon_size = sz;
        }
        const char *ename = pkg_entry_name(id);
        if (ename && sz > 0 && static_cast<uint64_t>(off) + sz <= meta.file_size &&
            meta.entries.size() < 32u) {
          meta.entries.push_back({id, ename, off, sz});
        }
      }
    }
  }

  if (meta.has_sfo && meta.sfo_size >= 20u && meta.sfo_size <= 262144u) {
    std::vector<uint8_t> sfo(meta.sfo_size);
    if (read_at(in_fd, meta.sfo_off, sfo.data(), sfo.size())) {
      SfoFields sf{};
      parse_sfo_bytes(sfo.data(), sfo.size(), sf);
      meta.title = sf.title;
      if (!sf.title_id.empty()) meta.title_id = sf.title_id;
      meta.category = sf.category;
      meta.version = sf.version;
    }
  }

  ::close(in_fd);
  return meta;
}

void stream_pkg_range(int fd, const std::string &file_path, uint32_t offset,
                      uint32_t size, const char *ctype,
                      const std::string &attach_name) {
  const int in_fd = ::open(file_path.c_str(), O_RDONLY);
  if (in_fd < 0) {
    send_response(fd, 500, "Internal Server Error", "text/plain", "Open failed", 11);
    return;
  }
  if (::lseek(in_fd, static_cast<off_t>(offset), SEEK_SET) < 0) {
    ::close(in_fd);
    send_response(fd, 500, "Internal Server Error", "text/plain", "Seek failed", 11);
    return;
  }
  char hdr[512];
  const int hn = attach_name.empty()
      ? std::snprintf(
            hdr, sizeof(hdr),
            "HTTP/1.1 200 OK\r\nContent-Type: %s\r\n"
            "Content-Length: %u\r\nCache-Control: public, max-age=300\r\n"
            "Connection: close\r\nAccess-Control-Allow-Origin: *\r\n\r\n",
            ctype, size)
      : std::snprintf(
            hdr, sizeof(hdr),
            "HTTP/1.1 200 OK\r\nContent-Type: %s\r\n"
            "Content-Length: %u\r\nContent-Disposition: attachment; filename=\"%s\"\r\n"
            "Connection: close\r\nAccess-Control-Allow-Origin: *\r\n\r\n",
            ctype, size, attach_name.c_str());
  if (hn <= 0 || !write_all_fd(fd, hdr, static_cast<size_t>(hn))) {
    ::close(in_fd);
    return;
  }
  std::vector<uint8_t> buf(65536);
  uint32_t rem = size;
  while (rem > 0) {
    const size_t to_read = rem > buf.size() ? buf.size() : static_cast<size_t>(rem);
    const ssize_t n = ::read(in_fd, buf.data(), to_read);
    if (n <= 0)
      break;
    size_t off = 0;
    while (off < static_cast<size_t>(n)) {
      const ssize_t w = send(fd, buf.data() + off, static_cast<size_t>(n) - off, 0);
      if (w <= 0) {
        ::close(in_fd);
        return;
      }
      off += static_cast<size_t>(w);
    }
    rem -= static_cast<uint32_t>(n);
  }
  ::close(in_fd);
}

void handle_pkg_preview(int fd, const std::string &file_path) {
  if (!is_safe_abs_path(file_path)) {
    send_json(fd, 400, "{\"ok\":false,\"message\":\"Invalid path\"}");
    return;
  }
  const PkgMeta m = inspect_pkg_file(file_path);
  if (!m.valid) {
    send_json(fd, 400, "{\"ok\":false,\"message\":\"Not a valid PS4 PKG\"}");
    return;
  }
  std::string json = "{\"ok\":true";
  json += ",\"title\":\"" + json_escape(m.title) + "\"";
  json += ",\"title_id\":\"" + json_escape(m.title_id) + "\"";
  json += ",\"content_id\":\"" + json_escape(m.content_id) + "\"";
  json += ",\"category\":\"" + json_escape(m.category) + "\"";
  json += ",\"version\":\"" + json_escape(m.version) + "\"";
  json += ",\"size\":" + std::to_string(m.file_size);
  json += ",\"has_icon\":" + std::string(m.has_icon ? "true" : "false");
  json += ",\"entries\":[";
  for (size_t i = 0; i < m.entries.size(); ++i) {
    if (i > 0) json += ",";
    json += "{\"id\":" + std::to_string(m.entries[i].id) +
            ",\"name\":\"" + json_escape(m.entries[i].name) +
            "\",\"size\":" + std::to_string(m.entries[i].size) + "}";
  }
  json += "]}";
  send_json(fd, 200, json);
}

void handle_pkg_icon(int fd, const std::string &file_path) {
  if (!is_safe_abs_path(file_path)) {
    send_response(fd, 400, "Bad Request", "text/plain", "Invalid path", 12);
    return;
  }
  const PkgMeta m = inspect_pkg_file(file_path);
  if (!m.valid || !m.has_icon || m.icon_size > 16u * 1024u * 1024u) {
    send_response(fd, 404, "Not Found", "text/plain", "No icon", 7);
    return;
  }
  stream_pkg_range(fd, file_path, m.icon_off, m.icon_size, "image/png", "");
}

void handle_pkg_entry(int fd, const std::string &file_path, const std::string &id_str) {
  if (!is_safe_abs_path(file_path) || id_str.empty()) {
    send_response(fd, 400, "Bad Request", "text/plain", "Invalid request", 15);
    return;
  }
  const uint32_t req_id = static_cast<uint32_t>(std::strtoul(id_str.c_str(), nullptr, 0));
  const PkgMeta m = inspect_pkg_file(file_path);
  if (!m.valid) {
    send_response(fd, 404, "Not Found", "text/plain", "Invalid PKG", 11);
    return;
  }
  for (const auto &e : m.entries) {
    if (e.id == req_id && e.size <= 32u * 1024u * 1024u) {
      stream_pkg_range(fd, file_path, e.offset, e.size, guess_mime(e.name), e.name);
      return;
    }
  }
  send_response(fd, 404, "Not Found", "text/plain", "Entry not found", 15);
}

void handle_fs_read(int fd, const std::string &file_path) {
  if (!is_safe_abs_path(file_path)) {
    send_json(fd, 400, "{\"ok\":false,\"message\":\"Invalid path\"}");
    return;
  }
  struct stat st {};
  if (::stat(file_path.c_str(), &st) != 0 || !S_ISREG(st.st_mode)) {
    send_json(fd, 404, "{\"ok\":false,\"message\":\"File not found\"}");
    return;
  }
  if (static_cast<size_t>(st.st_size) > kMaxTextEditBytes) {
    send_json(fd, 400, "{\"ok\":false,\"message\":\"File too large for text editor (max 512 KB)\"}");
    return;
  }
  const int in_fd = ::open(file_path.c_str(), O_RDONLY);
  if (in_fd < 0) {
    send_json(fd, 500, "{\"ok\":false,\"message\":\"Cannot open file\"}");
    return;
  }
  std::string content(static_cast<size_t>(st.st_size), '\0');
  size_t off = 0;
  while (off < content.size()) {
    const ssize_t n = ::read(in_fd, content.data() + off, content.size() - off);
    if (n <= 0)
      break;
    off += static_cast<size_t>(n);
  }
  content.resize(off);
  ::close(in_fd);
  send_json(fd, 200, "{\"ok\":true,\"content\":\"" + json_escape(content) + "\"}");
}

bool stream_upload_to_file(int fd, const std::string &req, size_t body_off,
                           uint64_t content_len, const std::string &dest) {
  const int out_fd = ::open(dest.c_str(), O_WRONLY | O_CREAT | O_TRUNC, 0666);
  if (out_fd < 0)
    return false;
  uint64_t written = 0;
  bool ok = true;
  if (req.size() > body_off) {
    const size_t avail = req.size() - body_off;
    const size_t take = content_len > 0 ? std::min<uint64_t>(avail, content_len) : avail;
    ok = write_all_fd(out_fd, req.data() + body_off, take);
    written += take;
  }
  std::vector<char> io_buf(kIoBufBytes);
  while (ok && (content_len == 0 || written < content_len)) {
    const size_t want = content_len > 0
                            ? static_cast<size_t>(std::min<uint64_t>(io_buf.size(), content_len - written))
                            : io_buf.size();
    const ssize_t n = recv(fd, io_buf.data(), want, 0);
    if (n == 0)
      break;
    if (n < 0) {
      if (errno == EINTR)
        continue;
      ok = false;
      break;
    }
    ok = write_all_fd(out_fd, io_buf.data(), static_cast<size_t>(n));
    written += static_cast<size_t>(n);
  }
  ::close(out_fd);
  if (!ok || (content_len > 0 && written < content_len)) {
    (void)::unlink(dest.c_str());
    return false;
  }
  return true;
}

bool proxy_local_http(uint16_t port, const std::string &method,
                      const std::string &path_and_query,
                      const std::string &req_body, int &out_status,
                      std::string &out_body) {
  out_status = 502;
  out_body.clear();
  const int s = ::socket(AF_INET, SOCK_STREAM, 0);
  if (s < 0)
    return false;
  struct timeval tv {2, 0};
  (void)::setsockopt(s, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));
  (void)::setsockopt(s, SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof(tv));
  struct sockaddr_in sin {};
  sin.sin_family = AF_INET;
  sin.sin_port = htons(port);
  sin.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
  if (::connect(s, reinterpret_cast<struct sockaddr *>(&sin), sizeof(sin)) != 0) {
    ::close(s);
    return false;
  }
  std::string req = method + " " + path_and_query + " HTTP/1.0\r\n"
                    "Host: 127.0.0.1\r\nConnection: close\r\n";
  if (!req_body.empty()) {
    req += "Content-Type: application/json\r\nContent-Length: " +
           std::to_string(req_body.size()) + "\r\n";
  }
  req += "\r\n" + req_body;
  size_t off = 0;
  while (off < req.size()) {
    const ssize_t w = ::send(s, req.data() + off, req.size() - off, 0);
    if (w <= 0) {
      ::close(s);
      return false;
    }
    off += static_cast<size_t>(w);
  }
  std::string raw;
  char buf[4096];
  while (raw.size() < 2u * 1024u * 1024u) {
    const ssize_t n = ::recv(s, buf, sizeof(buf), 0);
    if (n <= 0)
      break;
    raw.append(buf, static_cast<size_t>(n));
  }
  ::close(s);
  const size_t sep = raw.find("\r\n\r\n");
  if (sep == std::string::npos)
    return false;
  out_status = 200;
  const size_t sp = raw.find(' ');
  if (sp != std::string::npos && sp + 1 < sep) {
    out_status = std::atoi(raw.c_str() + sp + 1);
    if (out_status <= 0)
      out_status = 200;
  }
  out_body = raw.substr(sep + 4);
  return true;
}

void handle_system_diag_zip(int fd) {
  static std::atomic<uint64_t> g_diag_seq{0};
  (void)::mkdir("/data/OnionHEN/tmp", 0777);
  const std::string zip_path = "/data/OnionHEN/tmp/onionhen_diag_" +
                               std::to_string(g_diag_seq.fetch_add(1, std::memory_order_relaxed)) + ".zip";
  (void)::unlink(zip_path.c_str());

  mz_zip_archive za{};
  if (!mz_zip_writer_init_file(&za, zip_path.c_str(), 0)) {
    send_json(fd, 500, "{\"ok\":false,\"message\":\"Cannot init diag zip\"}");
    return;
  }

  int cpu_t = 0, soc_t = 0;
  (void)sceKernelGetCpuTemperature(&cpu_t);
  (void)sceKernelGetSocSensorTemperature(0, &soc_t);
  struct statvfs sv_data {}, sv_user {}, sv_usb {};
  const uint64_t df = (::statvfs("/data", &sv_data) == 0) ? static_cast<uint64_t>(sv_data.f_bavail) * sv_data.f_frsize : 0;
  const uint64_t uf = (::statvfs("/user", &sv_user) == 0) ? static_cast<uint64_t>(sv_user.f_bavail) * sv_user.f_frsize : 0;
  const uint64_t usbf = (::statvfs("/mnt/usb0", &sv_usb) == 0) ? static_cast<uint64_t>(sv_usb.f_bavail) * sv_usb.f_frsize : 0;
  std::string gtid;
  int gappid = 0;
  const bool has_game = get_running_app_tid(gtid, gappid);
  std::string summary = std::string("OnionHEN Diagnostics\nVersion: ") + ONIONHEN_VERSION +
                        "\nCPU Temp: " + std::to_string(cpu_t) + " C\n" +
                        "SoC Temp: " + std::to_string(soc_t) + " C\n" +
                        "Game TID: " + (has_game ? gtid : "none") + "\n" +
                        "Game PID: " + std::to_string(has_game ? get_game_pid() : -1) + "\n" +
                        "ps4mount(:8770): " + (is_port_open_local(8770) ? "online" : "offline") + "\n" +
                        "/data free: " + std::to_string(df) + "\n" +
                        "/user free: " + std::to_string(uf) + "\n" +
                        "/mnt/usb0 free: " + std::to_string(usbf) + "\n";
  (void)mz_zip_writer_add_mem(&za, "summary.txt", summary.data(), summary.size(), MZ_DEFAULT_COMPRESSION);

  const char *single_files[] = {"/data/OnionHEN/config.ini", "/data/OnionHEN/daemon.log", "/data/OnionHEN/shellui.log"};
  for (const char *fp : single_files) {
    struct stat st {};
    if (::stat(fp, &st) == 0 && S_ISREG(st.st_mode)) {
      const char *base = std::strrchr(fp, '/');
      (void)mz_zip_writer_add_file(&za, base ? base + 1 : fp, fp, nullptr, 0, MZ_DEFAULT_COMPRESSION);
    }
  }
  const bool ok = mz_zip_writer_finalize_archive(&za);
  mz_zip_writer_end(&za);
  if (!ok) {
    (void)::unlink(zip_path.c_str());
    send_json(fd, 500, "{\"ok\":false,\"message\":\"Failed to finalize diag zip\"}");
    return;
  }
  handle_fs_download(fd, zip_path, false);
  (void)::unlink(zip_path.c_str());
}

void handle_client(int fd) {
  std::string req;
  req.reserve(2048);
  char tmp[4096];
  size_t hdr_end = std::string::npos;
  while (req.size() < kMaxHeaderBytes) {
    const ssize_t n = recv(fd, tmp, sizeof(tmp), 0);
    if (n <= 0)
      return;
    req.append(tmp, static_cast<size_t>(n));
    hdr_end = req.find("\r\n\r\n");
    if (hdr_end != std::string::npos)
      break;
  }
  if (hdr_end == std::string::npos)
    return;

  const std::string_view hdr_view(req.data(), hdr_end);
  const size_t line_end = hdr_view.find("\r\n");
  if (line_end == std::string_view::npos)
    return;
  const std::string_view req_line = hdr_view.substr(0, line_end);
  const size_t sp1 = req_line.find(' ');
  const size_t sp2 = sp1 == std::string_view::npos ? sp1 : req_line.find(' ', sp1 + 1);
  if (sp1 == std::string_view::npos || sp2 == std::string_view::npos)
    return;
  const std::string_view method = req_line.substr(0, sp1);
  const std::string_view target = req_line.substr(sp1 + 1, sp2 - sp1 - 1);
  const size_t qm = target.find('?');
  const std::string_view path =
      qm == std::string_view::npos ? target : target.substr(0, qm);
  const std::string_view query =
      qm == std::string_view::npos ? std::string_view() : target.substr(qm + 1);

  uint64_t content_len = 0;
  size_t cl_pos = hdr_view.find("Content-Length:");
  if (cl_pos == std::string_view::npos)
    cl_pos = hdr_view.find("content-length:");
  if (cl_pos != std::string_view::npos) {
    content_len = std::strtoull(hdr_view.data() + cl_pos + 15, nullptr, 10);
  }
  const size_t body_off = hdr_end + 4;

  if (method == "GET" && path == "/") {
    const size_t head_len = sizeof(kIndexHtmlHead) - 1;
    const size_t script_len = sizeof(kIndexHtmlScript) - 1;
    const size_t script2_len = sizeof(kIndexHtmlScript2) - 1;
    char hdr[512];
    const int n = std::snprintf(
        hdr, sizeof(hdr),
        "HTTP/1.1 200 OK\r\nContent-Type: text/html; charset=utf-8\r\n"
        "Content-Length: %zu\r\nConnection: close\r\n"
        "Access-Control-Allow-Origin: *\r\n\r\n",
        head_len + script_len + script2_len);
    if (n > 0) {
      (void)send(fd, hdr, static_cast<size_t>(n), 0);
    }
    auto send_chunk = [fd](const char *buf, size_t len) {
      size_t off = 0;
      while (off < len) {
        const ssize_t w = send(fd, buf + off, len - off, 0);
        if (w <= 0)
          return false;
        off += static_cast<size_t>(w);
      }
      return true;
    };
    if (send_chunk(kIndexHtmlHead, head_len) &&
        send_chunk(kIndexHtmlScript, script_len)) {
      (void)send_chunk(kIndexHtmlScript2, script2_len);
    }
    return;
  }
  if (method == "GET" && path == "/api/info") {
    handle_info(fd);
    return;
  }
  if (method == "GET" && path == "/api/audio/status") {
    const auto st = onion::daemon::remote_audio::status();
    std::string j = "{\"ok\":true,\"ready\":";
    j += st.ready ? "true" : "false";
    j += ",\"playing\":";
    j += st.playing ? "true" : "false";
    j += ",\"paused\":";
    j += st.paused ? "true" : "false";
    j += ",\"gen\":" + std::to_string(st.gen);
    j += ",\"buffered_ms\":" + std::to_string(st.buffered_ms);
    j += ",\"played_ms\":" + std::to_string(st.played_ms);
    j += ",\"volume\":" + std::to_string(st.volume);
    j += ",\"title\":\"" + json_escape(st.title) + "\"";
    j += ",\"error\":\"" + json_escape(st.error) + "\"}";
    send_json(fd, 200, j);
    return;
  }
  if (method == "GET" && path == "/api/fs/list") {
    handle_fs_list(fd, query_param(query, "path"));
    return;
  }
  if (method == "GET" && path == "/api/fs/download") {
    std::string range_hdr;
    size_t rp = hdr_view.find("\r\nRange:");
    if (rp == std::string_view::npos) rp = hdr_view.find("\r\nrange:");
    if (rp != std::string_view::npos) {
      size_t vs = rp + 8;
      while (vs < hdr_view.size() && hdr_view[vs] == ' ') ++vs;
      const size_t ve = hdr_view.find("\r\n", vs);
      if (ve != std::string_view::npos)
        range_hdr.assign(hdr_view.data() + vs, ve - vs);
    }
    handle_fs_download(fd, query_param(query, "path"), query_param(query, "inline") == "1", range_hdr);
    return;
  }
  if (method == "GET" && path == "/api/pkg/preview") {
    handle_pkg_preview(fd, query_param(query, "path"));
    return;
  }
  if (method == "GET" && path == "/api/pkg/icon") {
    handle_pkg_icon(fd, query_param(query, "path"));
    return;
  }
  if (method == "GET" && path == "/api/pkg/entry") {
    handle_pkg_entry(fd, query_param(query, "path"), query_param(query, "id"));
    return;
  }
  if (method == "GET" && path == "/api/games/list") {
    std::vector<std::string> tids;
    DIR *d = ::opendir("/user/appmeta");
    if (d) {
      struct dirent *de = nullptr;
      while ((de = ::readdir(d)) != nullptr) {
        const std::string n = de->d_name;
        if (n.size() == 9 && (n.rfind("CUSA", 0) == 0 || n.rfind("PPSA", 0) == 0))
          tids.push_back(n);
      }
      ::closedir(d);
    }
    std::sort(tids.begin(), tids.end());
    std::string rtid;
    int rappid = 0;
    (void)get_running_app_tid(rtid, rappid);
    std::string json = "{\"ok\":true,\"runningTid\":\"" + json_escape(rtid) + "\",\"games\":[";
    for (size_t i = 0; i < tids.size(); ++i) {
      if (i > 0)
        json += ",";
      const std::string &tid = tids[i];
      const std::string icon = "/user/appmeta/" + tid + "/icon0.png";
      const bool has_icon = path_exists(icon);
      std::string g_title, g_ver;
      const std::string sfo_path = "/user/appmeta/" + tid + "/param.sfo";
      const std::string jsn_path = "/user/appmeta/" + tid + "/param.json";
      struct stat st {};
      if (::stat(sfo_path.c_str(), &st) == 0 && S_ISREG(st.st_mode) &&
          st.st_size >= 20 && st.st_size <= 262144) {
        const int sfd = ::open(sfo_path.c_str(), O_RDONLY);
        if (sfd >= 0) {
          std::vector<uint8_t> buf(static_cast<size_t>(st.st_size));
          if (read_at(sfd, 0, buf.data(), buf.size())) {
            SfoFields sf{};
            parse_sfo_bytes(buf.data(), buf.size(), sf);
            g_title = sf.title;
            g_ver = sf.version;
          }
          ::close(sfd);
        }
      } else if (::stat(jsn_path.c_str(), &st) == 0 && S_ISREG(st.st_mode) &&
                 st.st_size > 0 && st.st_size <= 262144) {
        const int jfd = ::open(jsn_path.c_str(), O_RDONLY);
        if (jfd >= 0) {
          std::string raw(static_cast<size_t>(st.st_size), '\0');
          if (read_at(jfd, 0, raw.data(), raw.size())) {
            cJSON *root = cJSON_Parse(raw.c_str());
            if (root) {
              const cJSON *loc = cJSON_GetObjectItemCaseSensitive(root, "localizedParameters");
              if (loc && cJSON_IsObject(loc)) {
                const cJSON *en = cJSON_GetObjectItemCaseSensitive(loc, "en-US");
                if (!en) {
                  for (cJSON *ch = loc->child; ch; ch = ch->next) {
                    if (cJSON_IsObject(ch) && cJSON_GetObjectItemCaseSensitive(ch, "titleName")) {
                      en = ch;
                      break;
                    }
                  }
                }
                if (en) {
                  const cJSON *tn = cJSON_GetObjectItemCaseSensitive(en, "titleName");
                  if (tn && cJSON_IsString(tn) && tn->valuestring)
                    g_title = tn->valuestring;
                }
              }
              const cJSON *cv = cJSON_GetObjectItemCaseSensitive(root, "contentVersion");
              if (cv && cJSON_IsString(cv) && cv->valuestring)
                g_ver = cv->valuestring;
              cJSON_Delete(root);
            }
          }
          ::close(jfd);
        }
      }
      json += "{\"tid\":\"" + tid + "\",\"title\":\"" + json_escape(g_title) +
              "\",\"ver\":\"" + json_escape(g_ver) + "\",\"isPs4\":" +
              (tid.rfind("CUSA", 0) == 0 ? "true" : "false") +
              ",\"hasIcon\":" + (has_icon ? "true" : "false") + "}";
    }
    json += "],\"sprx\":[";
    const auto sprxs = onion::daemon::sprx_plugins::inventory();
    for (size_t i = 0; i < sprxs.size(); ++i) {
      if (i > 0)
        json += ",";
      json += "{\"id\":\"" + json_escape(sprxs[i].id) +
              "\",\"path\":\"" + json_escape(sprxs[i].path) +
              "\",\"enabled\":" + (sprxs[i].enabled ? "true" : "false") +
              ",\"auto_start\":" + (sprxs[i].auto_start ? "true" : "false") +
              ",\"loaded\":" + (sprxs[i].loaded_for_current_target ? "true" : "false") +
              ",\"target\":\"" + json_escape(sprxs[i].target_summary) + "\"}";
    }
    json += "]}";
    send_json(fd, 200, json);
    return;
  }
  if (method == "GET" && path == "/api/config/raw") {
    handle_fs_read(fd, "/data/OnionHEN/config.ini");
    return;
  }
  if (method == "GET" && path == "/api/fs/read") {
    handle_fs_read(fd, query_param(query, "path"));
    return;
  }
  if (method == "GET" && path == "/api/fs/info") {
    const std::string fpath = query_param(query, "path");
    const bool want_sha = query_param(query, "sha256") == "1";
    if (!is_safe_abs_path(fpath)) {
      send_json(fd, 400, "{\"ok\":false,\"message\":\"Invalid path\"}");
      return;
    }
    struct stat st {};
    if (::lstat(fpath.c_str(), &st) != 0) {
      send_json(fd, 404, "{\"ok\":false,\"message\":\"Not found\"}");
      return;
    }
    const bool is_dir = S_ISDIR(st.st_mode);
    uint64_t sz = is_dir ? 0 : static_cast<uint64_t>(st.st_size);
    uint64_t files = is_dir ? 0 : 1;
    if (is_dir)
      scan_size_recursive(fpath, sz, files);
    std::string sha;
    if (want_sha && !is_dir)
      (void)sha256_file_hex(fpath, sha);
    char mode_buf[16];
    std::snprintf(mode_buf, sizeof(mode_buf), "%04o",
                  static_cast<unsigned>(st.st_mode & 07777));
    std::string json = "{\"ok\":true,\"path\":\"" + json_escape(fpath) +
                       "\",\"dir\":" + (is_dir ? "true" : "false") +
                       ",\"size\":" + std::to_string(sz) +
                       ",\"files\":" + std::to_string(files) +
                       ",\"mtime\":" + std::to_string(static_cast<long long>(st.st_mtime)) +
                       ",\"mode\":\"" + mode_buf +
                       "\",\"sha256\":\"" + sha + "\"}";
    send_json(fd, 200, json);
    return;
  }
  if (method == "GET" && path == "/api/logs/list") {
    std::vector<std::string> logs;
    const char *dirs[] = {"/data/OnionHEN/logs", "/data/OnionHEN"};
    for (const char *ld : dirs) {
      DIR *d = ::opendir(ld);
      if (!d)
        continue;
      struct dirent *de = nullptr;
      while ((de = ::readdir(d)) != nullptr) {
        const std::string n = de->d_name;
        if (n.size() > 4 && n.rfind(".log") == n.size() - 4)
          logs.push_back(std::string(ld) + "/" + n);
      }
      ::closedir(d);
    }
    std::sort(logs.begin(), logs.end());
    std::string json = "{\"ok\":true,\"logs\":[";
    for (size_t i = 0; i < logs.size(); ++i) {
      if (i > 0)
        json += ",";
      struct stat st {};
      const uint64_t sz =
          (::stat(logs[i].c_str(), &st) == 0) ? static_cast<uint64_t>(st.st_size) : 0;
      json += "{\"path\":\"" + json_escape(logs[i]) + "\",\"size\":" + std::to_string(sz) + "}";
    }
    json += "],\"sprx\":[";
    const auto sprxs = onion::daemon::sprx_plugins::inventory();
    for (size_t i = 0; i < sprxs.size(); ++i) {
      if (i > 0)
        json += ",";
      json += "{\"id\":\"" + json_escape(sprxs[i].id) +
              "\",\"path\":\"" + json_escape(sprxs[i].path) +
              "\",\"enabled\":" + (sprxs[i].enabled ? "true" : "false") +
              ",\"auto_start\":" + (sprxs[i].auto_start ? "true" : "false") +
              ",\"loaded\":" + (sprxs[i].loaded_for_current_target ? "true" : "false") +
              ",\"target\":\"" + json_escape(sprxs[i].target_summary) + "\"}";
    }
    json += "]}";
    send_json(fd, 200, json);
    return;
  }
  if (method == "GET" && path == "/api/logs/tail") {
    const std::string lpath = query_param(query, "path");
    if (!is_safe_abs_path(lpath)) {
      send_json(fd, 400, "{\"ok\":false,\"message\":\"Invalid path\"}");
      return;
    }
    const int lfd = ::open(lpath.c_str(), O_RDONLY);
    if (lfd < 0) {
      send_json(fd, 404, "{\"ok\":false,\"message\":\"Cannot open log\"}");
      return;
    }
    struct stat st {};
    uint64_t sz = (::fstat(lfd, &st) == 0) ? static_cast<uint64_t>(st.st_size) : 0;
    const uint64_t want = 65536;
    if (sz > want)
      (void)::lseek(lfd, static_cast<off_t>(sz - want), SEEK_SET);
    std::string content;
    char lbuf[8192];
    for (;;) {
      const ssize_t n = ::read(lfd, lbuf, sizeof(lbuf));
      if (n <= 0)
        break;
      content.append(lbuf, static_cast<size_t>(n));
      if (content.size() >= want)
        break;
    }
    ::close(lfd);
    send_json(fd, 200,
              "{\"ok\":true,\"size\":" + std::to_string(sz) +
                  ",\"content\":\"" + json_escape(content) + "\"}");
    return;
  }
  if (method == "GET" && path == "/api/cheats/list") {
    std::string files_json = "[";
    bool ffirst = true;
    DIR *cd = ::opendir("/data/OnionHEN/cheats");
    if (cd) {
      struct dirent *cde = nullptr;
      while ((cde = ::readdir(cd)) != nullptr) {
        if (cde->d_name[0] == '.') continue;
        const std::string fp = std::string("/data/OnionHEN/cheats/") + cde->d_name;
        struct stat st {};
        if (::stat(fp.c_str(), &st) != 0 || !S_ISREG(st.st_mode)) continue;
        if (!ffirst) files_json += ",";
        ffirst = false;
        files_json += "{\"name\":\"" + json_escape(cde->d_name) +
                      "\",\"path\":\"" + json_escape(fp) +
                      "\",\"size\":" + std::to_string(static_cast<uint64_t>(st.st_size)) + "}";
      }
      ::closedir(cd);
    }
    files_json += "]";
    std::string tid;
    int app_id = 0;
    if (!get_running_app_tid(tid, app_id)) {
      send_json(fd, 200, "{\"ok\":true,\"running\":false,\"files\":" + files_json + "}");
      return;
    }
    const int pid = get_game_pid();
    std::string cheats_json = "{}", patches_json = "{}";
    auto &ipc = IPC_Client::get_instance(true);
    (void)ipc.get_game_cheats(tid, cheats_json, "runtime", pid, app_id);
    (void)ipc.get_game_patches(tid, patches_json, "runtime", pid, app_id);
    if (cheats_json.empty())
      cheats_json = "{}";
    if (patches_json.empty())
      patches_json = "{}";
    send_json(fd, 200,
              "{\"ok\":true,\"running\":true,\"tid\":\"" + json_escape(tid) +
                  "\",\"pid\":" + std::to_string(pid) + ",\"appid\":" +
                  std::to_string(app_id) + ",\"cheats\":" + cheats_json +
                  ",\"patches\":" + patches_json + ",\"files\":" + files_json + "}");
    return;
  }
  if (method == "GET" && path == "/api/tools/status") {
    const auto plugins = onion::daemon::plugins::inventory();
    std::vector<std::string> payloads;
    const char *pdirs[] = {"/data/OnionHEN/payloads", "/data/payloads"};
    for (const char *pd : pdirs) {
      DIR *d = ::opendir(pd);
      if (!d)
        continue;
      struct dirent *de = nullptr;
      while ((de = ::readdir(d)) != nullptr) {
        const std::string n = de->d_name;
        if (n.size() > 4 && n.rfind(".elf") == n.size() - 4)
          payloads.push_back(std::string(pd) + "/" + n);
      }
      ::closedir(d);
    }
    std::sort(payloads.begin(), payloads.end());
    std::string json = "{\"ok\":true,\"plugins\":[";
    for (size_t i = 0; i < plugins.size(); ++i) {
      if (i > 0)
        json += ",";
      json += "{\"id\":\"" + json_escape(plugins[i].descriptor.plugin_id) +
              "\",\"name\":\"" + json_escape(plugins[i].descriptor.name) +
              "\",\"running\":" + (plugins[i].running() ? "true" : "false") +
              ",\"enabled\":" + (plugins[i].auto_start() ? "true" : "false") + "}";
    }
    json += "],\"payloads\":[";
    for (size_t i = 0; i < payloads.size(); ++i) {
      if (i > 0)
        json += ",";
      const size_t sl = payloads[i].find_last_of('/');
      const std::string nm = sl == std::string::npos ? payloads[i] : payloads[i].substr(sl + 1);
      json += "{\"path\":\"" + json_escape(payloads[i]) + "\",\"name\":\"" + json_escape(nm) + "\"}";
    }
    json += "],\"sprx\":[";
    const auto sprxs = onion::daemon::sprx_plugins::inventory();
    for (size_t i = 0; i < sprxs.size(); ++i) {
      if (i > 0)
        json += ",";
      json += "{\"id\":\"" + json_escape(sprxs[i].id) +
              "\",\"path\":\"" + json_escape(sprxs[i].path) +
              "\",\"enabled\":" + (sprxs[i].enabled ? "true" : "false") +
              ",\"auto_start\":" + (sprxs[i].auto_start ? "true" : "false") +
              ",\"loaded\":" + (sprxs[i].loaded_for_current_target ? "true" : "false") +
              ",\"target\":\"" + json_escape(sprxs[i].target_summary) + "\"}";
    }
    json += "]}";
    send_json(fd, 200, json);
    return;
  }
  if (method == "POST" && path == "/api/audio/push") {
    const uint64_t gen = std::strtoull(query_param(query, "gen").c_str(), nullptr, 10);
    if (content_len == 0 || content_len > 2ULL * 1024ULL * 1024ULL) {
      send_json(fd, 400, "{\"ok\":false,\"message\":\"Invalid PCM size\"}");
      return;
    }
    std::vector<uint8_t> pcm(static_cast<size_t>(content_len));
    size_t got = 0;
    if (req.size() > body_off) {
      got = std::min<size_t>(req.size() - body_off, pcm.size());
      std::memcpy(pcm.data(), req.data() + body_off, got);
    }
    while (got < pcm.size()) {
      const ssize_t n = recv(fd, pcm.data() + got, pcm.size() - got, 0);
      if (n <= 0)
        break;
      got += static_cast<size_t>(n);
    }
    const bool ok = (got == pcm.size()) &&
                    onion::daemon::remote_audio::push_pcm(gen, pcm.data(), pcm.size());
    send_json(fd, 200, ok ? "{\"ok\":true}" : "{\"ok\":false}");
    return;
  }
  if (method == "POST" && path == "/api/fs/upload") {
    std::string dir = query_param(query, "dir");
    while (dir.size() > 1 && dir.back() == '/')
      dir.pop_back();
    const std::string name = sanitize_file_name(query_param(query, "name"));
    if (!is_safe_abs_path(dir)) {
      send_json(fd, 400, "{\"ok\":false,\"message\":\"Invalid directory\"}");
      return;
    }
    const std::string dest = (dir == "/" ? "/" : dir + "/") + name;
    if (!stream_upload_to_file(fd, req, body_off, content_len, dest)) {
      send_json(fd, 500, "{\"ok\":false,\"message\":\"Upload failed\"}");
      return;
    }
    send_json(fd, 200, "{\"ok\":true,\"message\":\"Uploaded " + json_escape(name) + "\"}");
    return;
  }
  if (method == "POST" && path == "/api/system/speedtest_ul") {
    if (content_len == 0 || content_len > 64ULL * 1024ULL * 1024ULL) {
      send_json(fd, 400, "{\"ok\":false,\"message\":\"Invalid upload size\"}");
      return;
    }
    uint64_t got = 0;
    if (req.size() > body_off) {
      const size_t avail = req.size() - body_off;
      got += std::min<uint64_t>(avail, content_len);
    }
    std::vector<char> discard(kIoBufBytes);
    while (got < content_len) {
      const size_t want = static_cast<size_t>(std::min<uint64_t>(discard.size(), content_len - got));
      const ssize_t n = recv(fd, discard.data(), want, 0);
      if (n <= 0) break;
      got += static_cast<uint64_t>(n);
    }
    send_json(fd, 200, "{\"ok\":true,\"bytes\":" + std::to_string(got) + "}");
    return;
  }
  if (method == "POST" && path == "/api/games/set_art") {
    const std::string tid = query_param(query, "tid");
    const std::string kind = query_param(query, "kind");
    if (!is_valid_tid(tid) || (kind != "icon0" && kind != "pic1")) {
      send_json(fd, 400, "{\"ok\":false,\"message\":\"Invalid tid or kind\"}");
      return;
    }
    if (content_len == 0 || content_len > 16ULL * 1024ULL * 1024ULL) {
      send_json(fd, 400, "{\"ok\":false,\"message\":\"Invalid image size (1 B - 16 MB)\"}");
      return;
    }
    const std::string dir = "/user/appmeta/" + tid;
    struct stat st {};
    if (::stat(dir.c_str(), &st) != 0 || !S_ISDIR(st.st_mode)) {
      send_json(fd, 404, "{\"ok\":false,\"message\":\"Game appmeta not found\"}");
      return;
    }
    const std::string dst = dir + "/" + kind + ".png";
    const std::string bak = dst + ".bak";
    if (::stat(dst.c_str(), &st) == 0 && ::stat(bak.c_str(), &st) != 0) {
      (void)copy_recursive(dst, bak, false, false);
    }
    if (!stream_upload_to_file(fd, req, body_off, content_len, dst)) {
      send_json(fd, 500, "{\"ok\":false,\"message\":\"Failed to save art\"}");
      return;
    }
    send_json(fd, 200, "{\"ok\":true,\"message\":\"Updated " + kind + ".png\"}");
    return;
  }
  if (method == "POST" && path == "/api/upload") {
    const std::string name = sanitize_pkg_name(query_param(query, "name"));
    const bool do_install = query_param(query, "install") != "0";
    std::string target_dir = query_param(query, "dir");
    while (target_dir.size() > 1 && target_dir.back() == '/')
      target_dir.pop_back();
    if (target_dir.empty() || !is_safe_abs_path(target_dir))
      target_dir = kPkgStageDir;
    if (target_dir == kPkgStageDir)
      (void)mkdir(kPkgStageDir, 0777);
    if (content_len > 0) {
      struct statvfs sv {};
      if (statvfs(target_dir.c_str(), &sv) == 0) {
        const uint64_t avail = static_cast<uint64_t>(sv.f_bavail) * sv.f_frsize;
        if (content_len > avail) {
          send_json(fd, 507, "{\"ok\":false,\"message\":\"Not enough free space in target drive\"}");
          return;
        }
      }
    }
    const std::string dest = (target_dir == "/" ? "/" : target_dir + "/") + name;
    if (!stream_upload_to_file(fd, req, body_off, content_len, dest)) {
      send_json(fd, 500, "{\"ok\":false,\"message\":\"Upload incomplete\"}");
      return;
    }
    bool installed = false;
    if (do_install) {
      installed = plugin_ui_bridge::install_pkg(dest);
    }
    send_json(fd, 200,
              installed ? "{\"ok\":true,\"message\":\"Uploaded & install started!\"}"
                        : ("{\"ok\":true,\"message\":\"Uploaded to " + json_escape(target_dir) + "\"}"));
    return;
  }

  std::string body;
  if (req.size() > body_off)
    body.assign(req.data() + body_off, req.size() - body_off);
  while (body.size() < content_len && body.size() < kMaxApiBodyBytes) {
    const size_t want = static_cast<size_t>(std::min<uint64_t>(sizeof(tmp), content_len - body.size()));
    const ssize_t n = recv(fd, tmp, want, 0);
    if (n <= 0)
      break;
    body.append(tmp, static_cast<size_t>(n));
  }

  if (method == "POST" && path == "/api/install-url") {
    std::string url;
    if (!extract_json_string(body, "url", url)) {
      send_json(fd, 400, "{\"ok\":false,\"message\":\"Missing url\"}");
      return;
    }
    if (url.rfind("http://", 0) != 0) {
      send_json(fd, 400, "{\"ok\":false,\"message\":\"Only http:// local network URLs are supported\"}");
      return;
    }
    const size_t sl = url.find_last_of('/');
    const std::string name = sanitize_pkg_name(
        sl == std::string::npos ? "remote.pkg" : url.substr(sl + 1));
    const std::string dest = std::string(kPkgStageDir) + "/" + name;
    (void)mkdir(kPkgStageDir, 0777);
    bool do_install = true;
    (void)extract_json_bool(body, "install", do_install);
    int st_code = 200;
    std::string err;
    if (!start_fs_task("url_dl", true, {{url, dest}}, do_install, st_code, err)) {
      send_json(fd, st_code, "{\"ok\":false,\"message\":\"" + json_escape(err) + "\"}");
      return;
    }
    send_json(fd, 200, "{\"ok\":true,\"async\":true,\"message\":\"Downloading in background\"}");
    return;
  }

  if (method == "POST" && path == "/api/pkgs/install") {
    std::string pkg_path;
    if (!extract_json_string(body, "path", pkg_path)) {
      send_json(fd, 400, "{\"ok\":false,\"message\":\"Missing path\"}");
      return;
    }
    const bool ok = plugin_ui_bridge::install_pkg(pkg_path);
    send_json(fd, ok ? 200 : 500,
              ok ? "{\"ok\":true,\"message\":\"Install started on PS5\"}"
                 : "{\"ok\":false,\"message\":\"ShellUI bridge offline\"}");
    return;
  }

  if (method == "POST" && path == "/api/pkgs/delete") {
    std::string pkg_path;
    if (!extract_json_string(body, "path", pkg_path) ||
        pkg_path.rfind(std::string(kPkgStageDir) + "/", 0) != 0 ||
        pkg_path.find("..") != std::string::npos) {
      send_json(fd, 400, "{\"ok\":false,\"message\":\"Invalid path\"}");
      return;
    }
    const bool ok = (::unlink(pkg_path.c_str()) == 0);
    send_json(fd, ok ? 200 : 500,
              ok ? "{\"ok\":true}" : "{\"ok\":false}");
    return;
  }

  if (method == "POST" && path == "/api/audio/control") {
    std::string cmd;
    (void)extract_json_string(body, "cmd", cmd);
    if (cmd == "start") {
      std::string title;
      (void)extract_json_string(body, "title", title);
      uint64_t gen = 1;
      if (const size_t gp = body.find("\"gen\":"); gp != std::string::npos)
        gen = std::strtoull(body.c_str() + gp + 6, nullptr, 10);
      onion::daemon::remote_audio::start(gen, title);
    } else if (cmd == "pause") {
      onion::daemon::remote_audio::pause();
    } else if (cmd == "resume") {
      onion::daemon::remote_audio::resume();
    } else if (cmd == "stop") {
      onion::daemon::remote_audio::stop();
    } else if (cmd == "volume") {
      int vol = 85;
      if (const size_t vp = body.find("\"volume\":"); vp != std::string::npos)
        vol = std::atoi(body.c_str() + vp + 9);
      onion::daemon::remote_audio::set_volume(vol);
    }
    const auto st = onion::daemon::remote_audio::status();
    send_json(fd, 200,
              std::string("{\"ok\":") + (st.ready ? "true" : "false") +
                  ",\"error\":\"" + json_escape(st.error) + "\"}");
    return;
  }

  if (method == "POST" && path == "/api/config") {
    bool fan_en = false;
    int fan_t = 65;
    bool fan_ok = true;
    if (extract_json_bool(body, "enable_fan_speed", fan_en) &&
        extract_json_int(body, "fan_threshold", fan_t)) {
      fan_ok = commit_fan_settings(fan_en, fan_t);
    }
    std::vector<onion::SettingsKeyValue> kvs;
    bool b = false;
    if (extract_json_bool(body, "force_120hz", b))
      kvs.push_back({"force_120hz", b ? "1" : "0"});
    if (extract_json_bool(body, "unlock_hfr_vrr", b))
      kvs.push_back({"unlock_hfr_vrr", b ? "1" : "0"});
    if (extract_json_bool(body, "display_tids", b))
      kvs.push_back({"display_tids", b ? "1" : "0"});
    if (extract_json_bool(body, "overlay_enabled", b))
      kvs.push_back({"overlay_enabled", b ? "1" : "0"});
    int iv = 0;
    if (extract_json_int(body, "overlay_offset_x", iv))
      kvs.push_back({"overlay.offset_x", std::to_string(iv)});
    if (extract_json_int(body, "overlay_offset_y", iv))
      kvs.push_back({"overlay.offset_y", std::to_string(iv)});
    if (extract_json_bool(body, "app_jailbreak_enabled", b))
      kvs.push_back({"app_jailbreak_enabled", b ? "1" : "0"});
    const bool ok = fan_ok && (kvs.empty() || update_settings_kv(kvs));
    send_json(fd, ok ? 200 : 500, ok ? "{\"ok\":true}" : "{\"ok\":false}");
    return;
  }
  if (method == "POST" && path == "/api/fs/write") {
    std::string fpath, content;
    if (!extract_json_string(body, "path", fpath) ||
        !extract_json_string(body, "content", content) ||
        !is_safe_abs_path(fpath) || is_protected_root(fpath)) {
      send_json(fd, 400, "{\"ok\":false,\"message\":\"Invalid path or payload\"}");
      return;
    }
    const int out_fd = ::open(fpath.c_str(), O_WRONLY | O_CREAT | O_TRUNC, 0666);
    const bool ok =
        out_fd >= 0 && write_all_fd(out_fd, content.data(), content.size()) &&
        (::close(out_fd) == 0);
    if (out_fd >= 0 && !ok)
      ::close(out_fd);
    send_json(fd, ok ? 200 : 500, ok ? "{\"ok\":true}" : "{\"ok\":false}");
    return;
  }
  if (method == "POST" && path == "/api/fs/mkdir") {
    std::string dpath;
    if (!extract_json_string(body, "path", dpath) || !is_safe_abs_path(dpath)) {
      send_json(fd, 400, "{\"ok\":false,\"message\":\"Invalid path\"}");
      return;
    }
    const bool ok = (::mkdir(dpath.c_str(), 0777) == 0);
    send_json(fd, ok ? 200 : 500, ok ? "{\"ok\":true}" : "{\"ok\":false}");
    return;
  }
  if (method == "GET" && path == "/api/fs/task") {
    pthread_mutex_lock(&g_fs_task.mu);
    const bool active = g_fs_task.active;
    const std::string op = g_fs_task.op;
    const uint64_t done_b = g_fs_task.done_bytes;
    const uint64_t tot_b = g_fs_task.total_bytes;
    const uint64_t done_f = g_fs_task.done_files;
    const uint64_t tot_f = g_fs_task.total_files;
    const std::string cur_f = g_fs_task.current_file;
    const std::string err = g_fs_task.error;
    const bool ok = g_fs_task.ok;
    const uint64_t start_ns = g_fs_task.start_ns;
    pthread_mutex_unlock(&g_fs_task.mu);

    uint64_t speed_bps = 0;
    uint64_t eta_sec = 0;
    if (active && start_ns > 0 && done_b > 0) {
      const uint64_t elapsed_ns = mono_ns() - start_ns;
      if (elapsed_ns > 100000000ULL) {
        speed_bps = (done_b * 1000000000ULL) / elapsed_ns;
        if (speed_bps > 0 && tot_b > done_b)
          eta_sec = (tot_b - done_b) / speed_bps;
      }
    }
    std::string json = "{\"ok\":" + std::string(ok ? "true" : "false") +
                       ",\"active\":" + (active ? "true" : "false") +
                       ",\"op\":\"" + json_escape(op) +
                       "\",\"done_bytes\":" + std::to_string(done_b) +
                       ",\"total_bytes\":" + std::to_string(tot_b) +
                       ",\"done_files\":" + std::to_string(done_f) +
                       ",\"total_files\":" + std::to_string(tot_f) +
                       ",\"speed_bps\":" + std::to_string(speed_bps) +
                       ",\"eta_sec\":" + std::to_string(eta_sec) +
                       ",\"current_file\":\"" + json_escape(cur_f) +
                       "\",\"error\":\"" + json_escape(err) + "\"}";
    send_json(fd, 200, json);
    return;
  }
  if (method == "POST" && path == "/api/fs/task/cancel") {
    g_fs_task.cancel.store(true, std::memory_order_release);
    send_json(fd, 200, "{\"ok\":true}");
    return;
  }
  if (method == "POST" && path == "/api/fs/batch") {
    cJSON *root = cJSON_Parse(body.c_str());
    if (!root) {
      send_json(fd, 400, "{\"ok\":false,\"message\":\"Invalid JSON\"}");
      return;
    }
    const char *op_c = onion_cjson::string_item(root, "op");
    const char *conf_c = onion_cjson::string_item(root, "conflict");
    const std::string op = op_c ? op_c : "";
    const std::string conflict = conf_c ? conf_c : "ask";
    const cJSON *arr = cJSON_GetObjectItemCaseSensitive(root, "items");
    if ((op != "copy" && op != "move" && op != "delete") ||
        !cJSON_IsArray(arr) || cJSON_GetArraySize(arr) == 0) {
      cJSON_Delete(root);
      send_json(fd, 400, "{\"ok\":false,\"message\":\"Invalid batch request\"}");
      return;
    }
    std::vector<FsTaskItem> items;
    std::vector<std::string> conflicts;
    const cJSON *el = nullptr;
    cJSON_ArrayForEach(el, arr) {
      const char *fc = onion_cjson::string_item(el, "from");
      const char *tc = onion_cjson::string_item(el, "to");
      const std::string from = fc ? fc : "";
      const std::string to = tc ? tc : "";
      if (!is_safe_abs_path(from) ||
          ((op == "delete" || op == "move") && is_protected_root(from))) {
        cJSON_Delete(root);
        send_json(fd, 400, "{\"ok\":false,\"message\":\"Invalid source path\"}");
        return;
      }
      if (op != "delete") {
        if (!is_safe_abs_path(to) || is_same_or_subpath(from, to)) {
          cJSON_Delete(root);
          send_json(fd, 400,
                    "{\"ok\":false,\"message\":\"Invalid destination path\"}");
          return;
        }
        if (conflict == "ask" && path_exists(to)) {
          const size_t sl = to.find_last_of('/');
          conflicts.push_back(sl == std::string::npos ? to : to.substr(sl + 1));
        }
      }
      items.push_back({from, to});
    }
    cJSON_Delete(root);

    if (!conflicts.empty()) {
      std::string cj = "{\"ok\":false,\"exists\":true,\"conflicts\":[";
      for (size_t i = 0; i < conflicts.size(); ++i) {
        if (i > 0)
          cj += ",";
        cj += "\"" + json_escape(conflicts[i]) + "\"";
      }
      cj += "]}";
      send_json(fd, 409, cj);
      return;
    }

    pthread_mutex_lock(&g_fs_task.mu);
    if (g_fs_task.active) {
      pthread_mutex_unlock(&g_fs_task.mu);
      send_json(fd, 409,
                "{\"ok\":false,\"message\":\"Another transfer is already running\"}");
      return;
    }
    g_fs_task.active = true;
    g_fs_task.cancel.store(false, std::memory_order_release);
    g_fs_task.op = op;
    g_fs_task.overwrite = (conflict == "overwrite");
    g_fs_task.items = std::move(items);
    g_fs_task.total_bytes = 0;
    g_fs_task.done_bytes = 0;
    g_fs_task.total_files = 0;
    g_fs_task.done_files = 0;
    g_fs_task.current_file.clear();
    g_fs_task.error.clear();
    g_fs_task.ok = true;
    g_fs_task.start_ns = 0;
    pthread_mutex_unlock(&g_fs_task.mu);

    pthread_t wt{};
    if (pthread_create(&wt, nullptr, fs_task_worker, nullptr) != 0) {
      pthread_mutex_lock(&g_fs_task.mu);
      g_fs_task.active = false;
      pthread_mutex_unlock(&g_fs_task.mu);
      send_json(fd, 500, "{\"ok\":false,\"message\":\"Failed to start worker\"}");
      return;
    }
    pthread_detach(wt);
    send_json(fd, 200, "{\"ok\":true}");
    return;
  }
  if (method == "POST" && path == "/api/fs/rename") {
    std::string from, to;
    if (!extract_json_string(body, "from", from) ||
        !extract_json_string(body, "to", to) || !is_safe_abs_path(from) ||
        !is_safe_abs_path(to) || is_protected_root(from) ||
        is_same_or_subpath(from, to)) {
      send_json(fd, 400, "{\"ok\":false,\"message\":\"Invalid path\"}");
      return;
    }
    bool overwrite = true;
    (void)extract_json_bool(body, "overwrite", overwrite);
    if (!overwrite && path_exists(to)) {
      send_json(fd, 409,
                "{\"ok\":false,\"exists\":true,\"message\":\"Destination exists\"}");
      return;
    }
    if (overwrite && path_exists(to))
      (void)remove_recursive(to);
    bool ok = (::rename(from.c_str(), to.c_str()) == 0);
    if (!ok && errno == EXDEV) {
      ok = copy_recursive(from, to, overwrite) && remove_recursive(from);
    }
    send_json(fd, ok ? 200 : 500, ok ? "{\"ok\":true}" : "{\"ok\":false}");
    return;
  }
  if (method == "POST" && path == "/api/fs/copy") {
    std::string from, to;
    if (!extract_json_string(body, "from", from) ||
        !extract_json_string(body, "to", to) || !is_safe_abs_path(from) ||
        !is_safe_abs_path(to) || is_same_or_subpath(from, to)) {
      send_json(fd, 400, "{\"ok\":false,\"message\":\"Invalid path\"}");
      return;
    }
    bool overwrite = true;
    (void)extract_json_bool(body, "overwrite", overwrite);
    if (!overwrite && path_exists(to)) {
      send_json(fd, 409,
                "{\"ok\":false,\"exists\":true,\"message\":\"Destination exists\"}");
      return;
    }
    const bool ok = copy_recursive(from, to, overwrite);
    send_json(fd, ok ? 200 : 500, ok ? "{\"ok\":true}" : "{\"ok\":false}");
    return;
  }
  if (method == "POST" && path == "/api/fs/delete") {
    std::string fpath;
    if (!extract_json_string(body, "path", fpath) ||
        !is_safe_abs_path(fpath) || is_protected_root(fpath)) {
      send_json(fd, 400, "{\"ok\":false,\"message\":\"Refused protected path\"}");
      return;
    }
    const bool ok = remove_recursive(fpath);
    send_json(fd, ok ? 200 : 500, ok ? "{\"ok\":true}" : "{\"ok\":false}");
    return;
  }
  if (method == "POST" && path == "/api/fs/unzip") {
    std::string zpath, dest;
    if (!extract_json_string(body, "path", zpath) ||
        !extract_json_string(body, "dest", dest) ||
        !is_safe_abs_path(zpath) || !is_safe_abs_path(dest)) {
      send_json(fd, 400, "{\"ok\":false,\"message\":\"Invalid path\"}");
      return;
    }
    int st_code = 200;
    std::string err;
    if (!start_fs_task("unzip", true, {{zpath, dest}}, false, st_code, err)) {
      send_json(fd, st_code, "{\"ok\":false,\"message\":\"" + json_escape(err) + "\"}");
      return;
    }
    send_json(fd, 200, "{\"ok\":true,\"async\":true}");
    return;
  }
  if (method == "POST" && path == "/api/fs/zip") {
    std::string spath, dzip;
    if (!extract_json_string(body, "path", spath) ||
        !extract_json_string(body, "dest", dzip) ||
        !is_safe_abs_path(spath) || !is_safe_abs_path(dzip)) {
      send_json(fd, 400, "{\"ok\":false,\"message\":\"Invalid path\"}");
      return;
    }
    int st_code = 200;
    std::string err;
    if (!start_fs_task("zip", true, {{spath, dzip}}, false, st_code, err)) {
      send_json(fd, st_code, "{\"ok\":false,\"message\":\"" + json_escape(err) + "\"}");
      return;
    }
    send_json(fd, 200, "{\"ok\":true,\"async\":true}");
    return;
  }
  if (method == "POST" && path == "/api/fs/backup_saves") {
    std::string dest_root, tid;
    if (!extract_json_string(body, "dest", dest_root) || !is_safe_abs_path(dest_root))
      dest_root = "/data/OnionHEN/backups/savedata";
    (void)extract_json_string(body, "tid", tid);
    if (!tid.empty() && !is_valid_tid(tid)) {
      send_json(fd, 400, "{\"ok\":false,\"message\":\"Invalid Title ID\"}");
      return;
    }
    std::vector<FsTaskItem> items;
    DIR *hd = ::opendir("/user/home");
    if (hd) {
      struct dirent *de = nullptr;
      while ((de = ::readdir(hd)) != nullptr) {
        if (de->d_name[0] == '.')
          continue;
        const std::string ud = dest_root + "/" + de->d_name;
        if (tid.empty()) {
          const std::string sd = std::string("/user/home/") + de->d_name + "/savedata";
          struct stat st {};
          if (::stat(sd.c_str(), &st) == 0 && S_ISDIR(st.st_mode)) {
            mkdirs_for_parent(ud + "/x");
            (void)::mkdir(ud.c_str(), 0777);
            items.push_back({sd, ud + "/savedata"});
          }
        } else {
          const std::string sd = std::string("/user/home/") + de->d_name + "/savedata/" + tid;
          const std::string md = std::string("/user/home/") + de->d_name + "/savedata_meta/" + tid;
          struct stat st {};
          if (::stat(sd.c_str(), &st) == 0 && S_ISDIR(st.st_mode)) {
            mkdirs_for_parent(ud + "/savedata/x");
            (void)::mkdir((ud + "/savedata").c_str(), 0777);
            items.push_back({sd, ud + "/savedata/" + tid});
          }
          if (::stat(md.c_str(), &st) == 0 && S_ISDIR(st.st_mode)) {
            mkdirs_for_parent(ud + "/savedata_meta/x");
            (void)::mkdir((ud + "/savedata_meta").c_str(), 0777);
            items.push_back({md, ud + "/savedata_meta/" + tid});
          }
        }
      }
      ::closedir(hd);
    }
    if (items.empty()) {
      send_json(fd, 404, "{\"ok\":false,\"message\":\"No savedata found\"}");
      return;
    }
    int st_code = 200;
    std::string err;
    if (!start_fs_task("copy", true, std::move(items), false, st_code, err)) {
      send_json(fd, st_code, "{\"ok\":false,\"message\":\"" + json_escape(err) + "\"}");
      return;
    }
    send_json(fd, 200, "{\"ok\":true,\"dest\":\"" + json_escape(dest_root) + "\"}");
    return;
  }
  if (method == "POST" && path == "/api/tools/plugin") {
    std::string pid_str, action;
    if (!extract_json_string(body, "id", pid_str) ||
        !extract_json_string(body, "action", action)) {
      send_json(fd, 400, "{\"ok\":false,\"message\":\"Missing id or action\"}");
      return;
    }
    const auto res = (action == "stop")
                         ? onion::daemon::plugins::stop_plugin(pid_str)
                         : onion::daemon::plugins::start_plugin(pid_str);
    send_json(fd, res.success ? 200 : 500,
              res.success ? "{\"ok\":true}"
                          : ("{\"ok\":false,\"message\":\"" + json_escape(res.error) + "\"}"));
    return;
  }
  if (method == "POST" && path == "/api/tools/payload") {
    std::string ppath;
    if (!extract_json_string(body, "path", ppath) || !is_safe_abs_path(ppath)) {
      send_json(fd, 400, "{\"ok\":false,\"message\":\"Invalid payload path\"}");
      return;
    }
    const pid_t pid = elfldr_remote_onion_launch_file_get_pid(ppath.c_str(), nullptr);
    send_json(fd, pid > 0 ? 200 : 500,
              pid > 0 ? ("{\"ok\":true,\"pid\":" + std::to_string(pid) + "}")
                      : "{\"ok\":false,\"message\":\"Failed to launch payload\"}");
    return;
  }
  if (method == "POST" && path == "/api/tools/kill_game") {
    const int pid = get_game_pid();
    if (pid <= 1) {
      send_json(fd, 404, "{\"ok\":false,\"message\":\"No running game\"}");
      return;
    }
    force_kill_proc(pid);
    send_json(fd, 200, "{\"ok\":true,\"pid\":" + std::to_string(pid) + "}");
    return;
  }
  if (method == "POST" && path == "/api/tools/restart_shellui") {
    const int pid = get_shellui_pid();
    if (pid > 1)
      force_kill_proc(pid);
    send_json(fd, 200, "{\"ok\":true}");
    return;
  }
  if (method == "POST" && path == "/api/cheats/toggle") {
    std::string sid, key;
    bool en = false;
    if (!extract_json_string(body, "session_id", sid) ||
        !extract_json_string(body, "cheat_key", key) ||
        !extract_json_bool(body, "enabled", en)) {
      send_json(fd, 400, "{\"ok\":false,\"message\":\"Invalid cheat toggle\"}");
      return;
    }
    std::string st;
    const bool ok = IPC_Client::get_instance(true).toggle_game_cheat(sid, key, en, st);
    send_json(fd, ok ? 200 : 500,
              ok ? ("{\"ok\":true,\"message\":\"" + json_escape(st) + "\"}")
                 : ("{\"ok\":false,\"message\":\"" + json_escape(st) + "\"}"));
    return;
  }
  if (method == "POST" && path == "/api/patches/toggle") {
    std::string tid, key;
    bool en = false;
    if (!extract_json_string(body, "tid", tid) ||
        !extract_json_string(body, "patch_key", key) ||
        !extract_json_bool(body, "enabled", en)) {
      send_json(fd, 400, "{\"ok\":false,\"message\":\"Invalid patch toggle\"}");
      return;
    }
    int app_id = 0;
    std::string rtid;
    (void)get_running_app_tid(rtid, app_id);
    const int pid = get_game_pid();
    std::string st;
    const bool ok = IPC_Client::get_instance(true).set_game_patch(tid, key, en, st, pid, app_id);
    send_json(fd, ok ? 200 : 500,
              ok ? ("{\"ok\":true,\"message\":\"" + json_escape(st) + "\"}")
                 : ("{\"ok\":false,\"message\":\"" + json_escape(st) + "\"}"));
    return;
  }
  if (method == "POST" && path == "/api/cheats/sync") {
    std::string out;
    const bool ok = IPC_Client::get_instance(true).download_cheats(nullptr, nullptr, out);
    send_json(fd, ok ? 200 : 500,
              ok ? "{\"ok\":true,\"message\":\"Cheat sync started\"}"
                 : "{\"ok\":false,\"message\":\"Cheat sync failed\"}");
    return;
  }
  if (method == "POST" && path == "/api/games/launch") {
    std::string tid;
    if (!extract_json_string(body, "tid", tid) || !is_valid_tid(tid)) {
      send_json(fd, 400, "{\"ok\":false,\"message\":\"Invalid Title ID\"}");
      return;
    }
    const int rc = launch_app_by_tid(tid.c_str());
    send_json(fd, rc >= 0 ? 200 : 500,
              rc >= 0 ? "{\"ok\":true,\"message\":\"Launched\"}"
                      : "{\"ok\":false,\"message\":\"Launch failed\"}");
    return;
  }
  if (method == "POST" && path == "/api/tools/sprx") {
    std::string id, action;
    bool val = true;
    if (!extract_json_string(body, "id", id) ||
        !extract_json_string(body, "action", action)) {
      send_json(fd, 400, "{\"ok\":false,\"message\":\"Missing id or action\"}");
      return;
    }
    (void)extract_json_bool(body, "value", val);
    onion::sprx::SprxOperationResult res{};
    if (action == "enable")
      res = onion::daemon::sprx_plugins::set_enabled(id, val);
    else if (action == "auto")
      res = onion::daemon::sprx_plugins::set_auto_start(id, val);
    else
      res = onion::daemon::sprx_plugins::load_now(id);
    send_json(fd, res.success ? 200 : 500,
              res.success ? "{\"ok\":true}"
                          : ("{\"ok\":false,\"message\":\"" + json_escape(res.error) + "\"}"));
    return;
  }
  if (method == "POST" && path == "/api/config/raw") {
    std::string content;
    if (!extract_json_string(body, "content", content)) {
      send_json(fd, 400, "{\"ok\":false,\"message\":\"Missing content\"}");
      return;
    }
    const int out_fd = ::open("/data/OnionHEN/config.ini", O_WRONLY | O_CREAT | O_TRUNC, 0666);
    const bool ok = out_fd >= 0 && write_all_fd(out_fd, content.data(), content.size()) && (::close(out_fd) == 0);
    if (out_fd >= 0 && !ok)
      ::close(out_fd);
    if (ok)
      (void)load_settings(true);
    send_json(fd, ok ? 200 : 500, ok ? "{\"ok\":true}" : "{\"ok\":false}");
    return;
  }
  if (method == "GET" && path == "/api/saves/backups") {
    std::string json = "{\"ok\":true,\"backups\":[";
    bool first = true;
    struct BackupRoot { const char *root; const char *source; };
    const BackupRoot roots[] = {
      {"/mnt/usb0/OnionHEN/backups/savedata", "usb"},
      {"/mnt/usb0/ps5_savedata_backup", "usb"},
      {"/data/OnionHEN/backups/savedata", "local"},
    };
    for (const auto &br : roots) {
      DIR *ud = ::opendir(br.root);
      if (!ud) continue;
      struct dirent *ude = nullptr;
      while ((ude = ::readdir(ud)) != nullptr) {
        if (ude->d_name[0] == '.') continue;
        const std::string uid = ude->d_name;
        const std::string sd_dir = std::string(br.root) + "/" + uid + "/savedata";
        DIR *td = ::opendir(sd_dir.c_str());
        if (!td) continue;
        struct dirent *tde = nullptr;
        while ((tde = ::readdir(td)) != nullptr) {
          const std::string tid = tde->d_name;
          if (tid.size() != 9 || tid[0] == '.') continue;
          const std::string full = sd_dir + "/" + tid;
          struct stat st {};
          if (::stat(full.c_str(), &st) != 0 || !S_ISDIR(st.st_mode)) continue;
          const std::string meta_full = std::string(br.root) + "/" + uid + "/savedata_meta/" + tid;
          struct stat mst {};
          const bool has_meta = (::stat(meta_full.c_str(), &mst) == 0 && S_ISDIR(mst.st_mode));
          if (!first) json += ",";
          first = false;
          json += "{\"tid\":\"" + json_escape(tid) + "\",\"uid\":\"" + json_escape(uid) +
                  "\",\"source\":\"" + std::string(br.source) + "\",\"path\":\"" +
                  json_escape(full) + "\",\"meta_path\":\"" +
                  (has_meta ? json_escape(meta_full) : "") + "\",\"mtime\":" +
                  std::to_string(static_cast<long long>(st.st_mtime)) + "}";
        }
        ::closedir(td);
      }
      ::closedir(ud);
    }
    json += "]}";
    send_json(fd, 200, json);
    return;
  }
  if (method == "POST" && path == "/api/saves/restore") {
    std::string uid, tid, src_path, meta_path;
    if (!extract_json_string(body, "uid", uid) ||
        !extract_json_string(body, "tid", tid) ||
        !extract_json_string(body, "path", src_path) ||
        !is_safe_segment(uid) || !is_valid_tid(tid) || !is_safe_abs_path(src_path)) {
      send_json(fd, 400, "{\"ok\":false,\"message\":\"Invalid save restore parameters\"}");
      return;
    }
    (void)extract_json_string(body, "meta_path", meta_path);
    const std::string dst_sd = "/user/home/" + uid + "/savedata/" + tid;
    const std::string dst_md = "/user/home/" + uid + "/savedata_meta/" + tid;
    struct stat st {};
    if (::stat(dst_sd.c_str(), &st) == 0 && S_ISDIR(st.st_mode)) {
      const std::string snap = "/data/OnionHEN/backups/savedata/.pre_restore/" + uid + "/savedata/" + tid;
      mkdirs_for_parent(snap);
      (void)copy_recursive(dst_sd, snap, true, false);
    }
    mkdirs_for_parent(dst_sd);
    std::vector<FsTaskItem> items;
    items.push_back({src_path, dst_sd});
    if (!meta_path.empty() && is_safe_abs_path(meta_path)) {
      mkdirs_for_parent(dst_md);
      items.push_back({meta_path, dst_md});
    }
    int st_code = 200;
    std::string err;
    if (!start_fs_task("copy", true, std::move(items), false, st_code, err)) {
      send_json(fd, st_code, "{\"ok\":false,\"message\":\"" + json_escape(err) + "\"}");
      return;
    }
    send_json(fd, 200, "{\"ok\":true}");
    return;
  }
  if (method == "GET" && path == "/api/ps4mount/games") {
    int st_code = 200;
    std::string resp;
    if (!proxy_local_http(8770, "GET", "/api/games", "", st_code, resp)) {
      send_json(fd, 200, "{\"ok\":false,\"offline\":true,\"message\":\"ps4mount not running on :8770\"}");
      return;
    }
    send_json(fd, st_code, resp);
    return;
  }
  if (method == "POST" && path == "/api/ps4mount/action") {
    std::string endpoint;
    if (!extract_json_string(body, "endpoint", endpoint) ||
        (endpoint.rfind("/api/mount", 0) != 0 &&
         endpoint.rfind("/api/unmount", 0) != 0 &&
         endpoint.rfind("/api/rescan", 0) != 0 &&
         endpoint.rfind("/api/launch", 0) != 0 &&
         endpoint.rfind("/api/exclude", 0) != 0 &&
         endpoint.rfind("/api/include", 0) != 0)) {
      send_json(fd, 400, "{\"ok\":false,\"message\":\"Invalid ps4mount endpoint\"}");
      return;
    }
    int st_code = 200;
    std::string resp;
    if (!proxy_local_http(8770, "POST", endpoint, "", st_code, resp)) {
      send_json(fd, 502, "{\"ok\":false,\"offline\":true,\"message\":\"ps4mount not reachable\"}");
      return;
    }
    send_json(fd, st_code, resp.empty() ? "{\"ok\":true}" : resp);
    return;
  }
  if (method == "POST" && path == "/api/system/backup_db") {
    std::string dest_root;
    if (!extract_json_string(body, "dest", dest_root) || !is_safe_abs_path(dest_root))
      dest_root = "/data/OnionHEN/backups/db";
    std::vector<FsTaskItem> items;
    const char *dbs[] = {"/system_data/priv/mms/app.db", "/system_data/priv/mms/addcont.db"};
    for (const char *dbp : dbs) {
      struct stat st {};
      if (::stat(dbp, &st) == 0 && S_ISREG(st.st_mode)) {
        const char *bn = std::strrchr(dbp, '/');
        const std::string dst = dest_root + "/" + (bn ? bn + 1 : "db.bin");
        mkdirs_for_parent(dst);
        items.push_back({dbp, dst});
      }
    }
    if (items.empty()) {
      send_json(fd, 404, "{\"ok\":false,\"message\":\"No system DB files found\"}");
      return;
    }
    int st_code = 200;
    std::string err;
    if (!start_fs_task("copy", true, std::move(items), false, st_code, err)) {
      send_json(fd, st_code, "{\"ok\":false,\"message\":\"" + json_escape(err) + "\"}");
      return;
    }
    send_json(fd, 200, "{\"ok\":true,\"dest\":\"" + json_escape(dest_root) + "\"}");
    return;
  }
  if (method == "GET" && path == "/api/system/diag_zip") {
    handle_system_diag_zip(fd);
    return;
  }
  if (method == "POST" && path == "/api/cheats/import_url") {
    std::string url;
    if (!extract_json_string(body, "url", url) || url.rfind("http://", 0) != 0) {
      send_json(fd, 400, "{\"ok\":false,\"message\":\"Only http:// LAN URLs are supported\"}");
      return;
    }
    const size_t sl = url.find_last_of('/');
    std::string fname = (sl == std::string::npos) ? "cheat_pack.zip" : url.substr(sl + 1);
    const size_t qm = fname.find('?');
    if (qm != std::string::npos) fname.resize(qm);
    if (fname.empty() || !is_safe_segment(fname)) fname = "cheat_pack.zip";
    const bool is_zip = (fname.size() > 4 && fname.substr(fname.size() - 4) == ".zip");
    (void)::mkdir("/data/OnionHEN/cheats", 0777);
    (void)::mkdir("/data/OnionHEN/tmp", 0777);
    const std::string dl_path = is_zip ? "/data/OnionHEN/tmp/cheat_pack.zip" : ("/data/OnionHEN/cheats/" + fname);
    std::string err;
    if (!download_http_pkg(url, dl_path, err, false)) {
      send_json(fd, 500, "{\"ok\":false,\"message\":\"" + json_escape(err) + "\"}");
      return;
    }
    if (is_zip) {
      int cnt = 0;
      const bool uok = unzip_archive(dl_path, "/data/OnionHEN/cheats", cnt, err, false);
      (void)::unlink(dl_path.c_str());
      if (!uok) {
        send_json(fd, 500, "{\"ok\":false,\"message\":\"" + json_escape(err) + "\"}");
        return;
      }
      send_json(fd, 200, "{\"ok\":true,\"extracted\":" + std::to_string(cnt) + "}");
      return;
    }
    send_json(fd, 200, "{\"ok\":true,\"saved\":\"" + json_escape(dl_path) + "\"}");
    return;
  }
  if (method == "POST" && path == "/api/cheats/import_file") {
    std::string src_path;
    if (!extract_json_string(body, "path", src_path) || !is_safe_abs_path(src_path)) {
      send_json(fd, 400, "{\"ok\":false,\"message\":\"Invalid path\"}");
      return;
    }
    (void)::mkdir("/data/OnionHEN/cheats", 0777);
    const bool is_zip = (src_path.size() > 4 && src_path.substr(src_path.size() - 4) == ".zip");
    std::string err;
    if (is_zip) {
      int cnt = 0;
      if (!unzip_archive(src_path, "/data/OnionHEN/cheats", cnt, err, false)) {
        send_json(fd, 500, "{\"ok\":false,\"message\":\"" + json_escape(err) + "\"}");
        return;
      }
      send_json(fd, 200, "{\"ok\":true,\"extracted\":" + std::to_string(cnt) + "}");
      return;
    }
    const size_t sl = src_path.find_last_of('/');
    const std::string fname = (sl == std::string::npos) ? "cheat.json" : src_path.substr(sl + 1);
    if (!is_safe_segment(fname)) {
      send_json(fd, 400, "{\"ok\":false,\"message\":\"Invalid filename\"}");
      return;
    }
    const std::string dst = "/data/OnionHEN/cheats/" + fname;
    if (!copy_recursive(src_path, dst, true, false)) {
      send_json(fd, 500, "{\"ok\":false,\"message\":\"Failed to copy cheat file\"}");
      return;
    }
    send_json(fd, 200, "{\"ok\":true,\"saved\":\"" + json_escape(dst) + "\"}");
    return;
  }
  if (method == "POST" && path == "/api/system/restore_db") {
    std::string src_dir;
    if (!extract_json_string(body, "src", src_dir) || !is_safe_abs_path(src_dir))
      src_dir = "/data/OnionHEN/backups/db";
    std::vector<FsTaskItem> items;
    const char *dbs[] = {"app.db", "addcont.db"};
    for (const char *name : dbs) {
      const std::string sp = src_dir + "/" + name;
      struct stat st {};
      if (::stat(sp.c_str(), &st) == 0 && S_ISREG(st.st_mode)) {
        items.push_back({sp, std::string("/system_data/priv/mms/") + name});
      }
    }
    if (items.empty()) {
      send_json(fd, 404, "{\"ok\":false,\"message\":\"No DB backup found in " + json_escape(src_dir) + "\"}");
      return;
    }
    int st_code = 200;
    std::string err;
    if (!start_fs_task("copy", true, std::move(items), false, st_code, err)) {
      send_json(fd, st_code, "{\"ok\":false,\"message\":\"" + json_escape(err) + "\"}");
      return;
    }
    send_json(fd, 200, "{\"ok\":true}");
    return;
  }
  if (method == "POST" && path == "/api/system/clean_tmp") {
    uint64_t freed = 0;
    const char *dirs[] = {"/data/OnionHEN/tmp"};
    for (const char *dpath : dirs) {
      DIR *d = ::opendir(dpath);
      if (!d) continue;
      struct dirent *de = nullptr;
      while ((de = ::readdir(d)) != nullptr) {
        if (std::strcmp(de->d_name, ".") == 0 || std::strcmp(de->d_name, "..") == 0)
          continue;
        const std::string fp = std::string(dpath) + "/" + de->d_name;
        struct stat st {};
        if (::lstat(fp.c_str(), &st) == 0) {
          freed += static_cast<uint64_t>(st.st_size);
          (void)remove_recursive(fp, false);
        }
      }
      ::closedir(d);
    }
    send_json(fd, 200, "{\"ok\":true,\"freed\":" + std::to_string(freed) + "}");
    return;
  }
  if (method == "POST" && path == "/api/tools/notify") {
    std::string msg;
    if (!extract_json_string(body, "message", msg) || msg.empty()) {
      send_json(fd, 400, "{\"ok\":false,\"message\":\"Missing message\"}");
      return;
    }
    onion_notify(true, "%s", msg.c_str());
    send_json(fd, 200, "{\"ok\":true}");
    return;
  }
  if (method == "GET" && path == "/api/media/list") {
    struct MediaItem {
      std::string name;
      std::string path;
      std::string type;
      uint64_t size = 0;
      long long mtime = 0;
    };
    std::vector<MediaItem> list;
    auto scan_media = [&](auto &self, const std::string &dir_path, const char *kind, int depth) -> void {
      if (depth > 4 || list.size() >= 300) return;
      DIR *d = ::opendir(dir_path.c_str());
      if (!d) return;
      struct dirent *de = nullptr;
      while ((de = ::readdir(d)) != nullptr && list.size() < 300) {
        if (de->d_name[0] == '.') continue;
        const std::string full = dir_path + "/" + de->d_name;
        struct stat st {};
        if (::stat(full.c_str(), &st) != 0) continue;
        if (S_ISDIR(st.st_mode)) {
          self(self, full, kind, depth + 1);
        } else if (S_ISREG(st.st_mode)) {
          const std::string nm = de->d_name;
          const size_t dot = nm.find_last_of('.');
          if (dot == std::string::npos) continue;
          std::string ext = nm.substr(dot);
          for (char &c : ext) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
          const bool ok_ext = (std::strcmp(kind, "photo") == 0)
              ? (ext == ".jpg" || ext == ".jpeg" || ext == ".png")
              : (ext == ".mp4" || ext == ".webm");
          if (ok_ext) {
            list.push_back({nm, full, kind, static_cast<uint64_t>(st.st_size),
                            static_cast<long long>(st.st_mtime)});
          }
        }
      }
      ::closedir(d);
    };
    scan_media(scan_media, "/user/av_contents/photo", "photo", 0);
    scan_media(scan_media, "/user/av_contents/video", "video", 0);
    std::sort(list.begin(), list.end(), [](const MediaItem &a, const MediaItem &b) {
      return a.mtime > b.mtime;
    });
    std::string json = "{\"ok\":true,\"items\":[";
    for (size_t i = 0; i < list.size(); ++i) {
      if (i > 0) json += ",";
      json += "{\"name\":\"" + json_escape(list[i].name) + "\",\"path\":\"" +
              json_escape(list[i].path) + "\",\"type\":\"" + list[i].type +
              "\",\"size\":" + std::to_string(list[i].size) +
              ",\"mtime\":" + std::to_string(list[i].mtime) + "}";
    }
    json += "]}";
    send_json(fd, 200, json);
    return;
  }
  if (method == "POST" && path == "/api/media/zip") {
    cJSON *root = cJSON_Parse(body.c_str());
    const cJSON *paths = root ? cJSON_GetObjectItemCaseSensitive(root, "paths") : nullptr;
    if (!paths || !cJSON_IsArray(paths) || cJSON_GetArraySize(paths) <= 0) {
      if (root) cJSON_Delete(root);
      send_json(fd, 400, "{\"ok\":false,\"message\":\"No media paths selected\"}");
      return;
    }
    static std::atomic<uint64_t> g_mzip_seq{0};
    (void)::mkdir("/data/OnionHEN/tmp", 0777);
    const std::string zpath = "/data/OnionHEN/tmp/media_" +
                              std::to_string(g_mzip_seq.fetch_add(1, std::memory_order_relaxed)) + ".zip";
    mz_zip_archive za{};
    if (!mz_zip_writer_init_file(&za, zpath.c_str(), 0)) {
      cJSON_Delete(root);
      send_json(fd, 500, "{\"ok\":false,\"message\":\"Cannot create zip\"}");
      return;
    }
    int added = 0;
    const int n = cJSON_GetArraySize(paths);
    for (int i = 0; i < n; ++i) {
      const cJSON *it = cJSON_GetArrayItem(paths, i);
      if (!it || !cJSON_IsString(it) || !it->valuestring) continue;
      const std::string fp = it->valuestring;
      if (!is_safe_abs_path(fp)) continue;
      const size_t sl = fp.find_last_of('/');
      const std::string bn = (sl == std::string::npos) ? fp : fp.substr(sl + 1);
      if (mz_zip_writer_add_file(&za, bn.c_str(), fp.c_str(), nullptr, 0, MZ_NO_COMPRESSION))
        ++added;
    }
    const bool ok = added > 0 && mz_zip_writer_finalize_archive(&za);
    mz_zip_writer_end(&za);
    cJSON_Delete(root);
    if (!ok) {
      (void)::unlink(zpath.c_str());
      send_json(fd, 500, "{\"ok\":false,\"message\":\"Failed to pack media zip\"}");
      return;
    }
    send_json(fd, 200, "{\"ok\":true,\"path\":\"" + json_escape(zpath) + "\",\"count\":" + std::to_string(added) + "}");
    return;
  }
  if (method == "GET" && path == "/api/fs/hex") {
    const std::string fpath = query_param(query, "path");
    const std::string off_s = query_param(query, "offset");
    if (!is_safe_abs_path(fpath)) {
      send_json(fd, 400, "{\"ok\":false,\"message\":\"Invalid path\"}");
      return;
    }
    struct stat st {};
    if (::stat(fpath.c_str(), &st) != 0 || !S_ISREG(st.st_mode)) {
      send_json(fd, 404, "{\"ok\":false,\"message\":\"File not found\"}");
      return;
    }
    const uint64_t fsz = static_cast<uint64_t>(st.st_size);
    const uint64_t off = off_s.empty() ? 0ULL : std::strtoull(off_s.c_str(), nullptr, 10);
    const size_t want = (off < fsz) ? static_cast<size_t>(std::min<uint64_t>(4096ULL, fsz - off)) : 0u;
    std::vector<uint8_t> buf(want);
    if (want > 0) {
      const int in_fd = ::open(fpath.c_str(), O_RDONLY);
      if (in_fd < 0 || !read_at(in_fd, off, buf.data(), want)) {
        if (in_fd >= 0) ::close(in_fd);
        send_json(fd, 500, "{\"ok\":false,\"message\":\"Read failed\"}");
        return;
      }
      ::close(in_fd);
    }
    static const char kHex[] = "0123456789abcdef";
    std::string hex;
    hex.reserve(want * 2);
    for (uint8_t b : buf) {
      hex.push_back(kHex[b >> 4]);
      hex.push_back(kHex[b & 0xF]);
    }
    send_json(fd, 200,
              "{\"ok\":true,\"size\":" + std::to_string(fsz) +
                  ",\"offset\":" + std::to_string(off) +
                  ",\"hex\":\"" + hex + "\"}");
    return;
  }
  if (method == "GET" && path == "/api/trophies/list") {
    std::string json = "{\"ok\":true,\"trophies\":[";
    bool first = true;
    DIR *hd = ::opendir("/user/home");
    if (hd) {
      struct dirent *hde = nullptr;
      while ((hde = ::readdir(hd)) != nullptr) {
        if (hde->d_name[0] == '.') continue;
        const std::string uid = hde->d_name;
        const char *sub_names[] = {"trophy2", "trophy"};
        for (const char *sn : sub_names) {
          const std::string base = "/user/home/" + uid + "/" + sn;
          DIR *td = ::opendir(base.c_str());
          if (!td) continue;
          struct dirent *tde = nullptr;
          while ((tde = ::readdir(td)) != nullptr) {
            if (tde->d_name[0] == '.') continue;
            const std::string nm = tde->d_name;
            const std::string full = base + "/" + nm;
            struct stat st {};
            if (::stat(full.c_str(), &st) != 0) continue;
            if (!first) json += ",";
            first = false;
            json += "{\"uid\":\"" + json_escape(uid) + "\",\"kind\":\"" +
                    std::string(sn) + "\",\"name\":\"" + json_escape(nm) +
                    "\",\"path\":\"" + json_escape(full) + "\"}";
          }
          ::closedir(td);
        }
      }
      ::closedir(hd);
    }
    json += "]}";
    send_json(fd, 200, json);
    return;
  }
  if (method == "POST" && path == "/api/trophies/backup") {
    std::string dest_root;
    if (!extract_json_string(body, "dest", dest_root) || !is_safe_abs_path(dest_root))
      dest_root = "/data/OnionHEN/backups/trophies";
    std::vector<FsTaskItem> items;
    DIR *hd = ::opendir("/user/home");
    if (hd) {
      struct dirent *de = nullptr;
      while ((de = ::readdir(hd)) != nullptr) {
        if (de->d_name[0] == '.') continue;
        const char *sub_names[] = {"trophy2", "trophy"};
        for (const char *sn : sub_names) {
          const std::string src = std::string("/user/home/") + de->d_name + "/" + sn;
          struct stat st {};
          if (::stat(src.c_str(), &st) == 0 && S_ISDIR(st.st_mode)) {
            const std::string dst = dest_root + "/" + de->d_name + "/" + sn;
            mkdirs_for_parent(dst);
            items.push_back({src, dst});
          }
        }
      }
      ::closedir(hd);
    }
    if (items.empty()) {
      send_json(fd, 404, "{\"ok\":false,\"message\":\"No trophy directories found\"}");
      return;
    }
    int st_code = 200;
    std::string err;
    if (!start_fs_task("copy", true, std::move(items), false, st_code, err)) {
      send_json(fd, st_code, "{\"ok\":false,\"message\":\"" + json_escape(err) + "\"}");
      return;
    }
    send_json(fd, 200, "{\"ok\":true,\"dest\":\"" + json_escape(dest_root) + "\"}");
    return;
  }
  if (method == "POST" && path == "/api/system/shutdown_stack") {
    send_json(fd, 200, "{\"ok\":true,\"message\":\"Stopping OnionHEN stack...\"}");
    daemon_request_stack_shutdown();
    return;
  }
  if (method == "GET" && path == "/api/stats.json") {
    handle_info(fd);
    return;
  }
  if (method == "GET" && path == "/metrics") {
    int cpu_t = 0, soc_t = 0;
    (void)sceKernelGetCpuTemperature(&cpu_t);
    (void)sceKernelGetSocSensorTemperature(0, &soc_t);
    std::string gtid;
    int gappid = 0;
    const bool has_game = get_running_app_tid(gtid, gappid);
    OnionFpsSample fps_s{};
    const int fps_v = (onion_fps_read(&fps_s) == 0 && fps_s.valid != 0)
                          ? static_cast<int>(fps_s.fps + 0.5f)
                          : 0;
    struct statvfs sv_d {}, sv_u {};
    const uint64_t df = (::statvfs("/data", &sv_d) == 0) ? static_cast<uint64_t>(sv_d.f_bavail) * sv_d.f_frsize : 0;
    const uint64_t uf = (::statvfs("/user", &sv_u) == 0) ? static_cast<uint64_t>(sv_u.f_bavail) * sv_u.f_frsize : 0;
    const long long up = g_start_time > 0 ? static_cast<long long>(std::time(nullptr) - g_start_time) : 0LL;
    std::string out =
        "# TYPE onionhen_cpu_temp_celsius gauge\nonionhen_cpu_temp_celsius " + std::to_string(cpu_t) + "\n"
        "# TYPE onionhen_soc_temp_celsius gauge\nonionhen_soc_temp_celsius " + std::to_string(soc_t) + "\n"
        "# TYPE onionhen_fps gauge\nonionhen_fps " + std::to_string(fps_v) + "\n"
        "# TYPE onionhen_game_running gauge\nonionhen_game_running " + std::string(has_game ? "1" : "0") + "\n"
        "# TYPE onionhen_data_free_bytes gauge\nonionhen_data_free_bytes " + std::to_string(df) + "\n"
        "# TYPE onionhen_user_free_bytes gauge\nonionhen_user_free_bytes " + std::to_string(uf) + "\n"
        "# TYPE onionhen_uptime_seconds counter\nonionhen_uptime_seconds " + std::to_string(up) + "\n"
        "# TYPE onionhen_ps4mount_active gauge\nonionhen_ps4mount_active " + std::string(is_port_open_local(8770) ? "1" : "0") + "\n";
    send_response(fd, 200, "OK", "text/plain; version=0.0.4; charset=utf-8", out.data(), out.size());
    return;
  }
  if (method == "GET" && path == "/api/system/speedtest_dl") {
    const std::string mb_s = query_param(query, "mb");
    uint64_t mb = mb_s.empty() ? 16ULL : std::strtoull(mb_s.c_str(), nullptr, 10);
    if (mb < 1ULL) mb = 1ULL;
    if (mb > 64ULL) mb = 64ULL;
    const uint64_t total = mb * 1024ULL * 1024ULL;
    char hdr[256];
    const int hn = std::snprintf(
        hdr, sizeof(hdr),
        "HTTP/1.1 200 OK\r\nContent-Type: application/octet-stream\r\n"
        "Content-Length: %llu\r\nCache-Control: no-store\r\n"
        "Connection: close\r\nAccess-Control-Allow-Origin: *\r\n\r\n",
        static_cast<unsigned long long>(total));
    if (hn > 0 && !write_all_fd(fd, hdr, static_cast<size_t>(hn)))
      return;
    std::vector<char> buf(kIoBufBytes, 'O');
    uint64_t rem = total;
    while (rem > 0) {
      const size_t chunk = rem > buf.size() ? buf.size() : static_cast<size_t>(rem);
      size_t off = 0;
      while (off < chunk) {
        const ssize_t w = send(fd, buf.data() + off, chunk - off, 0);
        if (w <= 0) return;
        off += static_cast<size_t>(w);
      }
      rem -= chunk;
    }
    return;
  }
  if (method == "GET" && path == "/api/system/mounts") {
    const char *cands[] = {"/", "/data", "/user", "/system", "/system_ex",
                           "/mnt/usb0", "/mnt/usb1", "/mnt/ext0", "/mnt/ext1"};
    struct stat st_mnt {};
    const bool has_mnt = (::stat("/mnt", &st_mnt) == 0);
    std::string json = "{\"ok\":true,\"mounts\":[";
    bool first = true;
    for (const char *mp : cands) {
      struct stat st {};
      if (::stat(mp, &st) != 0 || !S_ISDIR(st.st_mode))
        continue;
      if (std::strncmp(mp, "/mnt/", 5) == 0 && has_mnt && st.st_dev == st_mnt.st_dev)
        continue;
      struct statvfs sv {};
      if (::statvfs(mp, &sv) != 0 || sv.f_blocks == 0)
        continue;
      const uint64_t tot = static_cast<uint64_t>(sv.f_blocks) * sv.f_frsize;
      const uint64_t avail = static_cast<uint64_t>(sv.f_bavail) * sv.f_frsize;
      if (!first) json += ",";
      first = false;
      json += "{\"path\":\"" + std::string(mp) + "\",\"total\":" +
              std::to_string(tot) + ",\"free\":" + std::to_string(avail) + "}";
    }
    json += "]}";
    send_json(fd, 200, json);
    return;
  }
  if (method == "GET" && path == "/api/fs/search") {
    const std::string root = query_param(query, "root");
    const std::string q_raw = query_param(query, "q");
    const std::string min_mb_s = query_param(query, "min_mb");
    if (!is_safe_abs_path(root)) {
      send_json(fd, 400, "{\"ok\":false,\"message\":\"Invalid root\"}");
      return;
    }
    std::string q = q_raw;
    for (char &c : q) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    const uint64_t min_bytes = min_mb_s.empty() ? 0ULL : std::strtoull(min_mb_s.c_str(), nullptr, 10) * 1024ULL * 1024ULL;
    std::string json = "{\"ok\":true,\"items\":[";
    bool first = true;
    size_t count = 0;
    auto walk = [&](auto &self, const std::string &dir_p, int depth) -> void {
      if (depth > 6 || count >= 150) return;
      DIR *d = ::opendir(dir_p.c_str());
      if (!d) return;
      struct dirent *de = nullptr;
      while ((de = ::readdir(d)) != nullptr && count < 150) {
        if (std::strcmp(de->d_name, ".") == 0 || std::strcmp(de->d_name, "..") == 0)
          continue;
        const std::string full = (dir_p == "/" ? "/" : dir_p + "/") + de->d_name;
        if (full == "/dev" || full == "/proc") continue;
        struct stat st {};
        if (::lstat(full.c_str(), &st) != 0 || S_ISLNK(st.st_mode)) continue;
        const bool is_dir = S_ISDIR(st.st_mode);
        const uint64_t sz = is_dir ? 0ULL : static_cast<uint64_t>(st.st_size);
        std::string nm_l = de->d_name;
        for (char &c : nm_l) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
        const bool match_q = q.empty() || (nm_l.find(q) != std::string::npos);
        const bool match_sz = (min_bytes == 0ULL) || (!is_dir && sz >= min_bytes);
        if (match_q && match_sz && (!q.empty() || min_bytes > 0ULL)) {
          if (!first) json += ",";
          first = false;
          ++count;
          json += "{\"name\":\"" + json_escape(de->d_name) + "\",\"path\":\"" +
                  json_escape(full) + "\",\"size\":" + std::to_string(sz) +
                  ",\"dir\":" + (is_dir ? "true" : "false") + "}";
        }
        if (is_dir) self(self, full, depth + 1);
      }
      ::closedir(d);
    };
    walk(walk, root, 0);
    json += "]}";
    send_json(fd, 200, json);
    return;
  }
  if (method == "POST" && path == "/api/store/fetch") {
    std::string url;
    if (!extract_json_string(body, "url", url) || url.rfind("http://", 0) != 0) {
      send_json(fd, 400, "{\"ok\":false,\"message\":\"Only http:// LAN feed URLs are supported\"}");
      return;
    }
    static std::atomic<uint64_t> g_feed_seq{0};
    (void)::mkdir("/data/OnionHEN/tmp", 0777);
    const std::string tmp_p = "/data/OnionHEN/tmp/feed_" +
                              std::to_string(g_feed_seq.fetch_add(1, std::memory_order_relaxed)) + ".json";
    std::string err;
    if (!download_http_pkg(url, tmp_p, err, false)) {
      (void)::unlink(tmp_p.c_str());
      send_json(fd, 500, "{\"ok\":false,\"message\":\"" + json_escape(err) + "\"}");
      return;
    }
    struct stat st {};
    std::string raw;
    if (::stat(tmp_p.c_str(), &st) == 0 && S_ISREG(st.st_mode) && st.st_size <= 2 * 1024 * 1024) {
      const int ffd = ::open(tmp_p.c_str(), O_RDONLY);
      if (ffd >= 0) {
        raw.resize(static_cast<size_t>(st.st_size));
        if (!raw.empty() && !read_at(ffd, 0, raw.data(), raw.size()))
          raw.clear();
        ::close(ffd);
      }
    }
    (void)::unlink(tmp_p.c_str());
    if (raw.empty()) {
      send_json(fd, 500, "{\"ok\":false,\"message\":\"Feed empty or too large\"}");
      return;
    }
    send_json(fd, 200, raw);
    return;
  }

  send_json(fd, 404, "{\"ok\":false,\"message\":\"Not found\"}");
}

void *client_worker(void *arg) {
  const int cfd = static_cast<int>(reinterpret_cast<intptr_t>(arg));
  tune_socket(cfd);
  handle_client(cfd);
  close(cfd);
  g_active_conns.fetch_sub(1, std::memory_order_acq_rel);
  return nullptr;
}

void *server_loop(void *) {
  while (g_running.load(std::memory_order_acquire)) {
    const int lfd = g_listen_fd.load(std::memory_order_acquire);
    if (lfd < 0)
      break;
    struct pollfd pfd {lfd, POLLIN, 0};
    const int prc = poll(&pfd, 1, 250);
    if (prc <= 0)
      continue;
    const int cfd = accept(lfd, nullptr, nullptr);
    if (cfd < 0)
      continue;
    if (g_active_conns.load(std::memory_order_acquire) >= kMaxActiveConns) {
      send_json(cfd, 503, "{\"ok\":false,\"message\":\"Server busy\"}");
      close(cfd);
      continue;
    }
    g_active_conns.fetch_add(1, std::memory_order_acq_rel);
    pthread_t ct{};
    pthread_attr_t attr{};
    pthread_attr_init(&attr);
    pthread_attr_setdetachstate(&attr, PTHREAD_CREATE_DETACHED);
    if (pthread_create(&ct, &attr, client_worker,
                       reinterpret_cast<void *>(static_cast<intptr_t>(cfd))) != 0) {
      g_active_conns.fetch_sub(1, std::memory_order_acq_rel);
      tune_socket(cfd);
      handle_client(cfd);
      close(cfd);
    }
    pthread_attr_destroy(&attr);
  }
  return nullptr;
}

} // namespace

bool start() noexcept {
  if (g_running.load(std::memory_order_acquire))
    return true;
  g_start_time = std::time(nullptr);

  const int fd = socket(AF_INET, SOCK_STREAM, 0);
  if (fd < 0)
    return false;
  int yes = 1;
  (void)setsockopt(fd, SOL_SOCKET, SO_REUSEADDR, &yes, sizeof(yes));

  struct sockaddr_in addr {};
  addr.sin_family = AF_INET;
  addr.sin_port = htons(static_cast<uint16_t>(kDefaultPort));
  addr.sin_addr.s_addr = htonl(INADDR_ANY);
  if (bind(fd, reinterpret_cast<struct sockaddr *>(&addr), sizeof(addr)) != 0 ||
      listen(fd, 8) != 0) {
    LOG_WARN("[remote-pkg] HTTP bind/listen failed on :%d errno=%d",
             kDefaultPort, errno);
    close(fd);
    return false;
  }

  g_listen_fd.store(fd, std::memory_order_release);
  g_running.store(true, std::memory_order_release);
  if (pthread_create(&g_thread, nullptr, server_loop, nullptr) != 0) {
    g_running.store(false, std::memory_order_release);
    g_listen_fd.store(-1, std::memory_order_release);
    close(fd);
    return false;
  }
  g_thread_started = true;
  LOG_INFO("[remote-pkg] Web UI listening on http://0.0.0.0:%d/", kDefaultPort);
  return true;
}

void stop() noexcept {
  g_running.store(false, std::memory_order_release);
  const int fd = g_listen_fd.exchange(-1, std::memory_order_acq_rel);
  if (fd >= 0) {
    (void)shutdown(fd, SHUT_RDWR);
    close(fd);
  }
  if (g_thread_started) {
    pthread_join(g_thread, nullptr);
    g_thread_started = false;
  }
}

} // namespace onion::daemon::remote_pkg_http
