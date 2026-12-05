# Host unit tests for OnionHEN shared libs + util cheats (no PS5 SDK).
# Usage (from this directory):
#   make
#   make test
#   ONION_TEST_VERBOSE=1 make test

UTIL_ROOT := $(abspath ..)
REPO_ROOT := $(abspath $(UTIL_ROOT)/../..)
THIRD_PARTY_ROOT := $(REPO_ROOT)/third_party
BUILD_DIR := $(UTIL_ROOT)/build/host-tests
BIN := $(BUILD_DIR)/onion-host-tests
TEST_DATA_ROOT := $(BUILD_DIR)/runtime

HOST_CC ?= cc
HOST_CXX ?= c++
PYTHON ?= python3
KEYSTONE_PREFIX ?=
KEYSTONE_CFLAGS := -I$(THIRD_PARTY_ROOT)/keystone/include

ifneq ($(strip $(KEYSTONE_PREFIX)),)
  KEYSTONE_LDFLAGS := -L$(KEYSTONE_PREFIX)/lib -lkeystone
else
  KEYSTONE_PKG_LIBS := $(strip $(shell pkg-config --libs keystone 2>/dev/null))
  ifneq ($(KEYSTONE_PKG_LIBS),)
    KEYSTONE_LDFLAGS := $(KEYSTONE_PKG_LIBS)
  else
    KEYSTONE_AUTO_PREFIX := $(firstword $(foreach dir,/opt/homebrew /usr/local /usr,$(if $(wildcard $(dir)/lib/libkeystone.*),$(dir))))
    KEYSTONE_LDFLAGS := $(if $(KEYSTONE_AUTO_PREFIX),-L$(KEYSTONE_AUTO_PREFIX)/lib -lkeystone,-lkeystone)
  endif
endif

DEPFLAGS := -MMD -MP
COMMON_FLAGS := -Wall -Wextra -g -O0 $(DEPFLAGS) -DONION_HOST_TEST=1 -DCBC=1 \
	-DONION_TEST_DIR=\"$(CURDIR)\" \
	-DONION_DATA_ROOT=\"$(TEST_DATA_ROOT)\" \
	-I$(UTIL_ROOT)/include \
	-I$(UTIL_ROOT)/tests \
	-I$(REPO_ROOT)/source/include \
	-I$(REPO_ROOT)/source/libonion_patch/include \
	-I$(REPO_ROOT)/source/libonion_settings/include \
	-I$(REPO_ROOT)/source/libonion_platform/include \
	-I$(REPO_ROOT)/source/libonion_payload/include \
	-I$(REPO_ROOT)/source/unpacker/include \
	-I$(REPO_ROOT)/source/libonion_conflict/include \
	-I$(REPO_ROOT)/source/libonion_proc/include \
	-I$(REPO_ROOT)/source/libonion_rtld/include \
	-I$(REPO_ROOT)/source/libonion_ipc/include \
	-I$(REPO_ROOT)/source/libonion_detour/include \
	-I$(REPO_ROOT)/source/libonion_ready \
	-I$(REPO_ROOT)/source/libonion_fps/include \
	-I$(REPO_ROOT)/source/libonion_lifecycle/include \
	-I$(REPO_ROOT)/source/libonion_sprx/include \
	-I$(REPO_ROOT)/source/libonion_plugin_ui/include \
	-I$(REPO_ROOT)/source/libonion_plugin_bridge/include \
	-I$(REPO_ROOT)/source/libonion_plugin_session/include \
	-I$(REPO_ROOT)/source/libonion_plugin_manager/include \
	-I$(REPO_ROOT)/source/daemon/include \
	-I$(THIRD_PARTY_ROOT)/cjson \
	-I$(THIRD_PARTY_ROOT)/cheat_support \
	-I$(REPO_ROOT)/source/shellui/include \
	-I$(BUILD_DIR)/generated \
	$(KEYSTONE_CFLAGS)

I18N_DIR := $(REPO_ROOT)/source/i18n
I18N_JSON := $(wildcard $(I18N_DIR)/*.json)
I18N_CATALOG := $(BUILD_DIR)/generated/toolbox_i18n_catalog.inc
NOTIFY_I18N_CATALOG := $(BUILD_DIR)/generated/notify_i18n_catalog.inc

# Linux has no <sys/event.h>. libkqueue provides kqueue/kevent.
# scripts/install-libkqueue.sh installs a build that reports a new file
# in a watched directory. The distro package does not.
UNAME_S := $(shell uname -s)
NEED_KQUEUE := $(if $(MAKECMDGOALS),$(filter-out clean test-usb-payloads,$(MAKECMDGOALS)),yes)
ifeq ($(UNAME_S),Linux)
ifneq ($(strip $(NEED_KQUEUE)),)
  ifneq ($(strip $(LIBKQUEUE_PREFIX)),)
    ifneq ($(wildcard $(LIBKQUEUE_PREFIX)/include/kqueue/sys/event.h),)
      COMMON_FLAGS += -I$(LIBKQUEUE_PREFIX)/include/kqueue
      KQUEUE_LDFLAGS := -L$(LIBKQUEUE_PREFIX)/lib -Wl,-rpath,$(LIBKQUEUE_PREFIX)/lib -lkqueue
    else
      $(error libkqueue not found under LIBKQUEUE_PREFIX=$(LIBKQUEUE_PREFIX). Run LIBKQUEUE_PREFIX=$(LIBKQUEUE_PREFIX) scripts/install-libkqueue.sh)
    endif
  else
    KQUEUE_CFLAGS := $(shell pkg-config --cflags libkqueue 2>/dev/null)
    KQUEUE_LIBS := $(shell pkg-config --libs libkqueue 2>/dev/null)
    ifneq ($(strip $(KQUEUE_CFLAGS)),)
      COMMON_FLAGS += $(KQUEUE_CFLAGS)
      KQUEUE_LDFLAGS := $(KQUEUE_LIBS)
    else ifneq ($(wildcard /usr/local/include/kqueue/sys/event.h),)
      COMMON_FLAGS += -I/usr/local/include/kqueue
      KQUEUE_LDFLAGS := -L/usr/local/lib -lkqueue
    else ifneq ($(wildcard /usr/include/kqueue/sys/event.h),)
      COMMON_FLAGS += -I/usr/include/kqueue
      KQUEUE_LDFLAGS := -lkqueue
    else
      $(error Linux host tests need libkqueue. Run scripts/install-libkqueue.sh)
    endif
  endif
endif
endif

CFLAGS := $(COMMON_FLAGS) -std=c11 -D_DEFAULT_SOURCE
CXXFLAGS := $(COMMON_FLAGS) -std=c++20 -D_DEFAULT_SOURCE
LDFLAGS := $(KEYSTONE_LDFLAGS) -pthread $(KQUEUE_LDFLAGS)

# Production sources under test (all live under $(REPO_ROOT), single source of truth)
PROD_C_SRCS := \
	$(UTIL_ROOT)/source/faulthandler.c \
	$(UTIL_ROOT)/source/util_language.c \
	$(UTIL_ROOT)/source/cheats/cheat_engine_utils.c \
	$(UTIL_ROOT)/source/cheats/cheat_engine_parser_shnext.c \
	$(UTIL_ROOT)/source/cheats/cheat_flatten.c \
	$(REPO_ROOT)/source/libonion_platform/source/base64.c \
	$(REPO_ROOT)/source/libonion_platform/source/fs.c \
	$(REPO_ROOT)/source/libonion_platform/source/tree.c \
	$(REPO_ROOT)/source/libonion_platform/source/log.c \
	$(REPO_ROOT)/source/libonion_platform/source/net.c \
	$(REPO_ROOT)/source/libonion_platform/source/notify.c \
	$(REPO_ROOT)/source/libonion_platform/source/notify_i18n.c \
	$(REPO_ROOT)/source/libonion_platform/source/sha1.c \
	$(REPO_ROOT)/source/libonion_platform/source/runtime_bins.c \
	$(REPO_ROOT)/source/libonion_ready/source/ready.c \
	$(REPO_ROOT)/source/libonion_payload/source/payload.c \
	$(REPO_ROOT)/source/libonion_payload/source/payload_config.c \
	$(REPO_ROOT)/source/libonion_conflict/source/conflict.c \
	$(REPO_ROOT)/source/libonion_patch/source/cheat_file_model.c \
	$(REPO_ROOT)/source/unpacker/source/bootstrap_cache.c

CHEAT_SUPPORT_SRCS := $(wildcard $(THIRD_PARTY_ROOT)/cheat_support/*.c)

PROD_CXX_SRCS := \
	$(UTIL_ROOT)/source/cheats/json_cheat_parser.cpp \
	$(UTIL_ROOT)/source/cheats/xml_cheat_parser.cpp \
	$(UTIL_ROOT)/source/cheats/ps_game_patch_xml_parser.cpp \
	$(UTIL_ROOT)/source/cheats/mc4_cheat_parser.cpp \
	$(UTIL_ROOT)/source/cheats/shn_ext_cheat_parser.cpp \
	$(UTIL_ROOT)/source/cheats/cheat_parser_factory.cpp \
	$(UTIL_ROOT)/source/cheats/cheat_repository.cpp \
	$(UTIL_ROOT)/source/cheats/target_patch_client.cpp \
	$(UTIL_ROOT)/source/cheats/cheat_service.cpp \
	$(UTIL_ROOT)/source/cheats/xml_patch_service.cpp \
	$(UTIL_ROOT)/source/cheats/sync/catalog_hen_collection.cpp \
	$(UTIL_ROOT)/source/cheats/sync/catalog_ps_game_patch.cpp \
	$(UTIL_ROOT)/source/cheats/sync/catalog_registry.cpp \
	$(UTIL_ROOT)/source/cheats/sync/mirror_github.cpp \
	$(UTIL_ROOT)/source/cheats/sync/mirror_cnb.cpp \
	$(UTIL_ROOT)/source/cheats/sync/mirror_factory.cpp \
	$(UTIL_ROOT)/source/cheats/sync/cheat_sync_engine.cpp \
	$(UTIL_ROOT)/source/cheats/sync/cheat_sync_service.cpp \
	$(UTIL_ROOT)/source/cheats/sync/http_transport_ps5.cpp \
	$(UTIL_ROOT)/source/cheats/sync/zip_archive.cpp \
	$(THIRD_PARTY_ROOT)/cjson/cJSON.cpp \
	$(REPO_ROOT)/source/libonion_detour/source/hde64.cpp \
	$(REPO_ROOT)/source/libonion_detour/source/hotpatch.cpp \
	$(REPO_ROOT)/source/libonion_detour/source/trampoline_arena.cpp \
	$(REPO_ROOT)/source/libonion_detour/source/x64_relocator.cpp \
	$(REPO_ROOT)/source/libonion_patch/source/cheat_applier.cpp \
	$(REPO_ROOT)/source/libonion_patch/source/patch_engine.cpp \
	$(REPO_ROOT)/source/libonion_patch/source/target_coordinator.cpp \
	$(REPO_ROOT)/source/libonion_rtld/source/rtld_inspector.cpp \
	$(REPO_ROOT)/source/libonion_settings/source/settings.cpp \
	$(REPO_ROOT)/source/libonion_ipc/source/ipc_client.cpp \
	$(REPO_ROOT)/source/libonion_ipc/source/ipc_router.cpp \
	$(REPO_ROOT)/source/libonion_ipc/source/ipc_server.cpp \
	$(REPO_ROOT)/source/libonion_plugin_manager/source/plugin_descriptor.cpp \
	$(REPO_ROOT)/source/libonion_plugin_manager/source/plugin_manager.cpp \
	$(REPO_ROOT)/source/shellui/src/hook_lifecycle.cpp \
	$(REPO_ROOT)/source/shellui/src/startup_guard.cpp \
	$(REPO_ROOT)/source/shellui/src/ps5_settings_ui.cpp \
	$(REPO_ROOT)/source/shellui/src/settings_page_update.cpp \
	$(REPO_ROOT)/source/shellui/src/toolbox_route.cpp \
	$(REPO_ROOT)/source/shellui/src/usb_payload_importer.cpp \
	$(REPO_ROOT)/source/shellui/src/toolbox_i18n.cpp \
	$(REPO_ROOT)/source/shellui/src/plugin_sprx_pages.cpp \
	$(REPO_ROOT)/source/shellui/src/pkg_installer.cpp \
	$(REPO_ROOT)/source/shellui/src/file_browser.cpp \
	$(REPO_ROOT)/source/shellui/src/dynamic_ui_xml.cpp \
	$(REPO_ROOT)/source/shellui/src/dynamic_ui_runtime.cpp \
	$(REPO_ROOT)/source/shellui/src/plugin_ui_bridge_client.cpp \
	$(REPO_ROOT)/source/shellui/src/progress_auto_return.cpp \
	$(REPO_ROOT)/source/libonion_fps/source/fps_formula.cpp \
	$(REPO_ROOT)/source/libonion_lifecycle/source/app_lifecycle.cpp \
	$(REPO_ROOT)/source/libonion_lifecycle/source/kqueue_reactor.cpp \
	$(REPO_ROOT)/source/libonion_sprx/source/sprx_loader.cpp \
	$(REPO_ROOT)/source/libonion_sprx/source/sprx_catalog.cpp \
	$(REPO_ROOT)/source/libonion_sprx/source/sprx_plugin_manager.cpp \
	$(REPO_ROOT)/source/libonion_plugin_ui/source/plugin_ui.cpp \
	$(REPO_ROOT)/source/libonion_plugin_bridge/source/plugin_ui_bridge.cpp \
	$(REPO_ROOT)/source/libonion_plugin_session/source/plugin_session.cpp \
	$(REPO_ROOT)/source/daemon/source/plugin_ipc_server.cpp \
	$(REPO_ROOT)/source/daemon/source/plugin_ui_bridge_server.cpp \
	$(REPO_ROOT)/source/daemon/source/plugin_host_services.cpp \
	$(REPO_ROOT)/source/daemon/source/plugin_directory_watcher.cpp

TEST_C_SRCS := \
	test_harness.c \
	test_support.c \
	test_cheat_utils.c \
	test_cheat_flatten.c \
	test_payload.c \
	test_payload_config.c \
	test_payload_autostart.c \
	test_conflict.c \
	test_base64.c \
	test_aes_cbc.c \
	test_hde64.c \
	test_reg_entity.c \
	test_ready.c \
	test_platform_fs.c \
	test_bootstrap_cache.c \
	test_platform_log.c \
	test_platform_net.c \
	test_platform_notify.c \
	test_util_language.c \
	test_hijack_retry.c \
	test_fault_policy.c \
	stubs/host_stubs.c

TEST_CXX_SRCS := \
	test_cheat_parsers.cpp \
	test_cheat_repository.cpp \
	test_cheat_applier.cpp \
	test_git_mirror_factory.cpp \
	test_cheat_catalog.cpp \
	test_cheat_sync.cpp \
	test_settings.cpp \
	test_msg_protocol.cpp \
	test_app_jailbreak_policy.cpp \
	test_big_app_collect_policy.cpp \
	test_debug_settings_route_policy.cpp \
	test_ipc_harden.cpp \
	test_ps5_settings_ui.cpp \
	test_toolbox_route.cpp \
	test_usb_payload_importer.cpp \
	test_onpress_policy.cpp \
	test_toolbox_helpers.cpp \
	test_toolbox_i18n.cpp \
	test_toolbox_injection.cpp \
	test_overlay_text_metrics.cpp \
	test_overlay_layout.cpp \
	test_overlay_bar_cache.cpp \
	test_fps_formula.cpp \
	test_app_lifecycle.cpp \
	test_sprx_loader.cpp \
	test_sprx_catalog.cpp \
	test_sprx_plugin_manager.cpp \
	test_plugin_ui.cpp \
	test_plugin_sprx_pages.cpp \
	test_file_browser.cpp \
	test_plugin_progress.cpp \
	test_progress_auto_return.cpp \
	test_settings_page_update.cpp \
	test_plugin_manager.cpp \
	test_trampoline_arena.cpp \
	test_hook_lifecycle.cpp \
	test_startup_guard.cpp \
	test_xml_patch_service.cpp \
	test_target_coordinator.cpp \
	test_rtld_inspector.cpp \
	test_hotpatch.cpp \
	test_x64_relocator.cpp \
	test_main.cpp

PROD_C_OBJS := $(patsubst $(REPO_ROOT)/%.c,$(BUILD_DIR)/prod/%.o,$(PROD_C_SRCS))
CHEAT_SUPPORT_OBJS := $(patsubst $(REPO_ROOT)/%.c,$(BUILD_DIR)/prod/%.o,$(CHEAT_SUPPORT_SRCS))
PROD_CXX_OBJS := $(patsubst $(REPO_ROOT)/%.cpp,$(BUILD_DIR)/prod/%.o,$(PROD_CXX_SRCS))
TEST_C_OBJS := $(patsubst %.c,$(BUILD_DIR)/tests/%.o,$(TEST_C_SRCS))
TEST_CXX_OBJS := $(patsubst %.cpp,$(BUILD_DIR)/tests/%.o,$(TEST_CXX_SRCS))

ALL_OBJS := $(PROD_C_OBJS) $(CHEAT_SUPPORT_OBJS) $(PROD_CXX_OBJS) $(TEST_C_OBJS) $(TEST_CXX_OBJS)

# Soften third_party noise
THIRD_PARTY_FLAGS := -Wno-error -Wno-unused-function -Wno-sign-compare \
	-Wno-unused-parameter -Wno-missing-field-initializers

.PHONY: all test test-usb-payloads clean

all: $(BIN)

test: $(BIN)
	cd $(CURDIR) && ONION_TEST_ROOT=$(CURDIR) $(BIN)

USB_TEST_BIN := $(BUILD_DIR)/onion-usb-payload-tests
USB_TEST_OBJS := $(BUILD_DIR)/tests/test_harness.o \
	$(BUILD_DIR)/tests/test_usb_payload_importer_main.o \
	$(BUILD_DIR)/prod/source/shellui/src/usb_payload_importer.o

test-usb-payloads: $(USB_TEST_BIN)
	$(USB_TEST_BIN)

$(USB_TEST_BIN): $(USB_TEST_OBJS)
	$(HOST_CXX) -o $@ $^

$(BUILD_DIR)/tests/test_usb_payload_importer_main.o: test_usb_payload_importer.cpp | $(BUILD_DIR)
	@mkdir -p $(dir $@)
	$(HOST_CXX) $(CXXFLAGS) -DONION_USB_PAYLOAD_TEST_MAIN -c -o $@ $<

$(BIN): $(ALL_OBJS) | $(BUILD_DIR)
	$(HOST_CXX) -o $@ $^ $(LDFLAGS)

$(I18N_CATALOG): $(I18N_DIR)/generate_catalog.py $(I18N_JSON) | $(BUILD_DIR)
	@mkdir -p $(dir $@)
	$(PYTHON) $(I18N_DIR)/generate_catalog.py \
		--locales-dir $(I18N_DIR) \
		--catalog toolbox \
		--output $@

$(NOTIFY_I18N_CATALOG): $(I18N_DIR)/generate_catalog.py $(I18N_JSON) | $(BUILD_DIR)
	@mkdir -p $(dir $@)
	$(PYTHON) $(I18N_DIR)/generate_catalog.py \
		--locales-dir $(I18N_DIR) \
		--catalog notifications \
		--output $@

# Per-file flags and generated-header dependencies
$(BUILD_DIR)/prod/third_party/%.o: CFLAGS += $(THIRD_PARTY_FLAGS)
$(BUILD_DIR)/prod/third_party/%.o: CXXFLAGS += $(THIRD_PARTY_FLAGS)
$(BUILD_DIR)/prod/source/util/source/cheats/cheat_engine_parser_shnext.o: CFLAGS += -Wno-unused-function
$(BUILD_DIR)/prod/source/shellui/src/usb_payload_importer.o: CXXFLAGS += -Dlink=onion_test_usb_link
$(BUILD_DIR)/prod/source/libonion_platform/source/notify_i18n.o: $(NOTIFY_I18N_CATALOG)
$(BUILD_DIR)/prod/source/shellui/src/toolbox_i18n.o: $(I18N_CATALOG)
$(BUILD_DIR)/prod/source/shellui/src/plugin_sprx_pages.o: $(I18N_CATALOG)
$(BUILD_DIR)/prod/source/shellui/src/file_browser.o: $(I18N_CATALOG)
$(BUILD_DIR)/tests/test_payload_autostart.o: CFLAGS += -I$(REPO_ROOT)/source/bootstrapper/include

$(BUILD_DIR)/prod/%.o: $(REPO_ROOT)/%.c | $(BUILD_DIR)
	@mkdir -p $(dir $@)
	$(HOST_CC) $(CFLAGS) -c -o $@ $<

$(BUILD_DIR)/prod/%.o: $(REPO_ROOT)/%.cpp | $(BUILD_DIR)
	@mkdir -p $(dir $@)
	$(HOST_CXX) $(CXXFLAGS) -c -o $@ $<

$(BUILD_DIR)/tests/%.o: %.c | $(BUILD_DIR)
	@mkdir -p $(dir $@)
	$(HOST_CC) $(CFLAGS) -c -o $@ $<

$(BUILD_DIR)/tests/%.o: %.cpp | $(BUILD_DIR)
	@mkdir -p $(dir $@)
	$(HOST_CXX) $(CXXFLAGS) -c -o $@ $<

$(BUILD_DIR):
	mkdir -p $(BUILD_DIR)

clean:
	rm -rf $(BUILD_DIR)

# Header dependencies generated by -MMD; keeps rebuilds correct.
-include $(shell find $(BUILD_DIR) -name '*.d' 2>/dev/null)
