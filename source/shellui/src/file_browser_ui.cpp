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

#include <cstdint>
#include <cstdlib>
#include <map>
#include <memory>
#include <string>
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

  if (entry.kind == FileKind::Other) {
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
