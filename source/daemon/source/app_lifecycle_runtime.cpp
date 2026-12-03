/* Copyright (C) 2026 OnionHEN / LightningMods */

#include "app_lifecycle_runtime.hpp"
#include "daemon_ops.hpp"
#include "force_120hz.hpp"
#include "sprx_plugin_manager_runtime.hpp"
#include "target_patch_runtime.hpp"

#include <onion/app_lifecycle.hpp>
#include <onion/log.h>
#include <onion/proc_query.h>

extern "C" {
int sceKernelGetProcessName(int pid, char *name);
}

namespace onion::daemon::app_lifecycle {
namespace {

onion::target::BigAppPipelineCallbacks make_pipeline_callbacks() {
  onion::target::BigAppPipelineCallbacks cb{};
  cb.on_session_begin = [](const onion::target::TargetIdentity &id) {
    if (!app_jailbreak_on_big_app_started(id.pid, id.app_id,
                                          id.title_id.c_str())) {
      LOG_WARN("[lifecycle] AppJailbreak did not acknowledge BigAppStarted "
               "pid=%d tid=%s; continuing session pipeline",
               static_cast<int>(id.pid), id.title_id.c_str());
    }
  };
  cb.prepare_launch_patches = target_runtime::prepare_launch_patches;
  cb.want_force_120hz = [](const onion::target::TargetIdentity &id) {
    return force_120hz::want_game_hooks(id.title_id);
  };
  cb.is_videoout_mapped = force_120hz::is_videoout_mapped;
  cb.apply_force_120hz_locked = [](const onion::target::TargetIdentity &id) {
    return force_120hz::apply_game_hooks_locked(id.pid, id.title_id,
                                                id.generation);
  };
  cb.step_launch_patches = target_runtime::step_launch_patches;
  cb.finalize_launch_patches = target_runtime::finalize_launch_patches;
  cb.expects_app_jailbreak = [](const onion::target::TargetIdentity &id) {
    return app_jailbreak_expects_target(id.title_id);
  };
  cb.has_auto_start_sprx = [](const onion::target::TargetIdentity &id) {
    return sprx_plugins::has_auto_start_for(id.pid, id.title_id);
  };
  cb.are_sprx_nids_ready = sprx_plugins::are_nids_ready;
  cb.reconcile_auto_start_sprx =
      [](const onion::target::TargetIdentity &id,
         const onion::target::SessionCancelToken &token) {
        sprx_plugins::reconcile_for_session(id.pid, id.title_id, token);
      };
  cb.on_session_exited = [](pid_t pid, uint32_t app_id,
                            std::string_view title_id) {
    force_120hz::on_big_app_exited(pid);
    target_runtime::handle_patch_clear(pid, title_id);
    sprx_plugins::on_big_app_exited(pid, app_id, title_id);
    const std::string tid(title_id);
    if (!app_jailbreak_on_big_app_exited(pid, app_id, tid.c_str())) {
      LOG_WARN("[lifecycle] AppJailbreak did not acknowledge BigAppExited "
               "pid=%d tid=%s",
               static_cast<int>(pid), tid.c_str());
    }
  };
  return cb;
}

class BigAppCoordinatorSubscriber final : public onion::lifecycle::ISubscriber {
public:
  BigAppCoordinatorSubscriber()
      : coordinator_(target_runtime::cred_manager(),
                     make_pipeline_callbacks()) {}

  int priority() const noexcept override { return 10; }

  bool on_event(const onion::lifecycle::Event &event) noexcept override {
    switch (event.type) {
    case onion::lifecycle::EventType::BigAppStarted: {
      onion::target::TargetIdentity id{};
      id.pid = event.app.pid;
      id.app_id = event.app.app_id;
      id.generation = onion_proc_generation(event.app.pid);
      id.title_id = event.app.title_id;
      char proc_name[64] = {};
      if (event.app.pid > 0 &&
          sceKernelGetProcessName(event.app.pid, proc_name) == 0) {
        id.process_name = proc_name;
      }
      coordinator_.on_big_app_started(std::move(id));
      fps_sampler_notify_state_changed();
      break;
    }
    case onion::lifecycle::EventType::BigAppExited:
      coordinator_.on_big_app_exited(event.app.pid, event.app.app_id,
                                     event.app.title_id);
      fps_sampler_notify_state_changed();
      break;
    }
    return true;
  }

  void stop() { coordinator_.stop(); }

private:
  onion::target::BigAppSessionCoordinator coordinator_;
};

struct Runtime {
  BigAppCoordinatorSubscriber coordinator_subscriber;
  onion::lifecycle::Dispatcher dispatcher;

  Runtime() : dispatcher(32) {
    (void)dispatcher.subscribe(coordinator_subscriber);
  }
};

Runtime &runtime() {
  static Runtime value;
  return value;
}

bool publish(onion::lifecycle::EventType type, pid_t pid, uint32_t app_id,
             std::string_view title_id) {
  onion::lifecycle::Event event;
  event.type = type;
  event.app.pid = pid;
  event.app.app_id = app_id;
  event.app.title_id = title_id;
  if (!runtime().dispatcher.publish(std::move(event))) {
    LOG_WARN("[lifecycle] dropped event type=%u pid=%d tid=%.*s",
             static_cast<unsigned>(type), static_cast<int>(pid),
             static_cast<int>(title_id.size()), title_id.data());
    return false;
  }
  return true;
}

} // namespace

bool start() {
  const bool started = runtime().dispatcher.start();
  if (!started)
    LOG_ERROR("[lifecycle] dispatcher start failed");
  return started;
}

void stop() {
  runtime().dispatcher.stop();
  runtime().coordinator_subscriber.stop();
}

bool publish_big_app_started(pid_t pid, uint32_t app_id,
                             std::string_view title_id) {
  return publish(onion::lifecycle::EventType::BigAppStarted, pid, app_id,
                 title_id);
}

bool publish_big_app_exited(pid_t pid, uint32_t app_id,
                            std::string_view title_id) {
  return publish(onion::lifecycle::EventType::BigAppExited, pid, app_id,
                 title_id);
}

} // namespace onion::daemon::app_lifecycle
