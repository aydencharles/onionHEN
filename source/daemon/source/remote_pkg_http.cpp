/* Copyright (C) 2026 OnionHEN
 *
 * Lightweight HTTP server (:9080) for Remote PKG Upload/Install and Web UI
 * customization from any phone or PC browser on the local network.
 */
#include "remote_pkg_http.hpp"

#include "daemon_ops.hpp"
#include "globalconf.hpp"
#include "plugin_ui_bridge_server.hpp"

#include <onion/log.h>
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

namespace onion::daemon::remote_pkg_http {
namespace {

constexpr const char *kPkgStageDir = "/data/OnionHEN/pkgs";
constexpr size_t kIoBufBytes = 1024 * 1024;
constexpr size_t kMaxHeaderBytes = 16 * 1024;
constexpr size_t kMaxApiBodyBytes = 1024 * 1024;
constexpr size_t kMaxTextEditBytes = 512 * 1024;
constexpr int kMaxActiveConns = 16;

std::atomic<bool> g_running{false};
std::atomic<int> g_listen_fd{-1};
std::atomic<int> g_active_conns{0};
pthread_t g_thread{};
bool g_thread_started = false;

void tune_socket(int s) {
  int yes = 1;
  (void)setsockopt(s, IPPROTO_TCP, TCP_NODELAY, &yes, sizeof(yes));
  int buf_sz = static_cast<int>(kIoBufBytes);
  (void)setsockopt(s, SOL_SOCKET, SO_RCVBUF, &buf_sz, sizeof(buf_sz));
  (void)setsockopt(s, SOL_SOCKET, SO_SNDBUF, &buf_sz, sizeof(buf_sz));
  struct timeval tv {};
  tv.tv_sec = 30;
  tv.tv_usec = 0;
  (void)setsockopt(s, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));
  (void)setsockopt(s, SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof(tv));
}

const char kIndexHtml[] = R"HTML(<!DOCTYPE html>
<html lang="en">
<head>
<meta charset="utf-8">
<meta name="viewport" content="width=device-width,initial-scale=1,maximum-scale=1">
<title>OnionHEN Studio • Remote PKG &amp; Control</title>
<style>
:root{
  --bg:#0b0f17;--panel:rgba(18,24,38,.84);--panel2:rgba(26,34,54,.72);
  --border:rgba(255,255,255,.09);--text:#eef2ff;--muted:#94a3b8;
  --accent:#38bdf8;--accent2:#818cf8;--ok:#22c55e;--warn:#f59e0b;--err:#ef4444;
  --pad:18px;--gap:16px;--rad:16px;
}
[data-theme="crimson"]{--accent:#fb7185;--accent2:#f43f5e;}
[data-theme="emerald"]{--accent:#34d399;--accent2:#10b981;}
[data-theme="amber"]{--accent:#fbbf24;--accent2:#f59e0b;}
[data-theme="violet"]{--accent:#c084fc;--accent2:#8b5cf6;}
[data-density="compact"]{--pad:12px;--gap:10px;--rad:12px;}
*{box-sizing:border-box}
body{
  margin:0;min-height:100vh;color:var(--text);
  font-family:-apple-system,BlinkMacSystemFont,"Segoe UI",Roboto,sans-serif;
  background:radial-gradient(1200px 600px at 10% -10%,rgba(56,189,248,.16),transparent 60%),
             radial-gradient(900px 500px at 95% 0%,rgba(129,140,248,.14),transparent 55%),
             var(--bg);
}
.wrap{max-width:980px;margin:0 auto;padding:20px 16px 48px}
.top{display:flex;flex-wrap:wrap;align-items:center;justify-content:space-between;gap:12px;margin-bottom:20px}
.brand{display:flex;align-items:center;gap:12px}
.logo{
  width:42px;height:42px;border-radius:12px;display:grid;place-items:center;font-weight:800;
  background:linear-gradient(135deg,var(--accent),var(--accent2));color:#06101c;font-size:18px;
  box-shadow:0 8px 24px rgba(0,0,0,.35);
}
.title{font-size:20px;font-weight:700;letter-spacing:-.2px}
.sub{font-size:12px;color:var(--muted)}
.pills{display:flex;gap:8px;flex-wrap:wrap}
.pill{
  font-size:12px;padding:6px 10px;border-radius:999px;background:var(--panel);
  border:1px solid var(--border);color:var(--muted)
}
.pill b{color:var(--text)}
.tabs{display:flex;gap:8px;margin-bottom:18px;flex-wrap:wrap}
.tab{
  border:1px solid var(--border);background:var(--panel);color:var(--muted);
  padding:9px 15px;border-radius:11px;cursor:pointer;font-weight:600;font-size:13px;
  transition:.18s ease;
}
.tab.active{background:linear-gradient(135deg,var(--accent),var(--accent2));color:#07111e;border-color:transparent}
.grid{display:grid;grid-template-columns:1fr;gap:var(--gap)}
@media(min-width:760px){.grid.two{grid-template-columns:1.15fr .85fr}}
.card{
  background:var(--panel);backdrop-filter:blur(14px);border:1px solid var(--border);
  border-radius:var(--rad);padding:var(--pad);box-shadow:0 12px 32px rgba(0,0,0,.28);
}
.card h2{margin:0 0 12px;font-size:15px;display:flex;align-items:center;justify-content:space-between}
.drop{
  border:2px dashed rgba(255,255,255,.18);border-radius:14px;padding:28px 16px;text-align:center;
  cursor:pointer;transition:.2s;background:var(--panel2);
}
.drop.over{border-color:var(--accent);transform:scale(1.01)}
.drop p{margin:6px 0 0;font-size:12px;color:var(--muted)}
.btn{
  border:0;border-radius:10px;padding:10px 14px;font-weight:600;font-size:13px;cursor:pointer;
  background:linear-gradient(135deg,var(--accent),var(--accent2));color:#07111e;transition:.15s;
}
.btn:disabled{opacity:.45;cursor:not-allowed}
.btn.sec{background:rgba(255,255,255,.08);color:var(--text);border:1px solid var(--border)}
.btn.danger{background:rgba(239,68,68,.16);color:#fca5a5;border:1px solid rgba(239,68,68,.3)}
.row{display:flex;gap:10px;align-items:center;flex-wrap:wrap}
input[type=text],input[type=url]{
  width:100%;padding:10px 12px;border-radius:10px;border:1px solid var(--border);
  background:rgba(8,12,20,.75);color:var(--text);font-size:13px;outline:none;
}
input[type=text]:focus,input[type=url]:focus{border-color:var(--accent)}
.bar{height:10px;border-radius:999px;background:rgba(255,255,255,.08);overflow:hidden;margin:10px 0 6px}
.bar>i{display:block;height:100%;width:0%;background:linear-gradient(90deg,var(--accent),var(--accent2));transition:width .15s}
.list{display:flex;flex-direction:column;gap:8px;max-height:360px;overflow:auto}
.item{
  display:flex;align-items:center;justify-content:space-between;gap:10px;
  padding:10px 12px;border-radius:12px;background:var(--panel2);border:1px solid var(--border);
}
.item .name{font-size:13px;font-weight:600;word-break:break-all}
.item .meta{font-size:11px;color:var(--muted)}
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
.hidden{display:none!important}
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
      <div class="pill">Free <b id="freeSpace">--</b></div>
      <div class="pill">ShellUI <b id="bridgeState">--</b></div>
    </div>
  </div>

  <div class="tabs">
    <button class="tab active" data-tab="pkg">Remote PKG</button>
    <button class="tab" data-tab="fm">File Manager</button>
    <button class="tab" data-tab="cfg">Console Settings</button>
    <button class="tab" data-tab="ui">Customize UI</button>
  </div>

  <div id="tab-pkg" class="grid two">
    <div class="card">
      <h2>Upload &amp; Install PKG</h2>
      <div class="drop" id="dropZone">
        <strong>Tap to choose .pkg or drag &amp; drop here</strong>
        <p>Streams directly to /data/OnionHEN/pkgs on your PS5</p>
        <input id="fileInput" type="file" accept=".pkg" class="hidden">
      </div>
      <div class="row" style="margin-top:12px;justify-content:space-between">
        <label style="font-size:13px;display:flex;align-items:center;gap:6px">
          <input type="checkbox" id="autoInstall" checked> Auto-install after upload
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
    </div>

    <div class="card">
      <h2>Staged PKGs <button class="btn sec" style="padding:5px 10px;font-size:12px" id="refreshBtn">Refresh</button></h2>
      <div class="bar" style="height:7px"><i id="diskBar"></i></div>
      <div class="sub" id="diskLabel" style="margin-bottom:10px">/data storage</div>
      <div class="list" id="pkgList"></div>
    </div>
  </div>

  <div id="tab-fm" class="grid hidden">
    <div class="card">
      <h2>PS5 File Manager <span class="sub" id="fmClipStat">Clipboard empty</span></h2>
      <div class="row" id="fmRoots" style="margin-bottom:10px"></div>
      <div class="row" style="margin-bottom:10px">
        <button class="btn sec" id="fmUpBtn">.. Up</button>
        <input id="fmPath" type="text" value="/data" style="flex:1;min-width:180px">
        <button class="btn" id="fmGoBtn">Go</button>
        <button class="btn sec" id="fmMkdirBtn">+ Folder</button>
        <button class="btn sec" id="fmPasteBtn" disabled>Paste</button>
        <button class="btn sec" id="fmUpFileBtn">Upload</button>
        <input id="fmFileInput" type="file" multiple class="hidden">
      </div>
      <div class="row" style="margin-bottom:10px">
        <input id="fmSearch" type="text" placeholder="Filter files in current folder...">
      </div>
      <div class="list" id="fmList" style="max-height:460px"></div>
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
      <div class="switch"><span>Display Title IDs on Home</span><input type="checkbox" id="cfgTids"></div>
      <div class="switch"><span>Game Monitor Overlay</span><input type="checkbox" id="cfgOverlay"></div>
      <div class="switch"><span>App Jailbreak Listener</span><input type="checkbox" id="cfgAppJb"></div>
      <div class="row" style="margin-top:14px;justify-content:flex-end">
        <button class="btn" id="saveCfgBtn">Save Settings</button>
      </div>
    </div>
  </div>

  <div id="tab-ui" class="grid hidden">
    <div class="card">
      <h2>Web UI Customization</h2>
      <div class="switch">
        <span>Accent Theme</span>
        <div class="swatches" id="swatches">
          <div class="swatch" data-t="cyan" style="background:linear-gradient(135deg,#38bdf8,#818cf8)"></div>
          <div class="swatch" data-t="crimson" style="background:linear-gradient(135deg,#fb7185,#f43f5e)"></div>
          <div class="swatch" data-t="emerald" style="background:linear-gradient(135deg,#34d399,#10b981)"></div>
          <div class="swatch" data-t="amber" style="background:linear-gradient(135deg,#fbbf24,#f59e0b)"></div>
          <div class="swatch" data-t="violet" style="background:linear-gradient(135deg,#c084fc,#8b5cf6)"></div>
        </div>
      </div>
      <div class="switch">
        <span>Card Density</span>
        <select id="densitySel" style="background:#0b0f17;color:#eef2ff;border:1px solid var(--border);padding:6px 10px;border-radius:8px">
          <option value="comfortable">Comfortable</option>
          <option value="compact">Compact</option>
        </select>
      </div>
    </div>
  </div>
</div>
<div class="toast" id="toast"></div>
<script>
const $=id=>document.getElementById(id);
function toast(msg){const t=$("toast");t.textContent=msg;t.style.display="block";clearTimeout(t._tm);t._tm=setTimeout(()=>t.style.display="none",3500);}
function fmtBytes(b){if(!b)return"0 B";const u=["B","KB","MB","GB","TB"];const i=Math.min(u.length-1,Math.floor(Math.log(b)/Math.log(1024)));return(b/Math.pow(1024,i)).toFixed(i>1?2:0)+" "+u[i];}
function applyPrefs(){
  const th=localStorage.getItem("oh_theme")||"cyan";
  const dn=localStorage.getItem("oh_density")||"comfortable";
  document.documentElement.dataset.theme=th;
  document.documentElement.dataset.density=dn;
  $("densitySel").value=dn;
  document.querySelectorAll(".swatch").forEach(s=>s.classList.toggle("active",s.dataset.t===th));
}
document.querySelectorAll(".tab").forEach(btn=>btn.onclick=()=>{
  document.querySelectorAll(".tab").forEach(b=>b.classList.toggle("active",b===btn));
  ["pkg","fm","cfg","ui"].forEach(k=>$("tab-"+k).classList.toggle("hidden",btn.dataset.tab!==k));
  if(btn.dataset.tab==="fm")fmLoad($("fmPath").value||"/data");
});
document.querySelectorAll(".swatch").forEach(s=>s.onclick=()=>{localStorage.setItem("oh_theme",s.dataset.t);applyPrefs();});
$("densitySel").onchange=()=>{localStorage.setItem("oh_density",$("densitySel").value);applyPrefs();};
$("cfgFanTemp").oninput=()=>$("fanVal").textContent=$("cfgFanTemp").value;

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
  const t0=Date.now();
  xhr.open("POST","/api/upload?name="+encodeURIComponent(chosenFile.name)+"&install="+auto);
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
    const d=await res.json();toast(d.message||(d.ok?"Started":"Failed"));refresh();
  }catch{toast("Request failed");}
  $("urlBtn").disabled=false;
};

$("saveCfgBtn").onclick=async()=>{
  const body={
    enable_fan_speed:$("cfgFanEn").checked,
    fan_threshold:Number($("cfgFanTemp").value),
    force_120hz:$("cfg120").checked,
    display_tids:$("cfgTids").checked,
    overlay_enabled:$("cfgOverlay").checked,
    app_jailbreak_enabled:$("cfgAppJb").checked
  };
  const res=await fetch("/api/config",{method:"POST",headers:{"Content-Type":"application/json"},body:JSON.stringify(body)});
  const d=await res.json();toast(d.ok?"Settings saved":"Failed to save");refresh();
};

async function installPkg(path){
  const res=await fetch("/api/pkgs/install",{method:"POST",headers:{"Content-Type":"application/json"},body:JSON.stringify({path})});
  const d=await res.json();toast(d.message||(d.ok?"Install started":"Install failed"));
}
async function deletePkg(path){
  const res=await fetch("/api/pkgs/delete",{method:"POST",headers:{"Content-Type":"application/json"},body:JSON.stringify({path})});
  const d=await res.json();toast(d.ok?"Deleted":"Delete failed");refresh();
}

async function refresh(){
  try{
    const res=await fetch("/api/info");const d=await res.json();
    $("subInfo").textContent=`OnionHEN ${d.version} • FW ${d.fw}`;
    $("freeSpace").textContent=fmtBytes(d.diskFree);
    $("bridgeState").textContent=d.shelluiConnected?"Ready":"Offline";
    const used=Math.max(0,d.diskTotal-d.diskFree);
    const pct=d.diskTotal?Math.round(used*100/d.diskTotal):0;
    $("diskBar").style.width=pct+"%";
    $("diskLabel").textContent=`/data: ${fmtBytes(used)} used / ${fmtBytes(d.diskTotal)} total`;
    $("cfgFanEn").checked=!!d.cfg.enable_fan_speed;
    $("cfgFanTemp").value=d.cfg.fan_threshold||65;
    $("fanVal").textContent=$("cfgFanTemp").value;
    $("cfg120").checked=!!d.cfg.force_120hz;
    $("cfgTids").checked=!!d.cfg.display_tids;
    $("cfgOverlay").checked=!!d.cfg.overlay_enabled;
    $("cfgAppJb").checked=!!d.cfg.app_jailbreak_enabled;
    const list=$("pkgList");list.innerHTML="";
    if(!d.pkgs.length){list.innerHTML='<div class="sub">No staged .pkg files in /data/OnionHEN/pkgs</div>';return;}
    for(const p of d.pkgs){
      const el=document.createElement("div");el.className="item";
      const info=document.createElement("div");
      const nm=document.createElement("div");nm.className="name";nm.textContent=p.name;
      const mt=document.createElement("div");mt.className="meta";mt.textContent=fmtBytes(p.size)+" • "+p.path;
      info.append(nm,mt);
      const act=document.createElement("div");act.className="row";
      const ib=document.createElement("button");ib.className="btn";ib.style.cssText="padding:7px 11px;font-size:12px";ib.textContent="Install";ib.onclick=()=>installPkg(p.path);
      const db=document.createElement("button");db.className="btn danger";db.style.cssText="padding:7px 11px;font-size:12px";db.textContent="Del";db.onclick=()=>deletePkg(p.path);
      act.append(ib,db);el.append(info,act);
      list.appendChild(el);
    }
  }catch(e){$("bridgeState").textContent="Err";}
}
$("refreshBtn").onclick=refresh;

let fmCur="/data",fmEntries=[],fmClip=null,fmEditTarget="";
function fmJoin(d,n){return d==="/"?"/"+n:d+"/"+n;}
function fmRender(){
  const q=($("fmSearch").value||"").toLowerCase();
  const list=$("fmList");list.innerHTML="";
  const filtered=fmEntries.filter(e=>!q||e.name.toLowerCase().includes(q));
  if(!filtered.length){list.innerHTML='<div class="sub">Empty folder</div>';return;}
  for(const e of filtered){
    const full=fmJoin(fmCur,e.name);
    const el=document.createElement("div");el.className="item";
    const left=document.createElement("div");left.style.cursor=e.dir?"pointer":"default";
    const nm=document.createElement("div");nm.className="name";nm.textContent=(e.dir?"📁 ":"📄 ")+e.name;
    const mt=document.createElement("div");mt.className="meta";mt.textContent=e.dir?"Folder":fmtBytes(e.size);
    left.append(nm,mt);
    if(e.dir)left.onclick=()=>fmLoad(full);
    const act=document.createElement("div");act.className="row";
    const mkBtn=(txt,cls,fn)=>{const b=document.createElement("button");b.className=cls;b.style.cssText="padding:5px 9px;font-size:11px";b.textContent=txt;b.onclick=fn;return b;};
    if(!e.dir && e.name.toLowerCase().endsWith(".pkg"))act.appendChild(mkBtn("Install","btn",()=>installPkg(full)));
    if(!e.dir){
      act.appendChild(mkBtn("DL","btn sec",()=>location.href="/api/fs/download?path="+encodeURIComponent(full)));
      if(e.size<=524288)act.appendChild(mkBtn("Edit","btn sec",()=>fmOpenEdit(full)));
    }
    act.appendChild(mkBtn("Copy","btn sec",()=>{fmClip={mode:"copy",path:full,name:e.name};$("fmClipStat").textContent="Copied: "+e.name;$("fmPasteBtn").disabled=false;}));
    act.appendChild(mkBtn("Cut","btn sec",()=>{fmClip={mode:"cut",path:full,name:e.name};$("fmClipStat").textContent="Cut: "+e.name;$("fmPasteBtn").disabled=false;}));
    act.appendChild(mkBtn("Ren","btn sec",async()=>{
      const nn=prompt("Rename to:",e.name);if(!nn||nn===e.name)return;
      const r=await fetch("/api/fs/rename",{method:"POST",headers:{"Content-Type":"application/json"},body:JSON.stringify({from:full,to:fmJoin(fmCur,nn)})});
      const d=await r.json();toast(d.ok?"Renamed":"Rename failed");fmLoad(fmCur);
    }));
    act.appendChild(mkBtn("Del","btn danger",async()=>{
      if(!confirm("Delete "+e.name+"?"))return;
      const r=await fetch("/api/fs/delete",{method:"POST",headers:{"Content-Type":"application/json"},body:JSON.stringify({path:full})});
      const d=await r.json();toast(d.ok?"Deleted":"Delete failed");fmLoad(fmCur);
    }));
    el.append(left,act);list.appendChild(el);
  }
}
async function fmLoad(p){
  const res=await fetch("/api/fs/list?path="+encodeURIComponent(p));
  const d=await res.json();
  if(!d.ok){toast(d.message||"Failed");return;}
  fmCur=d.path;$("fmPath").value=fmCur;fmEntries=d.entries||[];
  const rb=$("fmRoots");rb.innerHTML="";
  for(const rt of (d.roots||[])){
    const b=document.createElement("button");b.className="btn sec";b.style.cssText="padding:5px 10px;font-size:11px";b.textContent=rt;b.onclick=()=>fmLoad(rt);rb.appendChild(b);
  }
  fmRender();
}
async function fmOpenEdit(p){
  const res=await fetch("/api/fs/read?path="+encodeURIComponent(p));const d=await res.json();
  if(!d.ok){toast(d.message||"Cannot open");return;}
  fmEditTarget=p;$("fmEditPath").textContent=p;$("fmEditArea").value=d.content;$("fmEditorCard").classList.remove("hidden");
}
$("fmEditClose").onclick=()=>$("fmEditorCard").classList.add("hidden");
$("fmEditSave").onclick=async()=>{
  const res=await fetch("/api/fs/write",{method:"POST",headers:{"Content-Type":"application/json"},body:JSON.stringify({path:fmEditTarget,content:$("fmEditArea").value})});
  const d=await res.json();toast(d.ok?"Saved!":"Save failed");if(d.ok)fmLoad(fmCur);
};
$("fmGoBtn").onclick=()=>fmLoad($("fmPath").value||"/data");
$("fmUpBtn").onclick=()=>{if(fmCur==="/")return;const i=fmCur.lastIndexOf("/");fmLoad(i<=0?"/":fmCur.slice(0,i));};
$("fmSearch").oninput=fmRender;
$("fmMkdirBtn").onclick=async()=>{
  const n=prompt("New folder name:");if(!n)return;
  const r=await fetch("/api/fs/mkdir",{method:"POST",headers:{"Content-Type":"application/json"},body:JSON.stringify({path:fmJoin(fmCur,n)})});
  const d=await r.json();toast(d.ok?"Created":"Failed");fmLoad(fmCur);
};
$("fmPasteBtn").onclick=async()=>{
  if(!fmClip)return;
  const ep=fmClip.mode==="cut"?"/api/fs/rename":"/api/fs/copy";
  const r=await fetch(ep,{method:"POST",headers:{"Content-Type":"application/json"},body:JSON.stringify({from:fmClip.path,to:fmJoin(fmCur,fmClip.name)})});
  const d=await r.json();toast(d.ok?"Pasted!":"Paste failed");
  if(d.ok&&fmClip.mode==="cut"){fmClip=null;$("fmClipStat").textContent="Clipboard empty";$("fmPasteBtn").disabled=true;}
  fmLoad(fmCur);
};
$("fmUpFileBtn").onclick=()=>$("fmFileInput").click();
$("fmFileInput").onchange=async e=>{
  for(const f of e.target.files){
    toast("Uploading "+f.name+"...");
    await fetch("/api/fs/upload?dir="+encodeURIComponent(fmCur)+"&name="+encodeURIComponent(f.name),{method:"POST",body:f});
  }
  toast("Upload complete");fmLoad(fmCur);
};

applyPrefs();refresh();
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

bool write_all_fd(int fd, const void *buf, size_t len);

bool copy_file_buf(const std::string &src, const std::string &dst) {
  const int in_fd = ::open(src.c_str(), O_RDONLY);
  if (in_fd < 0)
    return false;
  const int out_fd = ::open(dst.c_str(), O_WRONLY | O_CREAT | O_TRUNC, 0666);
  if (out_fd < 0) {
    ::close(in_fd);
    return false;
  }
  std::vector<char> buf(kIoBufBytes);
  bool ok = true;
  for (;;) {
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
  }
  ::close(out_fd);
  ::close(in_fd);
  return ok;
}

bool copy_recursive(const std::string &src, const std::string &dst) {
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
      if (std::strcmp(de->d_name, ".") == 0 || std::strcmp(de->d_name, "..") == 0)
        continue;
      if (!copy_recursive(src + "/" + de->d_name, dst + "/" + de->d_name)) {
        ok = false;
        break;
      }
    }
    ::closedir(d);
    return ok;
  }
  return copy_file_buf(src, dst);
}

bool remove_recursive(const std::string &path) {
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
      if (std::strcmp(de->d_name, ".") == 0 || std::strcmp(de->d_name, "..") == 0)
        continue;
      if (!remove_recursive(path + "/" + de->d_name)) {
        ok = false;
        break;
      }
    }
    ::closedir(d);
    return ok && (::rmdir(path.c_str()) == 0);
  }
  return ::unlink(path.c_str()) == 0;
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
                       std::string &err_out) {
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
    ok = write_all_fd(fd, hdr.data() + body_off, hdr.size() - body_off);
  }
  while (ok) {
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
  }
  close(fd);
  close(s);
  if (!ok) {
    (void)::unlink(dest_path.c_str());
    err_out = "Download write failed";
  }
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
  const onion::Settings cfg = g_settings.snapshot();
  std::string json = "{";
  json += "\"ok\":true,\"version\":\"" + json_escape(ONIONHEN_VERSION) +
          "\",";
  json += "\"fw\":\"PS5\",";
  json += "\"diskFree\":" + std::to_string(disk_free) + ",";
  json += "\"diskTotal\":" + std::to_string(disk_total) + ",";
  json += std::string("\"shelluiConnected\":") +
          (plugin_ui_bridge::is_client_connected() ? "true" : "false") + ",";
  json += "\"cfg\":{";
  json += "\"enable_fan_speed\":" +
          std::string(cfg.enable_fan_speed ? "true" : "false") + ",";
  json += "\"fan_threshold\":" + std::to_string(cfg.fan_threshold) + ",";
  json +=
      "\"force_120hz\":" + std::string(cfg.force_120hz ? "true" : "false") + ",";
  json += "\"display_tids\":" +
          std::string(cfg.display_tids ? "true" : "false") + ",";
  json += "\"overlay_enabled\":" +
          std::string(cfg.overlay_enabled ? "true" : "false") + ",";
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

  std::string json = "{\"ok\":true,\"path\":\"" + json_escape(dir_path) +
                     "\",\"roots\":[\"/\",\"/data\",\"/data/OnionHEN\",\"/user\"";
  for (int i = 0; i <= 7; ++i) {
    const std::string u = "/mnt/usb" + std::to_string(i);
    struct stat st {};
    if (::stat(u.c_str(), &st) == 0 && S_ISDIR(st.st_mode))
      json += ",\"" + u + "\"";
  }
  for (int i = 0; i <= 3; ++i) {
    const std::string e = "/mnt/ext" + std::to_string(i);
    struct stat st {};
    if (::stat(e.c_str(), &st) == 0 && S_ISDIR(st.st_mode))
      json += ",\"" + e + "\"";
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

void handle_fs_download(int fd, const std::string &file_path) {
  if (!is_safe_abs_path(file_path)) {
    send_json(fd, 400, "{\"ok\":false,\"message\":\"Invalid path\"}");
    return;
  }
  struct stat st {};
  if (::stat(file_path.c_str(), &st) != 0 || !S_ISREG(st.st_mode)) {
    send_json(fd, 404, "{\"ok\":false,\"message\":\"File not found\"}");
    return;
  }
  const int in_fd = ::open(file_path.c_str(), O_RDONLY);
  if (in_fd < 0) {
    send_json(fd, 500, "{\"ok\":false,\"message\":\"Failed to open file\"}");
    return;
  }
  const size_t sl = file_path.find_last_of('/');
  const std::string fname =
      sl == std::string::npos ? file_path : file_path.substr(sl + 1);
  char hdr[512];
  const int hn = std::snprintf(
      hdr, sizeof(hdr),
      "HTTP/1.1 200 OK\r\nContent-Type: application/octet-stream\r\n"
      "Content-Length: %llu\r\nContent-Disposition: attachment; filename=\"%s\"\r\n"
      "Connection: close\r\nAccess-Control-Allow-Origin: *\r\n\r\n",
      static_cast<unsigned long long>(st.st_size), fname.c_str());
  if (hn > 0)
    (void)send(fd, hdr, static_cast<size_t>(hn), 0);

  std::vector<char> buf(kIoBufBytes);
  for (;;) {
    const ssize_t n = ::read(in_fd, buf.data(), buf.size());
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
  }
  ::close(in_fd);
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
    send_response(fd, 200, "OK", "text/html; charset=utf-8", kIndexHtml,
                  sizeof(kIndexHtml) - 1);
    return;
  }
  if (method == "GET" && path == "/api/info") {
    handle_info(fd);
    return;
  }
  if (method == "GET" && path == "/api/fs/list") {
    handle_fs_list(fd, query_param(query, "path"));
    return;
  }
  if (method == "GET" && path == "/api/fs/download") {
    handle_fs_download(fd, query_param(query, "path"));
    return;
  }
  if (method == "GET" && path == "/api/fs/read") {
    handle_fs_read(fd, query_param(query, "path"));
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
  if (method == "POST" && path == "/api/upload") {
    const std::string name = sanitize_pkg_name(query_param(query, "name"));
    const bool do_install = query_param(query, "install") != "0";
    if (content_len > 0) {
      struct statvfs sv {};
      if (statvfs("/data", &sv) == 0) {
        const uint64_t avail = static_cast<uint64_t>(sv.f_bavail) * sv.f_frsize;
        if (content_len > avail) {
          send_json(fd, 507, "{\"ok\":false,\"message\":\"Not enough free space on /data\"}");
          return;
        }
      }
    }
    const std::string dest = std::string(kPkgStageDir) + "/" + name;
    (void)mkdir(kPkgStageDir, 0777);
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
                        : "{\"ok\":true,\"message\":\"Uploaded to /data/OnionHEN/pkgs\"}");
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
    const size_t sl = url.find_last_of('/');
    const std::string name = sanitize_pkg_name(
        sl == std::string::npos ? "remote.pkg" : url.substr(sl + 1));
    const std::string dest = std::string(kPkgStageDir) + "/" + name;
    std::string err;
    if (!download_http_pkg(url, dest, err)) {
      send_json(fd, 400, "{\"ok\":false,\"message\":\"" + json_escape(err) + "\"}");
      return;
    }
    const bool ok = plugin_ui_bridge::install_pkg(dest);
    send_json(fd, 200,
              ok ? "{\"ok\":true,\"message\":\"Downloaded & install started!\"}"
                 : "{\"ok\":true,\"message\":\"Downloaded to /data/OnionHEN/pkgs\"}");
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
    if (extract_json_bool(body, "display_tids", b))
      kvs.push_back({"display_tids", b ? "1" : "0"});
    if (extract_json_bool(body, "overlay_enabled", b))
      kvs.push_back({"overlay_enabled", b ? "1" : "0"});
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
  if (method == "POST" && path == "/api/fs/rename") {
    std::string from, to;
    if (!extract_json_string(body, "from", from) ||
        !extract_json_string(body, "to", to) || !is_safe_abs_path(from) ||
        !is_safe_abs_path(to) || is_protected_root(from)) {
      send_json(fd, 400, "{\"ok\":false,\"message\":\"Invalid path\"}");
      return;
    }
    bool ok = (::rename(from.c_str(), to.c_str()) == 0);
    if (!ok && errno == EXDEV) {
      ok = copy_recursive(from, to) && remove_recursive(from);
    }
    send_json(fd, ok ? 200 : 500, ok ? "{\"ok\":true}" : "{\"ok\":false}");
    return;
  }
  if (method == "POST" && path == "/api/fs/copy") {
    std::string from, to;
    if (!extract_json_string(body, "from", from) ||
        !extract_json_string(body, "to", to) || !is_safe_abs_path(from) ||
        !is_safe_abs_path(to)) {
      send_json(fd, 400, "{\"ok\":false,\"message\":\"Invalid path\"}");
      return;
    }
    const bool ok = copy_recursive(from, to);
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
