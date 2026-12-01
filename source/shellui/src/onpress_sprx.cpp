#include "onpress.hpp"

#include "external_sprx_ui.hpp"
#include "plugin_progress.hpp"
#include "plugin_sprx_pages.hpp"
#include "settings_page_refresh.hpp"
#include "shellui_state.hpp"
#include "toolbox_i18n.hpp"

namespace {

OnPressResult external_sprx_control(OnPressContext &ctx) {
  ctx.dirty = false;

  /* BREW_SPRX_LOAD retries up to 3 x 5s = 15s in daemon; always run off UI thread. */
  std::string load_sprx_id;
  if (onion::shellui::plugin_pages::split_control_id(
          ctx.id, onion::shellui::plugin_pages::kSprxLoadPrefix, load_sprx_id,
          1, 31)) {
    auto shared_inventory =
        std::make_shared<std::vector<SprxInventoryItem>>();
    const std::string phase_label = toolbox_i18n::tr("sprx.load_now");
    const bool launched = async_progress_run(
        load_sprx_id, phase_label,
        [load_sprx_id, shared_inventory](const AsyncProgressCallbacks &cb,
                                         uint64_t gen,
                                         std::string &detail) -> bool {
          cb.set_progress(gen, 25, {});
          IPC_Client &ipc = IPC_Client::get_instance(false);
          if (!ipc.load_sprx(load_sprx_id, &detail)) {
            return false;
          }
          cb.set_progress(gen, 85, {});
          (void)ipc.list_sprx(*shared_inventory);
          return true;
        },
        [load_sprx_id, shared_inventory](bool ok, const std::string &detail) {
          if (ok) {
            if (!shared_inventory->empty()) {
              g_ui.external_sprx = std::move(*shared_inventory);
            }
            const std::string msg =
                toolbox_i18n::format("sprx.loaded_fmt", load_sprx_id.c_str());
            notify("%s", msg.c_str());
          } else {
            const std::string msg =
                detail.empty()
                    ? toolbox_i18n::format("sprx.operation_failed_fmt",
                                           load_sprx_id.c_str())
                    : toolbox_i18n::format("sprx.operation_failed_reason_fmt",
                                           load_sprx_id.c_str(), detail.c_str());
            notify("%s", msg.c_str());
          }
        });
    if (!launched) {
      const std::string msg = toolbox_i18n::format("sprx.operation_failed_fmt",
                                                   load_sprx_id.c_str());
      notify("%s", msg.c_str());
    }
    return OnPressResult::Consumed;
  }

  const onion::shellui::external_sprx::DispatchResult result =
      onion::shellui::external_sprx::dispatch(ctx.id, ctx.value);
  if (!result.owned)
    return OnPressResult::NotMine;

  onion::shellui::settings::refresh(ctx.instance);

  using onion::shellui::external_sprx::Action;
  if (!result.success) {
    const std::string target = result.id.empty() ? std::string("catalog")
                                                 : result.id;
    const std::string message =
        result.error.empty()
            ? toolbox_i18n::format("sprx.operation_failed_fmt", target.c_str())
            : toolbox_i18n::format("sprx.operation_failed_reason_fmt",
                                   target.c_str(), result.error.c_str());
    notify("%s", message.c_str());
    return OnPressResult::Consumed;
  }

  switch (result.action) {
  case Action::EnabledChanged:
    if (result.was_loaded && !result.toggle_value) {
      const std::string message = toolbox_i18n::format(
          "sprx.disabled_loaded_fmt", result.id.c_str());
      notify("%s", message.c_str());
    }
    return OnPressResult::Consumed;
  case Action::AutoStartChanged:
    return OnPressResult::Consumed;
  case Action::LoadNow: {
    const std::string message =
        toolbox_i18n::format("sprx.loaded_fmt", result.id.c_str());
    notify("%s", message.c_str());
    return OnPressResult::Consumed;
  }
  case Action::Reloaded: {
    const std::string message = toolbox_i18n::tr("sprx.reloaded");
    notify("%s", message.c_str());
    return OnPressResult::Consumed;
  }
  case Action::BoundCurrent:
  case Action::BoundAll: {
    const std::string message =
        toolbox_i18n::format("sprx.bound_fmt", result.id.c_str());
    notify("%s", message.c_str());
    return OnPressResult::Consumed;
  }
  case Action::Deleted: {
    const std::string message =
        toolbox_i18n::format("sprx.deleted_fmt", result.id.c_str());
    notify("%s", message.c_str());
    return OnPressResult::Consumed;
  }
  case Action::None:
    return OnPressResult::Consumed;
  }
  return OnPressResult::Consumed;
}

const OnPressPrefixEntry kSprxPrefix[] = {
    {"id_external_sprx_", external_sprx_control},
};

} // namespace

const OnPressPrefixEntry *onpress_sprx_prefix(size_t *count) {
  *count = sizeof(kSprxPrefix) / sizeof(kSprxPrefix[0]);
  return kSprxPrefix;
}
