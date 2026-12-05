/* Copyright (C) 2026 OnionHEN / LightningMods
 *
 * Thin PS5 ShellUI adapter for the lightweight file browser.
 * Uses native Settings page stacking (link -> press Circle to go back) so each
 * screen contains only storage devices or directory entries with zero clutter.
 */
#include "file_browser_ui.hpp"

#include "file_browser.hpp"
#include "pkg_installer.hpp"
#include "plugin_progress.hpp"
#include "settings_page_refresh.hpp"
#include "toolbox_i18n.hpp"
#include "toolbox_route.hpp"
#include "usb_storage.hpp"

#include <onion/ipc_client.hpp>
#include <onion/notify.h>

#include <arpa/inet.h>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <map>
#include <memory>
#include <netinet/in.h>
#include <string>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/time.h>
#include <unistd.h>
#include <utility>
#include <vector>

namespace onion::shellui::file_browser {
namespace {

struct DirTarget {
  FilterMode mode = FilterMode::All;
  RootLocation root;
  std::string rel_path;
};

struct ActiveDirPage {
  DirTarget target;
  BrowserListing listing;
  std::map<std::string, std::uint64_t> child_tokens;
};

constexpr std::size_t kMaxBrowserDepth = 16;

FilterMode g_session_mode = FilterMode::All;
std::uint64_t g_next_token = 1;
std::vector<std::uint64_t> g_page_stack; // 0 = root storage list, >0 = dir token
std::map<std::string, std::uint64_t> g_root_tokens;
std::map<std::uint64_t, DirTarget> g_targets;
std::map<std::uint64_t, ActiveDirPage> g_active_dirs;
std::map<unsigned, usb_storage::Device> g_usb_devices;
const DestinationDirs g_destinations{};

enum class FbActionMode { Open = 0, Copy, Move, Delete, Zip, Unzip, InjectElf };
struct FbClipItem {
  std::string src_path;
  std::string name;
};
FbActionMode g_fb_mode = FbActionMode::Open;
std::vector<FbClipItem> g_fb_clip_items;
bool g_fb_clip_is_move = false;
bool g_fb_select_mode = false;
std::vector<std::string> g_fb_selected;

std::string basename_of(std::string_view path) {
  const size_t sl = path.find_last_of('/');
  if (sl == std::string_view::npos || sl + 1 >= path.size())
    return std::string(path);
  return std::string(path.substr(sl + 1));
}

bool is_path_selected(const std::string &path) {
  for (const auto &p : g_fb_selected) {
    if (p == path)
      return true;
  }
  return false;
}

bool toggle_path_selected(const std::string &path) {
  for (auto it = g_fb_selected.begin(); it != g_fb_selected.end(); ++it) {
    if (*it == path) {
      g_fb_selected.erase(it);
      return false;
    }
  }
  g_fb_selected.push_back(path);
  return true;
}

const char *fb_mode_short(FbActionMode m) {
  switch (m) {
    case FbActionMode::Open: return "Browse / Open";
    case FbActionMode::Copy: return "Copy to Clipboard";
    case FbActionMode::Move: return "Move / Cut";
    case FbActionMode::Delete: return "Delete";
    case FbActionMode::Zip: return "Compress (.zip)";
    case FbActionMode::Unzip: return "Extract (.zip)";
    case FbActionMode::InjectElf: return "Inject ELF/BIN";
  }
  return "Browse / Open";
}

std::string json_esc(std::string_view s) {
  std::string out;
  out.reserve(s.size() + 8);
  for (char c : s) {
    if (c == '"' || c == '\\') {
      out.push_back('\\');
      out.push_back(c);
    } else if (static_cast<unsigned char>(c) >= 0x20) {
      out.push_back(c);
    }
  }
  return out;
}

bool local_http_req(const char *method, const std::string &path_q,
                    const std::string &body, std::string &resp_out) {
  resp_out.clear();
  const int s = ::socket(AF_INET, SOCK_STREAM, 0);
  if (s < 0)
    return false;
  struct timeval tv {5, 0};
  (void)::setsockopt(s, SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof(tv));
  (void)::setsockopt(s, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));
  struct sockaddr_in sin {};
  sin.sin_family = AF_INET;
  sin.sin_port = htons(9080);
  sin.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
  if (::connect(s, reinterpret_cast<struct sockaddr *>(&sin), sizeof(sin)) != 0) {
    ::close(s);
    return false;
  }
  std::string req = std::string(method) + " " + path_q +
                    " HTTP/1.0\r\nHost: 127.0.0.1\r\nConnection: close\r\n";
  if (!body.empty()) {
    req += "Content-Type: application/json\r\nContent-Length: " +
           std::to_string(body.size()) + "\r\n";
  }
  req += "\r\n" + body;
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
  char buf[2048];
  while (raw.size() < 262144u) {
    const ssize_t n = ::recv(s, buf, sizeof(buf), 0);
    if (n <= 0)
      break;
    raw.append(buf, static_cast<size_t>(n));
  }
  ::close(s);
  const size_t sep = raw.find("\r\n\r\n");
  if (sep == std::string::npos)
    return false;
  const int code = std::atoi(raw.c_str() + 9);
  resp_out = raw.substr(sep + 4);
  return code >= 200 && code < 300;
}

bool ends_with_ci(std::string_view s, std::string_view suf) {
  if (s.size() < suf.size())
    return false;
  for (size_t i = 0; i < suf.size(); ++i) {
    const char a = s[s.size() - suf.size() + i];
    const char b = suf[i];
    if ((a >= 'A' && a <= 'Z' ? a + 32 : a) != (b >= 'A' && b <= 'Z' ? b + 32 : b))
      return false;
  }
  return true;
}

void run_async_fs_task(const std::string &title, const std::string &endpoint,
                       const std::string &json_body, MonoObject *page_inst,
                       bool clear_clip_on_ok = false) {
  const bool started = async_progress_run(
      title, toolbox_i18n::tr("file_browser.title"),
      [endpoint, json_body](const AsyncProgressCallbacks &cb, uint64_t gen,
                            std::string &err_out) -> bool {
        cb.set_progress(gen, 5, {});
        std::string resp;
        if (!local_http_req("POST", endpoint, json_body, resp)) {
          err_out = "Request failed";
          return false;
        }
        for (int i = 0; i < 7200; ++i) {
          std::string st;
          if (!local_http_req("GET", "/api/fs/task", "", st))
            break;
          const bool active = (st.find("\"active\":true") != std::string::npos);
          const bool ok = (st.find("\"ok\":true") != std::string::npos);
          uint64_t done_b = 0, tot_b = 0;
          if (const size_t dp = st.find("\"done_bytes\":"); dp != std::string::npos)
            done_b = std::strtoull(st.c_str() + dp + 13, nullptr, 10);
          if (const size_t tp = st.find("\"total_bytes\":"); tp != std::string::npos)
            tot_b = std::strtoull(st.c_str() + tp + 14, nullptr, 10);
          const int pct = tot_b > 0 ? static_cast<int>((done_b * 100ULL) / tot_b) : (active ? 50 : 100);
          cb.set_progress(gen, pct > 100 ? 100 : (pct < 5 ? 5 : pct), {});
          if (!active)
            return ok;
          ::usleep(250 * 1000);
        }
        return false;
      },
      [title, page_inst, clear_clip_on_ok](bool ok, const std::string &) {
        if (ok && clear_clip_on_ok) {
          g_fb_clip_items.clear();
          g_fb_clip_is_move = false;
        }
        onion_notify(1, ok ? "Done: %s" : "Failed: %s", title.c_str());
        if (page_inst)
          settings::refresh(page_inst);
      });
  if (!started)
    onion_notify(1, "Busy: another task is running");
}

std::string node_xml_name(std::uint64_t token) {
  return toolbox::file_browser_node_xml(token);
}

std::string root_page_title(FilterMode mode) {
  return toolbox_i18n::tr(mode == FilterMode::Pkg ? "pkg.installer.custom"
                                                  : "file_browser.title");
}

std::vector<RootLocation> discover_storage_roots() {
  std::vector<RootLocation> roots;
  g_usb_devices.clear();

  if (g_session_mode == FilterMode::All) {
    roots.push_back({"/user", "/user", "/user", false, 0});
    roots.push_back({"/ (Root)", "/", "/", false, 0});
  }
  if (pkg_search_path_exists("/data")) {
    roots.push_back({toolbox_i18n::tr("file_browser.root.internal"), "/data",
                     pkg_search_path_shellui_view("/data"), false, 0});
  }

  std::vector<usb_storage::Device> devices;
  if (usb_storage::list_devices(devices) >= 0) {
    for (const auto device : devices) {
      usb_storage::with_device(device, [&](const usb_storage::Mapping &view) {
        if (g_usb_devices.contains(view.usb_index))
          return;
        g_usb_devices.emplace(view.usb_index, device);
        roots.push_back({toolbox_i18n::format("file_browser.usb_root_fmt",
                                              static_cast<int>(view.usb_index)),
                         "/mnt/usb" + std::to_string(view.usb_index),
                         view.path, true, view.usb_index});
      });
    }
  }

  for (int usb_idx = 0; usb_idx <= 7; ++usb_idx) {
    if (g_usb_devices.contains(usb_idx))
      continue;
    const std::string sys_usb = "/mnt/usb" + std::to_string(usb_idx);
    if (pkg_search_path_exists(sys_usb)) {
      roots.push_back({toolbox_i18n::format("file_browser.usb_root_fmt",
                                            usb_idx),
                       sys_usb, pkg_search_path_shellui_view(sys_usb), false,
                       0});
    }
  }

  for (int ext_idx = 0; ext_idx <= 3; ++ext_idx) {
    const std::string sys_ext = "/mnt/ext" + std::to_string(ext_idx);
    if (pkg_search_path_exists(sys_ext)) {
      std::string label = toolbox_i18n::tr("file_browser.root.external");
      if (ext_idx > 0) {
        label += " (" + std::to_string(ext_idx) + ")";
      }
      roots.push_back({std::move(label), sys_ext,
                       pkg_search_path_shellui_view(sys_ext), false, 0});
    }
  }

  return roots;
}

std::uint64_t ensure_root_token(const RootLocation &root) {
  auto it = g_root_tokens.find(root.system_path);
  if (it != g_root_tokens.end()) {
    g_targets[it->second] = {g_session_mode, root, {}};
    return it->second;
  }
  const std::uint64_t token = g_next_token++;
  g_root_tokens.emplace(root.system_path, token);
  g_targets[token] = {g_session_mode, root, {}};
  return token;
}

std::uint64_t ensure_child_token(ActiveDirPage &page,
                                 const std::string &child_name) {
  auto it = page.child_tokens.find(child_name);
  if (it != page.child_tokens.end())
    return it->second;
  const std::uint64_t token = g_next_token++;
  page.child_tokens.emplace(child_name, token);
  DirTarget child = page.target;
  child.rel_path = join_path(page.target.rel_path, child_name);
  g_targets[token] = std::move(child);
  return token;
}

BrowserListing scan_target(const DirTarget &target) {
  if (target.root.is_usb) {
    const auto it = g_usb_devices.find(target.root.usb_index);
    if (it == g_usb_devices.end())
      return {};
    BrowserListing listing{};
    usb_storage::with_device(it->second, [&](const usb_storage::Mapping &view) {
      if (view.usb_index != target.root.usb_index)
        return;
      listing = list_directory(join_path(view.path, target.rel_path),
                               target.mode, g_destinations);
    });
    return listing;
  }
  return list_directory(join_path(target.root.shellui_path, target.rel_path),
                        target.mode, g_destinations);
}

bool build_root_model(ps5ui::Node &model) {
  const std::vector<RootLocation> roots = discover_storage_roots();
  ps5ui::Page page("id_fb_page_root", root_page_title(g_session_mode));
  fill_file_browser_root_page(
      page, roots, [&](std::size_t index, const std::string &) {
        return node_xml_name(ensure_root_token(roots[index]));
      });
  if (g_session_mode == FilterMode::All) {
    page.button("id_fb_saves_usb", "Backup All Saves -> USB0",
                "Copy all user savedata to /mnt/usb0/ps5_savedata_backup",
                std::nullopt, "/user/data/OnionHEN/assets/icon_xml_save.png")
        .button("id_fb_saves_local", "Backup All Saves -> Local",
                "Copy all user savedata to /data/OnionHEN/backups/savedata",
                std::nullopt, "/user/data/OnionHEN/assets/icon_xml_save.png");
  }
  model = page.root();
  return true;
}

bool build_dir_model(std::uint64_t token, ps5ui::Node &model) {
  auto page_it = g_active_dirs.find(token);
  if (page_it == g_active_dirs.end())
    return false;
  ActiveDirPage &active = page_it->second;
  active.listing = scan_target(active.target);
  const std::string title =
      join_path(active.target.root.system_path, active.target.rel_path);
  ps5ui::Page page("id_fb_page_" + std::to_string(token), title);
  if (g_session_mode == FilterMode::All) {
    const std::string tok_s = std::to_string(token);
    const char *mode_icon =
        (g_fb_mode == FbActionMode::Zip || g_fb_mode == FbActionMode::Unzip)
            ? "/user/data/OnionHEN/assets/icon_xml_zip.png"
            : (g_fb_mode == FbActionMode::InjectElf
                   ? "/user/data/OnionHEN/assets/icon_xml_plugins.png"
                   : "/user/data/OnionHEN/assets/icon_xml_tool.png");

    const std::string sel_sub =
        g_fb_selected.empty()
            ? "Turn ON to tap & multi-select files or folders"
            : std::to_string(g_fb_selected.size()) +
                  " selected • Turn OFF to browse folders";
    page.toggle("id_fb_select_mode_" + tok_s, "Multi-Select Mode",
                g_fb_select_mode, sel_sub, std::nullopt,
                "/user/data/OnionHEN/assets/icon_xml_tool.png");

    if (g_fb_select_mode || !g_fb_selected.empty()) {
      const std::string sel_count = std::to_string(g_fb_selected.size());
      page.list(
          "id_fb_batch_" + tok_s,
          "Selection Actions (" + sel_count + " selected)",
          [&](ps5ui::ListBuilder &L) {
            L.item("id_fb_batch_copy_" + tok_s,
                   "Copy Selected (" + sel_count + ")", "copy")
                .item("id_fb_batch_move_" + tok_s,
                      "Move Selected (" + sel_count + ")", "move")
                .item("id_fb_batch_zip_" + tok_s,
                      "Zip Selected (" + sel_count + ")", "zip")
                .item("id_fb_batch_del_" + tok_s,
                      "Delete Selected (" + sel_count + ")", "delete")
                .item("id_fb_batch_all_" + tok_s, "Select All in Folder",
                      "select_all")
                .item("id_fb_batch_clr_" + tok_s, "Clear Selection", "clear");
          },
          "Copy, Move, Zip, or Delete all selected items", "", std::nullopt,
          std::nullopt, "/user/data/OnionHEN/assets/icon_xml_save.png");
    }

    if (!g_fb_clip_items.empty()) {
      const std::string clip_n = std::to_string(g_fb_clip_items.size());
      const std::string clip_title =
          std::string(g_fb_clip_is_move ? "Move " : "Paste ") + clip_n +
          " item(s) Here";
      std::string clip_sub = g_fb_clip_items[0].name;
      if (g_fb_clip_items.size() > 1)
        clip_sub += " + " + std::to_string(g_fb_clip_items.size() - 1) + " more";
      page.button("id_fb_paste_" + tok_s, clip_title, clip_sub, std::nullopt,
                  "/user/data/OnionHEN/assets/icon_xml_save.png");
    }

    page.list(
        "id_fb_mode_" + tok_s,
        std::string("Tap File Action: ") + fb_mode_short(g_fb_mode),
        [&](ps5ui::ListBuilder &L) {
          L.item("id_fb_m_open_" + tok_s, "Browse / Open", "0")
              .item("id_fb_m_copy_" + tok_s, "Copy to Clipboard", "1")
              .item("id_fb_m_move_" + tok_s, "Move / Cut", "2")
              .item("id_fb_m_zip_" + tok_s, "Compress (.zip)", "4")
              .item("id_fb_m_unzip_" + tok_s, "Extract (.zip)", "5")
              .item("id_fb_m_del_" + tok_s, "Delete File", "3")
              .item("id_fb_m_elf_" + tok_s, "Inject ELF / BIN", "6");
        },
        "Choose what tapping a file does",
        std::to_string(static_cast<int>(g_fb_mode)), std::nullopt, std::nullopt,
        mode_icon);

    page.group(
        "id_fb_tools_" + tok_s, "Folder Tools",
        [&](ps5ui::Group &t) {
          t.button("id_fb_mkdir_" + tok_s, "New Folder",
                   "Create a new folder in " + title, std::nullopt,
                   "/user/data/OnionHEN/assets/icon_xml_folder.png")
              .button("id_fb_select_all_" + tok_s, "Select All in Folder",
                      "Select every item in " + title, std::nullopt,
                      "/user/data/OnionHEN/assets/icon_xml_tool.png")
              .button("id_fb_clear_sel_" + tok_s, "Clear Selection",
                      "Unselect all items", std::nullopt,
                      "/user/data/OnionHEN/assets/icon_xml_tool.png")
              .button("id_fb_curdir_" + tok_s, "Copy/Zip/Delete THIS Folder",
                      "Uses current Tap File Action on " + title, std::nullopt,
                      mode_icon)
              .button("id_fb_saves_usb", "Backup All Saves -> USB0",
                      "Copy all user savedata to /mnt/usb0/ps5_savedata_backup",
                      std::nullopt,
                      "/user/data/OnionHEN/assets/icon_xml_save.png")
              .button("id_fb_saves_local", "Backup All Saves -> Local",
                      "Copy all user savedata to /data/OnionHEN/backups/savedata",
                      std::nullopt,
                      "/user/data/OnionHEN/assets/icon_xml_save.png");
        },
        "New Folder, Select All, Folder Ops & Save Backups",
        "/user/data/OnionHEN/assets/icon_xml_settings.png");
  }
  fill_file_browser_dir_page(
      page, token, active.listing,
      [&](std::size_t, const std::string &dir_name) {
        return node_xml_name(ensure_child_token(active, dir_name));
      },
      g_fb_select_mode,
      [&](const BrowserEntry &e) {
        return is_path_selected(join_path(title, e.name));
      });
  model = page.root();
  return true;
}

bool parse_entry_button_id(std::string_view id, std::string_view prefix,
                           std::uint64_t *token_out, std::size_t *index_out) {
  if (!id.starts_with(prefix))
    return false;
  const std::string_view tail = id.substr(prefix.size());
  const std::size_t sep = tail.find('_');
  if (sep == std::string_view::npos || sep == 0 || sep + 1 >= tail.size())
    return false;
  const std::string token_str(tail.substr(0, sep));
  const std::string index_str(tail.substr(sep + 1));
  char *end1 = nullptr;
  char *end2 = nullptr;
  const unsigned long long token = std::strtoull(token_str.c_str(), &end1, 10);
  const unsigned long index = std::strtoul(index_str.c_str(), &end2, 10);
  if (!end1 || *end1 != '\0' || !end2 || *end2 != '\0' || token == 0 ||
      index > 100000)
    return false;
  *token_out = static_cast<std::uint64_t>(token);
  *index_out = static_cast<std::size_t>(index);
  return true;
}

void notify_import_status(ImportStatus status, const std::string &name) {
  switch (status) {
  case ImportStatus::Completed:
    notify("notify.file_browser.imported_fmt", name.c_str());
    break;
  case ImportStatus::Replaced:
    notify("notify.file_browser.replaced_fmt", name.c_str());
    break;
  case ImportStatus::AlreadySameFile:
    notify("notify.file_browser.already_in_place_fmt", name.c_str());
    break;
  case ImportStatus::AlreadyExists:
    notify("notify.file_browser.exists_fmt", name.c_str());
    break;
  case ImportStatus::TooLarge:
    notify("notify.file_browser.too_large_fmt", name.c_str());
    break;
  case ImportStatus::UnsupportedKind:
  case ImportStatus::InvalidName:
  case ImportStatus::ReadFailed:
  case ImportStatus::WriteFailed:
    notify("notify.file_browser.import_failed_fmt", name.c_str());
    break;
  }
}

void handle_file_action(const DirTarget &target, const BrowserEntry &entry,
                        MonoObject *page_instance) {
  (void)page_instance;
  const std::string system_dir =
      join_path(target.root.system_path, target.rel_path);
  const std::string system_file = join_path(system_dir, entry.name);

  if (g_session_mode == FilterMode::All && g_fb_mode != FbActionMode::Open) {
    if (g_fb_mode == FbActionMode::Copy || g_fb_mode == FbActionMode::Move) {
      g_fb_clip_is_move = (g_fb_mode == FbActionMode::Move);
      g_fb_clip_items = {{system_file, entry.name}};
      onion_notify(1, "%s: %s", g_fb_clip_is_move ? "Cut" : "Copied",
                   entry.name.c_str());
      g_fb_mode = FbActionMode::Open;
      settings::refresh(page_instance);
      return;
    }
    if (g_fb_mode == FbActionMode::Delete) {
      std::string resp;
      const bool ok = local_http_req(
          "POST", "/api/fs/delete",
          "{\"path\":\"" + json_esc(system_file) + "\"}", resp);
      onion_notify(1, ok ? "Deleted: %s" : "Delete failed: %s",
                   entry.name.c_str());
      if (ok && page_instance)
        settings::refresh(page_instance);
      return;
    }
    if (g_fb_mode == FbActionMode::Zip) {
      run_async_fs_task(
          entry.name + ".zip", "/api/fs/zip",
          "{\"path\":\"" + json_esc(system_file) + "\",\"dest\":\"" +
              json_esc(system_file + ".zip") + "\"}",
          page_instance);
      return;
    }
    if (g_fb_mode == FbActionMode::Unzip) {
      if (!ends_with_ci(entry.name, ".zip")) {
        onion_notify(1, "Select a .zip file to extract");
        return;
      }
      const std::string out_dir =
          join_path(system_dir, entry.name.substr(0, entry.name.size() - 4));
      run_async_fs_task(
          entry.name, "/api/fs/unzip",
          "{\"path\":\"" + json_esc(system_file) + "\",\"dest\":\"" +
              json_esc(out_dir) + "\"}",
          page_instance);
      return;
    }
    if (g_fb_mode == FbActionMode::InjectElf) {
      std::string resp;
      const bool ok = local_http_req(
          "POST", "/api/tools/payload",
          "{\"path\":\"" + json_esc(system_file) + "\"}", resp);
      onion_notify(1, ok ? "Injected: %s" : "Inject failed: %s",
                   entry.name.c_str());
      return;
    }
  }

  if (entry.kind == FileKind::Other) {
    if (ends_with_ci(entry.name, ".zip")) {
      const std::string out_dir =
          join_path(system_dir, entry.name.substr(0, entry.name.size() - 4));
      run_async_fs_task(
          entry.name, "/api/fs/unzip",
          "{\"path\":\"" + json_esc(system_file) + "\",\"dest\":\"" +
              json_esc(out_dir) + "\"}",
          page_instance);
      return;
    }
    if (ends_with_ci(entry.name, ".bin")) {
      std::string resp;
      const bool ok = local_http_req(
          "POST", "/api/tools/payload",
          "{\"path\":\"" + json_esc(system_file) + "\"}", resp);
      onion_notify(1, ok ? "Injected: %s" : "Inject failed: %s",
                   entry.name.c_str());
      return;
    }
    const std::string size = format_byte_size(entry.size_bytes);
    notify("notify.file_browser.file_info_fmt", entry.name.c_str(),
           size.c_str());
    return;
  }

  if (entry.kind == FileKind::Pkg) {
    auto launch_pkg = [&](const std::string &shellui_file) {
      const PkgInstallerResult result =
          install_pkg_file(system_file, shellui_file, entry.name);
      if (result.started) {
        if (!result.name.empty())
          notify("notify.pkg.install_started_fmt", result.name.c_str());
        else
          notify("notify.pkg.install_started");
      } else {
        notify("notify.pkg.install_failed", result.error_code);
      }
    };

    if (target.root.is_usb) {
      const auto it = g_usb_devices.find(target.root.usb_index);
      if (it == g_usb_devices.end()) {
        notify("notify.file_browser.import_failed_fmt", entry.name.c_str());
        return;
      }
      bool ran = false;
      usb_storage::with_device(it->second,
                               [&](const usb_storage::Mapping &view) {
                                 if (view.usb_index != target.root.usb_index)
                                   return;
                                 ran = true;
                                 launch_pkg(join_path(
                                     join_path(view.path, target.rel_path),
                                     entry.name));
                               });
      if (!ran)
        notify("notify.file_browser.import_failed_fmt", entry.name.c_str());
      return;
    }

    launch_pkg(join_path(join_path(target.root.shellui_path, target.rel_path),
                         entry.name));
    return;
  }

  /* File imports (up to 128 MB SPRX/ELF copy + daemon catalog reload) run off
   * the Mono UI thread behind ProgressAutoReturn so USB/disk I/O never stalls
   * SceShellUI. */
  const bool is_usb = target.root.is_usb;
  const std::string local_shellui_file =
      is_usb ? std::string{}
             : join_path(join_path(target.root.shellui_path, target.rel_path),
                         entry.name);
  auto status_holder =
      std::make_shared<ImportStatus>(ImportStatus::WriteFailed);
  const std::string phase_label = toolbox_i18n::tr("file_browser.title");

  const bool launched = async_progress_run(
      entry.name, phase_label,
      [entry, is_usb, system_file, local_shellui_file,
       status_holder](const AsyncProgressCallbacks &cb, uint64_t gen,
                      std::string &) -> bool {
        cb.set_progress(gen, 20, {});
        std::string source_for_import = local_shellui_file;
        std::string staged_shellui_tmp;

        if (is_usb) {
          const std::string suffix = std::to_string(gen) + ".tmp";
          const std::string staged_system_tmp =
              "/data/OnionHEN/.fb_import_stage_" + suffix;
          staged_shellui_tmp = "/user/data/OnionHEN/.fb_import_stage_" + suffix;
          if (IPC_Client::get_instance(false).copy_file(
                  system_file, staged_system_tmp) != IPC_Ret::NO_ERROR) {
            *status_holder = ImportStatus::ReadFailed;
            (void)unlink(staged_shellui_tmp.c_str());
            return false;
          }
          source_for_import = staged_shellui_tmp;
        }

        cb.set_progress(gen, 65, {});
        const ImportStatus st = import_file_to_destination(
            source_for_import, entry.name, entry.kind, g_destinations,
            entry.already_installed);
        if (!staged_shellui_tmp.empty()) {
          (void)unlink(staged_shellui_tmp.c_str());
        }
        *status_holder = st;

        if (st == ImportStatus::Completed || st == ImportStatus::Replaced) {
          cb.set_progress(gen, 85, {});
          if (entry.kind == FileKind::Sprx) {
            std::string reload_err;
            (void)IPC_Client::get_instance(false).reload_sprx(&reload_err);
          } else if (entry.kind == FileKind::Plugin &&
                     !entry.plugin_id.empty()) {
            (void)IPC_Client::get_instance(false).reload_plugin(
                entry.plugin_id);
          }
          return true;
        }

        return st == ImportStatus::AlreadySameFile;
      },
      [name = entry.name, status_holder](bool, const std::string &) {
        notify_import_status(*status_holder, name);
      });

  if (!launched) {
    notify("notify.file_browser.import_failed_fmt", entry.name.c_str());
  }
}

} // namespace

void generate_root_xml(std::string &xml_buffer, std::string_view mode_key) {
  g_session_mode = filter_mode_from_key(mode_key);
  g_page_stack.clear();
  g_root_tokens.clear();
  g_targets.clear();
  g_active_dirs.clear();
  g_page_stack.push_back(0);

  ps5ui::Node model;
  build_root_model(model);
  xml_buffer = settings::publish(model, build_root_model);
}

void generate_node_xml(std::string &xml_buffer, std::uint64_t token) {
  const auto it = g_targets.find(token);
  if (it == g_targets.end() || g_page_stack.size() >= kMaxBrowserDepth) {
    ps5ui::Page page("id_fb_page_" + std::to_string(token),
                     toolbox_i18n::tr("file_browser.title"));
    page.label("id_fb_inaccessible",
               toolbox_i18n::tr("file_browser.inaccessible"));
    xml_buffer = page.build();
    return;
  }

  ActiveDirPage active;
  active.target = it->second;
  g_active_dirs[token] = std::move(active);
  g_page_stack.push_back(token);

  ps5ui::Node model;
  build_dir_model(token, model);
  xml_buffer = settings::publish(
      model, [token](ps5ui::Node &next) { return build_dir_model(token, next); });
}

bool leave_active_page() {
  if (g_page_stack.empty())
    return false;
  const std::uint64_t leaving = g_page_stack.back();
  g_page_stack.pop_back();
  if (leaving != 0)
    g_active_dirs.erase(leaving);
  return !g_page_stack.empty();
}

OnPressResult onpress(OnPressContext &ctx) {
  ctx.dirty = false;

  if (ctx.id == "id_fb_saves_usb") {
    run_async_fs_task(
        "Backup Saves -> USB0", "/api/fs/backup_saves",
        "{\"dest\":\"/mnt/usb0/ps5_savedata_backup\"}", ctx.instance);
    return OnPressResult::Consumed;
  }
  if (ctx.id == "id_fb_saves_local") {
    run_async_fs_task(
        "Backup Saves -> Local", "/api/fs/backup_saves",
        "{\"dest\":\"/data/OnionHEN/backups/savedata\"}", ctx.instance);
    return OnPressResult::Consumed;
  }

  auto parse_tok = [](std::string_view id, std::string_view prefix,
                      std::uint64_t *tok_out) {
    if (!id.starts_with(prefix))
      return false;
    const std::string tail(id.substr(prefix.size()));
    char *end = nullptr;
    const unsigned long long t = std::strtoull(tail.c_str(), &end, 10);
    if (!end || *end != '\0' || t == 0)
      return false;
    *tok_out = static_cast<std::uint64_t>(t);
    return true;
  };

  std::uint64_t ctl_tok = 0;
  if (parse_tok(ctx.id, "id_fb_select_mode_", &ctl_tok)) {
    g_fb_select_mode = !g_fb_select_mode;
    settings::refresh(ctx.instance);
    return OnPressResult::Consumed;
  }
  if (parse_tok(ctx.id, "id_fb_select_all_", &ctl_tok)) {
    const auto it = g_active_dirs.find(ctl_tok);
    if (it != g_active_dirs.end()) {
      const std::string dir =
          join_path(it->second.target.root.system_path, it->second.target.rel_path);
      for (const auto &e : it->second.listing.entries) {
        const std::string p = join_path(dir, e.name);
        if (!is_path_selected(p))
          g_fb_selected.push_back(p);
      }
      g_fb_select_mode = true;
      onion_notify(1, "Selected %zu item(s)", g_fb_selected.size());
      settings::refresh(ctx.instance);
    }
    return OnPressResult::Consumed;
  }
  if (parse_tok(ctx.id, "id_fb_clear_sel_", &ctl_tok)) {
    g_fb_selected.clear();
    settings::refresh(ctx.instance);
    return OnPressResult::Consumed;
  }
  if (parse_tok(ctx.id, "id_fb_batch_", &ctl_tok)) {
    const auto it = g_active_dirs.find(ctl_tok);
    if (it != g_active_dirs.end()) {
      const std::string dir =
          join_path(it->second.target.root.system_path, it->second.target.rel_path);
      if (ctx.value == "select_all") {
        for (const auto &e : it->second.listing.entries) {
          const std::string p = join_path(dir, e.name);
          if (!is_path_selected(p))
            g_fb_selected.push_back(p);
        }
        g_fb_select_mode = true;
        onion_notify(1, "Selected %zu item(s)", g_fb_selected.size());
        settings::refresh(ctx.instance);
      } else if (ctx.value == "clear") {
        g_fb_selected.clear();
        settings::refresh(ctx.instance);
      } else if (g_fb_selected.empty()) {
        onion_notify(1, "No items selected");
      } else if (ctx.value == "copy" || ctx.value == "move") {
        g_fb_clip_items.clear();
        for (const auto &p : g_fb_selected)
          g_fb_clip_items.push_back({p, basename_of(p)});
        g_fb_clip_is_move = (ctx.value == "move");
        const size_t n = g_fb_clip_items.size();
        g_fb_selected.clear();
        g_fb_select_mode = false;
        onion_notify(1, "%s %zu item(s) to clipboard",
                     g_fb_clip_is_move ? "Cut" : "Copied", n);
        settings::refresh(ctx.instance);
      } else if (ctx.value == "delete") {
        std::string body = "{\"op\":\"delete\",\"items\":[";
        for (size_t i = 0; i < g_fb_selected.size(); ++i) {
          if (i > 0)
            body += ",";
          body += "{\"from\":\"" + json_esc(g_fb_selected[i]) + "\"}";
        }
        body += "]}";
        const std::string title =
            "Delete " + std::to_string(g_fb_selected.size()) + " item(s)";
        g_fb_selected.clear();
        g_fb_select_mode = false;
        run_async_fs_task(title, "/api/fs/batch", body, ctx.instance);
      } else if (ctx.value == "zip") {
        static unsigned g_zip_seq = 1;
        const std::string dest =
            (g_fb_selected.size() == 1)
                ? (g_fb_selected[0] + ".zip")
                : join_path(dir, "Archive_" + std::to_string(g_zip_seq++) + ".zip");
        std::string body = "{\"paths\":[";
        for (size_t i = 0; i < g_fb_selected.size(); ++i) {
          if (i > 0)
            body += ",";
          body += "\"" + json_esc(g_fb_selected[i]) + "\"";
        }
        body += "],\"dest\":\"" + json_esc(dest) + "\"}";
        const std::string title = basename_of(dest);
        g_fb_selected.clear();
        g_fb_select_mode = false;
        run_async_fs_task(title, "/api/fs/zip", body, ctx.instance);
      }
    }
    return OnPressResult::Consumed;
  }
  if (parse_tok(ctx.id, "id_fb_mode_", &ctl_tok)) {
    const int val = std::atoi(ctx.value.c_str());
    if (val >= 0 && val <= 6) {
      g_fb_mode = static_cast<FbActionMode>(val);
      settings::refresh(ctx.instance);
    }
    return OnPressResult::Consumed;
  }
  if (parse_tok(ctx.id, "id_fb_mkdir_", &ctl_tok)) {
    const auto it = g_active_dirs.find(ctl_tok);
    if (it != g_active_dirs.end()) {
      static unsigned g_mkdir_seq = 1;
      const std::string dir =
          join_path(it->second.target.root.system_path, it->second.target.rel_path);
      const std::string nm = "NewFolder_" + std::to_string(g_mkdir_seq++);
      std::string resp;
      const bool ok = local_http_req(
          "POST", "/api/fs/mkdir",
          "{\"path\":\"" + json_esc(join_path(dir, nm)) + "\"}", resp);
      onion_notify(1, ok ? "Created: %s" : "Mkdir failed: %s", nm.c_str());
      if (ok)
        settings::refresh(ctx.instance);
    }
    return OnPressResult::Consumed;
  }
  if (parse_tok(ctx.id, "id_fb_paste_", &ctl_tok)) {
    const auto it = g_active_dirs.find(ctl_tok);
    if (it != g_active_dirs.end() && !g_fb_clip_items.empty()) {
      const std::string dir =
          join_path(it->second.target.root.system_path, it->second.target.rel_path);
      const std::string op = g_fb_clip_is_move ? "move" : "copy";
      std::string body =
          "{\"op\":\"" + op + "\",\"conflict\":\"overwrite\",\"items\":[";
      for (size_t i = 0; i < g_fb_clip_items.size(); ++i) {
        if (i > 0)
          body += ",";
        const std::string dst = join_path(dir, g_fb_clip_items[i].name);
        body += "{\"from\":\"" + json_esc(g_fb_clip_items[i].src_path) +
                "\",\"to\":\"" + json_esc(dst) + "\"}";
      }
      body += "]}";
      const std::string title =
          std::to_string(g_fb_clip_items.size()) + " item(s)";
      run_async_fs_task(title, "/api/fs/batch", body, ctx.instance,
                        g_fb_clip_is_move);
    }
    return OnPressResult::Consumed;
  }
  if (parse_tok(ctx.id, "id_fb_curdir_", &ctl_tok)) {
    const auto it = g_active_dirs.find(ctl_tok);
    if (it != g_active_dirs.end()) {
      const std::string dir =
          join_path(it->second.target.root.system_path, it->second.target.rel_path);
      const std::string bname = basename_of(dir);
      if (g_fb_mode == FbActionMode::Copy || g_fb_mode == FbActionMode::Move) {
        g_fb_clip_is_move = (g_fb_mode == FbActionMode::Move);
        g_fb_clip_items = {{dir, bname}};
        onion_notify(1, "%s folder: %s", g_fb_clip_is_move ? "Cut" : "Copied",
                     bname.c_str());
        g_fb_mode = FbActionMode::Open;
        settings::refresh(ctx.instance);
      } else if (g_fb_mode == FbActionMode::Delete) {
        std::string resp;
        const bool ok = local_http_req(
            "POST", "/api/fs/delete",
            "{\"path\":\"" + json_esc(dir) + "\"}", resp);
        onion_notify(1, ok ? "Deleted: %s" : "Delete failed: %s", bname.c_str());
      } else if (g_fb_mode == FbActionMode::Zip) {
        run_async_fs_task(
            bname + ".zip", "/api/fs/zip",
            "{\"path\":\"" + json_esc(dir) + "\",\"dest\":\"" +
                json_esc(dir + ".zip") + "\"}",
            ctx.instance);
      } else {
        onion_notify(1, "Pick Copy, Move, Zip, or Delete in Tap File Action first");
      }
    }
    return OnPressResult::Consumed;
  }

  std::uint64_t token = 0;
  std::size_t index = 0;
  const bool is_dir_btn = parse_entry_button_id(ctx.id, kDirPrefix, &token, &index);
  const bool is_file_btn =
      !is_dir_btn && parse_entry_button_id(ctx.id, kFilePrefix, &token, &index);
  if (!is_dir_btn && !is_file_btn)
    return OnPressResult::NotMine;

  const auto it = g_active_dirs.find(token);
  if (it == g_active_dirs.end() || index >= it->second.listing.entries.size())
    return OnPressResult::Consumed;

  const DirTarget target = it->second.target;
  const BrowserEntry entry = it->second.listing.entries[index];
  if (g_fb_select_mode) {
    const std::string dir =
        join_path(target.root.system_path, target.rel_path);
    toggle_path_selected(join_path(dir, entry.name));
    settings::refresh(ctx.instance);
    return OnPressResult::Consumed;
  }
  if (entry.kind != FileKind::Directory)
    handle_file_action(target, entry, ctx.instance);
  return OnPressResult::Consumed;
}

} // namespace onion::shellui::file_browser
