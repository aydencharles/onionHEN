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
struct FbClipboard {
  bool valid = false;
  bool is_move = false;
  std::string src_path;
  std::string name;
};
FbActionMode g_fb_mode = FbActionMode::Open;
FbClipboard g_fb_clip{};

const char *fb_mode_label(FbActionMode m) {
  switch (m) {
    case FbActionMode::Open: return "Mode: Open / Default (Press X to switch)";
    case FbActionMode::Copy: return "Mode: Copy to Clipboard (Press X to switch)";
    case FbActionMode::Move: return "Mode: Move / Cut (Press X to switch)";
    case FbActionMode::Delete: return "Mode: Delete File/Folder (Press X to switch)";
    case FbActionMode::Zip: return "Mode: Compress to .zip (Press X to switch)";
    case FbActionMode::Unzip: return "Mode: Extract .zip Here (Press X to switch)";
    case FbActionMode::InjectElf: return "Mode: Inject .elf/.bin (Press X to switch)";
  }
  return "Mode: Open / Default";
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
        if (ok && clear_clip_on_ok)
          g_fb_clip = {};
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
    page.button("id_fb_mode_" + tok_s, fb_mode_label(g_fb_mode),
                "Active directory: " + title, std::nullopt, mode_icon);
    if (g_fb_mode == FbActionMode::Copy || g_fb_mode == FbActionMode::Move ||
        g_fb_mode == FbActionMode::Delete || g_fb_mode == FbActionMode::Zip) {
      page.button("id_fb_curdir_" + tok_s,
                  "Apply Mode to THIS Folder", title, std::nullopt, mode_icon);
    }
    if (g_fb_clip.valid) {
      page.button("id_fb_paste_" + tok_s,
                  std::string(g_fb_clip.is_move ? "Move Here: " : "Paste Here: ") +
                      g_fb_clip.name,
                  "From: " + g_fb_clip.src_path, std::nullopt,
                  "/user/data/OnionHEN/assets/icon_xml_tool.png");
    }
    page.button("id_fb_mkdir_" + tok_s, "New Folder",
                "Create a new folder in " + title, std::nullopt,
                "/user/data/OnionHEN/assets/icon_xml_folder.png");
  }
  fill_file_browser_dir_page(
      page, token, active.listing,
      [&](std::size_t, const std::string &dir_name) {
        return node_xml_name(ensure_child_token(active, dir_name));
      });
  model = page.root();
  return true;
}

bool parse_file_button_id(std::string_view id, std::uint64_t *token_out,
                          std::size_t *index_out) {
  if (!id.starts_with(kFilePrefix))
    return false;
  const std::string_view tail = id.substr(kFilePrefix.size());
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
      g_fb_clip = {true, g_fb_mode == FbActionMode::Move, system_file, entry.name};
      onion_notify(1, "%s: %s", g_fb_clip.is_move ? "Cut" : "Copied",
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
  if (parse_tok(ctx.id, "id_fb_mode_", &ctl_tok)) {
    const int next = (static_cast<int>(g_fb_mode) + 1) % 7;
    g_fb_mode = static_cast<FbActionMode>(next);
    settings::refresh(ctx.instance);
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
    if (it != g_active_dirs.end() && g_fb_clip.valid) {
      const std::string dir =
          join_path(it->second.target.root.system_path, it->second.target.rel_path);
      const std::string dst = join_path(dir, g_fb_clip.name);
      const std::string op = g_fb_clip.is_move ? "move" : "copy";
      const std::string body = "{\"op\":\"" + op + "\",\"overwrite\":true,\"items\":[{\"from\":\"" +
                               json_esc(g_fb_clip.src_path) + "\",\"to\":\"" +
                               json_esc(dst) + "\"}]}";
      run_async_fs_task(g_fb_clip.name, "/api/fs/batch", body, ctx.instance,
                        g_fb_clip.is_move);
    }
    return OnPressResult::Consumed;
  }
  if (parse_tok(ctx.id, "id_fb_curdir_", &ctl_tok)) {
    const auto it = g_active_dirs.find(ctl_tok);
    if (it != g_active_dirs.end()) {
      const std::string dir =
          join_path(it->second.target.root.system_path, it->second.target.rel_path);
      const size_t sl = dir.find_last_of('/');
      const std::string bname = (sl == std::string::npos || sl + 1 >= dir.size())
                                    ? std::string("folder")
                                    : dir.substr(sl + 1);
      if (g_fb_mode == FbActionMode::Copy || g_fb_mode == FbActionMode::Move) {
        g_fb_clip = {true, g_fb_mode == FbActionMode::Move, dir, bname};
        onion_notify(1, "%s folder: %s", g_fb_clip.is_move ? "Cut" : "Copied",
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
      }
    }
    return OnPressResult::Consumed;
  }

  std::uint64_t token = 0;
  std::size_t index = 0;
  if (!parse_file_button_id(ctx.id, &token, &index))
    return OnPressResult::NotMine;

  const auto it = g_active_dirs.find(token);
  if (it == g_active_dirs.end() || index >= it->second.listing.entries.size())
    return OnPressResult::Consumed;

  const DirTarget target = it->second.target;
  const BrowserEntry entry = it->second.listing.entries[index];
  if (entry.kind != FileKind::Directory)
    handle_file_action(target, entry, ctx.instance);
  return OnPressResult::Consumed;
}

} // namespace onion::shellui::file_browser
