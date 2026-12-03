#include "test_harness.h"

#include "dynamic_ui_xml.hpp"
#include "dynamic_ui_runtime.hpp"
#include "ps5_settings_ui.hpp"
#include "plugin_ipc_server.hpp"
#include "plugin_host_services.hpp"
#include "plugin_ui_bridge_client.hpp"
#include "plugin_ui_bridge_server.hpp"
#include <onion/ipc_server.hpp>
#include <onion/platform.h>
#include <onion/plugin_session.hpp>
#include <onion/plugin_ui.hpp>
#include <onion/plugin_ui_bridge.hpp>

#include <atomic>
#include <cstdint>
#include <fcntl.h>
#include <map>
#include <string>
#include <sys/socket.h>
#include <sys/stat.h>
#include <thread>
#include <unistd.h>
#include <vector>

using onion::plugin_ui::BindingKind;
using onion::plugin_ui::NodeKind;
using onion::plugin_ui::ValueType;

namespace {

bool g_action_received = false;
uint64_t g_published_generation = 0;

class TestEventSource final : public onion::plugin_session::EventSource {
public:
  onion::plugin_ui::WireResponse poll(std::string_view owner) override {
    polled_owner.assign(owner);
    if (event.empty())
      return {onion::plugin_ui::Status::NotFound, {}};
    std::vector<uint8_t> result = std::move(event);
    return {onion::plugin_ui::Status::Ok, std::move(result)};
  }

  void disconnect(std::string_view owner) override {
    disconnected_owner.assign(owner);
    event.clear();
  }

  std::vector<uint8_t> event;
  std::string polled_owner;
  std::string disconnected_owner;
};

class TestHostServices final : public onion::plugin_session::HostServices {
public:
  onion::plugin_ui::Status log(std::string_view owner, uint32_t level,
                               std::string_view message) override {
    logged.push_back(std::string(owner) + ":" + std::to_string(level) + ":" +
                     std::string(message));
    return onion::plugin_ui::Status::Ok;
  }

  onion::plugin_ui::Status notify(std::string_view owner,
                                  std::string_view message) override {
    notifications.push_back(std::string(owner) + ":" + std::string(message));
    return onion::plugin_ui::Status::Ok;
  }

  onion::plugin_ui::Status config_get(std::string_view owner,
                                      std::string_view key,
                                      std::vector<uint8_t> &value) override {
    const auto found = config.find(std::string(owner) + "/" + std::string(key));
    if (found == config.end()) return onion::plugin_ui::Status::NotFound;
    value.assign(found->second.begin(), found->second.end());
    return onion::plugin_ui::Status::Ok;
  }

  onion::plugin_ui::Status config_set(std::string_view owner,
                                      std::string_view key,
                                      std::string_view value) override {
    config[std::string(owner) + "/" + std::string(key)] = std::string(value);
    return onion::plugin_ui::Status::Ok;
  }

  std::vector<std::string> logged;
  std::vector<std::string> notifications;
  std::map<std::string, std::string> config;
};

bool action_sink(onion::plugin_ui::Handle, const onion::plugin_ui::Node &node,
                 std::string_view, void *) {
  g_action_received = node.id == "reload";
  return g_action_received;
}

void snapshot_sink(const onion::plugin_ui::RegistrySnapshot &snapshot, void *) {
  g_published_generation = snapshot.generation;
}

uint32_t read_u32(const std::vector<uint8_t> &bytes, size_t offset = 0) {
  return static_cast<uint32_t>(bytes[offset]) |
         (static_cast<uint32_t>(bytes[offset + 1]) << 8) |
         (static_cast<uint32_t>(bytes[offset + 2]) << 16) |
         (static_cast<uint32_t>(bytes[offset + 3]) << 24);
}

uint64_t read_u64(const std::vector<uint8_t> &bytes, size_t offset = 0) {
  uint64_t value = 0;
  for (unsigned i = 0; i < 8; ++i)
    value |= static_cast<uint64_t>(bytes[offset + i]) << (i * 8);
  return value;
}

void put_u16(std::vector<uint8_t> &out, uint16_t value) {
  out.push_back(static_cast<uint8_t>(value));
  out.push_back(static_cast<uint8_t>(value >> 8));
}

void put_u32(std::vector<uint8_t> &out, uint32_t value) {
  for (unsigned i = 0; i < 4; ++i)
    out.push_back(static_cast<uint8_t>(value >> (i * 8)));
}

void put_u64(std::vector<uint8_t> &out, uint64_t value) {
  for (unsigned i = 0; i < 8; ++i)
    out.push_back(static_cast<uint8_t>(value >> (i * 8)));
}

void patch_u32(std::vector<uint8_t> &out, size_t offset, uint32_t value) {
  for (unsigned i = 0; i < 4; ++i)
    out[offset + i] = static_cast<uint8_t>(value >> (i * 8));
}

struct EncodedNode {
  NodeKind kind;
  uint32_t flags = 0;
  ValueType value_type = ValueType::None;
  BindingKind binding = BindingKind::None;
  int64_t min_value = 0;
  int64_t max_value = 0;
  uint32_t min_length = 0;
  uint32_t max_length = 0;
  std::string id;
  std::string parent;
  std::string title;
  std::string description;
  std::string target;
  std::string binding_key;
  std::string value;
};

void append_node(std::vector<uint8_t> &out, const EncodedNode &node) {
  const std::string *texts[] = {&node.id, &node.parent, &node.title,
                                &node.description, &node.target,
                                &node.binding_key, &node.value};
  uint32_t record_size = onion::plugin_ui::kNodeHeaderSize;
  for (const std::string *text : texts)
    record_size += static_cast<uint32_t>(text->size());
  put_u32(out, record_size);
  put_u16(out, static_cast<uint16_t>(node.kind));
  put_u16(out, 0);
  put_u32(out, node.flags);
  put_u32(out, static_cast<uint32_t>(node.value_type));
  put_u32(out, static_cast<uint32_t>(node.binding));
  put_u64(out, static_cast<uint64_t>(node.min_value));
  put_u64(out, static_cast<uint64_t>(node.max_value));
  put_u32(out, node.min_length);
  put_u32(out, node.max_length);
  for (const std::string *text : texts)
    put_u16(out, static_cast<uint16_t>(text->size()));
  put_u16(out, 0);
  for (const std::string *text : texts)
    out.insert(out.end(), text->begin(), text->end());
}

std::vector<uint8_t> make_document(std::string plugin_id = "TEST00001") {
  const std::string contribution = "settings";
  const std::string title = "Plugin & Settings";
  const std::string description = "Dynamic settings";
  const std::string root = "main";
  std::vector<EncodedNode> nodes = {
      {NodeKind::Page, 0, ValueType::None, BindingKind::None, 0, 0, 0, 0,
       "main", "", "Main", "", "", "", ""},
      {NodeKind::Page, 0, ValueType::None, BindingKind::None, 0, 0, 0, 0,
       "advanced", "", "Advanced", "", "", "", ""},
      {NodeKind::Toggle, 0, ValueType::Bool, BindingKind::Config, 0, 0, 0, 0,
       "enabled", "main", "Enabled", "Enable service", "", "enabled", "true"},
      {NodeKind::Menu, 0, ValueType::None, BindingKind::None, 0, 0, 0, 0,
       "advanced_menu", "main", "Advanced", "", "advanced", "", ""},
      {NodeKind::Input, 0, ValueType::Integer, BindingKind::Event, 1, 65535, 1, 5,
       "port", "advanced", "Port", "", "", "port_changed", "1337"},
      {NodeKind::List, 0, ValueType::String, BindingKind::Event, 0, 0, 0, 0,
       "mode", "advanced", "Mode", "", "", "mode_changed", "safe"},
      {NodeKind::ListItem, 0, ValueType::String, BindingKind::None, 0, 0, 0, 0,
       "safe", "mode", "Safe", "", "", "", "safe"},
      {NodeKind::Action, 0, ValueType::None, BindingKind::Event, 0, 0, 0, 0,
       "reload", "advanced", "Reload", "", "", "reload", ""},
  };

  std::vector<uint8_t> out;
  put_u32(out, onion::plugin_ui::kDocumentMagic);
  put_u16(out, onion::plugin_ui::kWireVersion);
  put_u16(out, onion::plugin_ui::kDocumentHeaderSize);
  put_u32(out, 0);
  put_u32(out, static_cast<uint32_t>(nodes.size()));
  put_u32(out, 0);
  put_u32(out, 10);
  const std::string *metadata[] = {&plugin_id, &contribution, &title,
                                   &description, &root};
  for (const std::string *text : metadata)
    put_u16(out, static_cast<uint16_t>(text->size()));
  put_u16(out, 0);
  for (const std::string *text : metadata)
    out.insert(out.end(), text->begin(), text->end());
  for (const EncodedNode &node : nodes) append_node(out, node);
  patch_u32(out, 8, static_cast<uint32_t>(out.size()));
  return out;
}

std::vector<uint8_t> make_hello(std::string_view owner,
                                uint32_t capabilities) {
  std::vector<uint8_t> payload;
  put_u32(payload, onion::plugin_session::kPluginAbiVersion);
  put_u32(payload, capabilities);
  put_u16(payload, static_cast<uint16_t>(owner.size()));
  put_u16(payload, 0);
  payload.insert(payload.end(), owner.begin(), owner.end());
  return payload;
}

onion::plugin_session::Frame make_frame(
    uint32_t request_id, uint16_t command,
    std::span<const uint8_t> payload = {}) {
  onion::plugin_session::Frame frame;
  frame.command = command;
  frame.request_id = request_id;
  frame.status = 0;
  frame.payload.assign(payload.begin(), payload.end());
  return frame;
}

onion::plugin_session::Frame round_trip(
    int socket, uint32_t request_id, uint16_t command,
    std::span<const uint8_t> payload = {}) {
  onion::wire::FrameHeader req_header{};
  req_header.channel = onion::wire::Channel::PluginSession;
  req_header.command = command;
  req_header.request_id = request_id;
  req_header.status = 0;
  req_header.payload_size = static_cast<uint32_t>(payload.size());
  if (!onion::ipc_send_frame(socket, req_header, payload,
                             onion::plugin_session::kMaxPayloadSize)) {
    return {};
  }
  onion::wire::FrameHeader resp_header{};
  std::vector<uint8_t> resp_payload;
  if (!onion::ipc_recv_frame(socket, onion::wire::Channel::PluginSession,
                             onion::plugin_session::kMaxPayloadSize,
                             resp_header, resp_payload)) {
    return {};
  }
  return {static_cast<uint16_t>(resp_header.command), resp_header.request_id,
          resp_header.status, std::move(resp_payload)};
}

int32_t response_status(const onion::plugin_session::Frame &response) {
  return response.status;
}

int test_registry_and_renderer(void) {
  onion::plugin_ui::Registry registry;
  const std::vector<uint8_t> encoded = make_document();
  auto registered = registry.register_encoded("TEST00001", encoded);
  TEST_ASSERT_EQ_INT(static_cast<int>(onion::plugin_ui::Status::Ok),
                     static_cast<int>(registered.status));
  TEST_ASSERT_TRUE(registered.handle != 0);

  const auto snapshot = registry.snapshot();
  TEST_ASSERT_EQ_U64(1, snapshot.generation);
  const auto *entry = snapshot.find(registered.handle);
  TEST_ASSERT_TRUE(entry != nullptr && entry->document != nullptr);

  const auto profile =
      onion::shellui::dynamic_ui::FirmwareProfile::for_system_version(0x09000000);
  auto rendered = onion::shellui::dynamic_ui::render_page(
      *entry->document, "main", profile);
  TEST_ASSERT_EQ_INT(
      static_cast<int>(onion::shellui::dynamic_ui::RenderStatus::Ok),
      static_cast<int>(rendered.status));
  TEST_ASSERT_TRUE(rendered.xml.find("Plugin &amp; Settings") == std::string::npos);
  TEST_ASSERT_TRUE(rendered.xml.find("title=\"Main\"") != std::string::npos);
  TEST_ASSERT_TRUE(rendered.xml.find("toggle_switch") != std::string::npos);
  TEST_ASSERT_TRUE(rendered.xml.find("value=\"1\"") != std::string::npos);
  TEST_ASSERT_TRUE(rendered.xml.find("onion_ui_") != std::string::npos);

  const std::string advanced_resource =
      onion::shellui::dynamic_ui::resource_name(*entry->document, "advanced");
  std::string page_id;
  const auto *resolved = onion::shellui::dynamic_ui::resolve_resource(
      snapshot, advanced_resource, &page_id);
  TEST_ASSERT_TRUE(resolved != nullptr);
  TEST_ASSERT_STREQ("advanced", page_id.c_str());

  const std::string toggle_id =
      onion::shellui::dynamic_ui::control_id(*entry->document, "enabled");
  const auto *toggle = onion::shellui::dynamic_ui::resolve_control(
      *entry->document, "main", toggle_id);
  TEST_ASSERT_TRUE(toggle != nullptr && toggle->kind == NodeKind::Toggle);

  onion::shellui::dynamic_ui::configure(0x09000000);
  onion::shellui::dynamic_ui::replace_snapshot(snapshot);
  const auto settings_links =
      onion::shellui::dynamic_ui::plugin_settings_links();
  TEST_ASSERT_EQ_U64(1, settings_links.size());
  TEST_ASSERT_STREQ("TEST00001", settings_links[0].plugin_id.c_str());
  TEST_ASSERT_TRUE(!settings_links[0].resource.empty());
  ps5ui::Page plugin_page("plugins", "Plugins");
  onion::shellui::dynamic_ui::append_plugin_links(plugin_page);
  const std::string plugin_xml = plugin_page.build();
  TEST_ASSERT_TRUE(plugin_xml.find("Plugin &amp; Settings") != std::string::npos);
  ps5ui::Page matched_page("plugins", "Plugins");
  onion::shellui::dynamic_ui::append_plugin_links(
      matched_page, settings_links, {settings_links[0].control_id});
  TEST_ASSERT_TRUE(matched_page.build().find("Plugin &amp; Settings") ==
                   std::string::npos);
  std::string runtime_xml;
  const std::string root_resource =
      onion::shellui::dynamic_ui::resource_name(*entry->document, "main");
  TEST_ASSERT_TRUE(onion::shellui::dynamic_ui::render_resource(
      root_resource, runtime_xml));
  TEST_ASSERT_TRUE(onion::shellui::dynamic_ui::render_resource(
      advanced_resource, runtime_xml));
  onion::shellui::dynamic_ui::set_action_sink(action_sink, nullptr);
  g_action_received = false;
  const std::string reload_id =
      onion::shellui::dynamic_ui::control_id(*entry->document, "reload");
  TEST_ASSERT_EQ_INT(
      static_cast<int>(onion::shellui::dynamic_ui::DispatchResult::Accepted),
      static_cast<int>(onion::shellui::dynamic_ui::dispatch_control(reload_id, "")));
  TEST_ASSERT_TRUE(g_action_received);
  TEST_ASSERT_TRUE(onion::shellui::dynamic_ui::leave_active_page());
  TEST_ASSERT_TRUE(!onion::shellui::dynamic_ui::leave_active_page());

  TEST_ASSERT_EQ_INT(
      static_cast<int>(onion::plugin_ui::Status::Ok),
      static_cast<int>(registry.set_value("TEST00001", registered.handle,
                                          "enabled", ValueType::Bool, "false")));
  TEST_ASSERT_EQ_INT(
      static_cast<int>(onion::plugin_ui::Status::InvalidArgument),
      static_cast<int>(registry.set_value("TEST00001", registered.handle,
                                          "mode", ValueType::String, "missing")));
  TEST_ASSERT_EQ_U64(1, registry.remove_owner("TEST00001"));
  TEST_ASSERT_TRUE(registry.snapshot().contributions.empty());
  onion::shellui::dynamic_ui::replace_snapshot({});
  return 0;
}

int test_owner_and_encoding_validation(void) {
  onion::plugin_ui::Registry registry;
  auto spoofed = registry.register_encoded("OTHER0001", make_document());
  TEST_ASSERT_EQ_INT(
      static_cast<int>(onion::plugin_ui::Status::PermissionDenied),
      static_cast<int>(spoofed.status));

  std::vector<uint8_t> truncated = make_document();
  truncated.pop_back();
  onion::plugin_ui::Document document;
  TEST_ASSERT_EQ_INT(
      static_cast<int>(onion::plugin_ui::Status::InvalidEncoding),
      static_cast<int>(onion::plugin_ui::decode_document(truncated, document)));

  TEST_ASSERT_EQ_INT(
      static_cast<int>(onion::plugin_ui::Status::Ok),
      static_cast<int>(onion::plugin_ui::decode_document(make_document(), document)));
  std::vector<uint8_t> reencoded;
  TEST_ASSERT_EQ_INT(
      static_cast<int>(onion::plugin_ui::Status::Ok),
      static_cast<int>(onion::plugin_ui::encode_document(document, reencoded)));
  TEST_ASSERT_TRUE(reencoded == make_document());
  return 0;
}

int test_bridge_protocol_and_actions(void) {
  using namespace onion;
  plugin_ui::Registry registry;
  const auto registered = registry.register_encoded("TEST00001", make_document());
  TEST_ASSERT_EQ_INT(static_cast<int>(plugin_ui::Status::Ok),
                     static_cast<int>(registered.status));

  std::vector<uint8_t> snapshot_bytes;
  TEST_ASSERT_TRUE(plugin_bridge::encode_snapshot(registry.snapshot(),
                                                   snapshot_bytes));
  plugin_ui::RegistrySnapshot decoded;
  TEST_ASSERT_TRUE(plugin_bridge::decode_snapshot(snapshot_bytes, decoded));
  TEST_ASSERT_EQ_U64(registry.snapshot().generation, decoded.generation);
  TEST_ASSERT_EQ_U64(1, decoded.contributions.size());
  TEST_ASSERT_STREQ("TEST00001", decoded.contributions[0].owner.c_str());

  uint8_t header_bytes[plugin_bridge::kFrameHeaderSize];
  TEST_ASSERT_TRUE(plugin_bridge::encode_frame_header(
      {plugin_bridge::MessageType::Snapshot,
       static_cast<uint32_t>(snapshot_bytes.size())}, header_bytes));
  plugin_bridge::FrameHeader header;
  TEST_ASSERT_TRUE(plugin_bridge::decode_frame_header(header_bytes, header));
  TEST_ASSERT_EQ_U64(snapshot_bytes.size(), header.payload_size);
  header_bytes[12] = 1;
  TEST_ASSERT_TRUE(!plugin_bridge::decode_frame_header(header_bytes, header));

  plugin_bridge::ActionRequest action{registered.handle, "enabled", "false"};
  std::vector<uint8_t> action_bytes;
  TEST_ASSERT_TRUE(plugin_bridge::encode_action(action, action_bytes));
  plugin_bridge::ActionRequest decoded_action;
  TEST_ASSERT_TRUE(plugin_bridge::decode_action(action_bytes, decoded_action));
  TEST_ASSERT_STREQ("enabled", decoded_action.node_id.c_str());
  action_bytes.push_back(0);
  TEST_ASSERT_TRUE(!plugin_bridge::decode_action(action_bytes, decoded_action));

  plugin_ui::ProtocolBroker broker(registry);
  plugin_ui::ActionEvent event;
  TEST_ASSERT_EQ_INT(
      static_cast<int>(plugin_ui::Status::Ok),
      static_cast<int>(broker.dispatch_action(registered.handle, "enabled",
                                              "false", event)));
  TEST_ASSERT_STREQ("TEST00001", event.owner.c_str());
  TEST_ASSERT_STREQ("settings", event.contribution_id.c_str());
  TEST_ASSERT_STREQ("main", event.page_id.c_str());
  TEST_ASSERT_STREQ("enabled", event.node_id.c_str());
  TEST_ASSERT_STREQ("false", event.value.c_str());
  TEST_ASSERT_EQ_U64(1, event.sequence);
  const auto updated = registry.snapshot();
  const auto *entry = updated.find(registered.handle);
  TEST_ASSERT_TRUE(entry && entry->document);
  TEST_ASSERT_STREQ("false",
                    entry->document->find_node("enabled")->value.c_str());

  std::vector<uint8_t> event_bytes;
  TEST_ASSERT_TRUE(plugin_bridge::encode_ui_event(event, event_bytes));
  TEST_ASSERT_EQ_INT(plugin_bridge::kUiActionEventId,
                     read_u32(event_bytes));
  TEST_ASSERT_EQ_INT(
      static_cast<int>(plugin_ui::Status::InvalidArgument),
      static_cast<int>(broker.dispatch_action(registered.handle, "main", "",
                                              event)));
  return 0;
}

/*
 * Firmware outside every validated profile must fail closed: rendering against
 * a profile whose node shapes were never checked is worse than a blank page.
 * This used to probe 13.00, which is now covered — probe 14.x instead, and see
 * test_firmware_13x_supported for the other half of the boundary.
 */
int test_unknown_firmware_fails_closed(void) {
  onion::plugin_ui::Document document;
  TEST_ASSERT_EQ_INT(
      static_cast<int>(onion::plugin_ui::Status::Ok),
      static_cast<int>(onion::plugin_ui::decode_document(make_document(), document)));
  const auto profile =
      onion::shellui::dynamic_ui::FirmwareProfile::for_system_version(0x14000000);
  const auto rendered =
      onion::shellui::dynamic_ui::render_page(document, "main", profile);
  TEST_ASSERT_EQ_INT(
      static_cast<int>(onion::shellui::dynamic_ui::RenderStatus::UnsupportedFirmware),
      static_cast<int>(rendered.status));
  return 0;
}

/*
 * Every 13.x point release must render. The gate ended at 0x12ffffff, so
 * 13.00-13.60 fell through to the default profile and plugin pages came up
 * blank; the upper bound is 0x13ffffff now.
 */
int test_firmware_13x_supported(void) {
  onion::plugin_ui::Document document;
  TEST_ASSERT_EQ_INT(
      static_cast<int>(onion::plugin_ui::Status::Ok),
      static_cast<int>(onion::plugin_ui::decode_document(make_document(), document)));

  const uint32_t versions[] = {0x13000000u, 0x13200000u, 0x13400000u,
                               0x13420000u, 0x13600000u, 0x13ffffffu};
  for (uint32_t version : versions) {
    const auto profile =
        onion::shellui::dynamic_ui::FirmwareProfile::for_system_version(version);
    const auto rendered =
        onion::shellui::dynamic_ui::render_page(document, "main", profile);
    TEST_ASSERT_EQ_INT(
        static_cast<int>(onion::shellui::dynamic_ui::RenderStatus::Ok),
        static_cast<int>(rendered.status));
  }
  return 0;
}

int test_single_frame_large_document_and_disconnect(void) {
  onion::plugin_ui::Document doc;
  doc.priority = 10;
  doc.plugin_id = "TEST00001";
  doc.contribution_id = "large_settings";
  doc.title = "Large Settings";
  doc.description = "Single-frame >8 KiB document";
  doc.root_page_id = "main";
  doc.nodes.push_back(
      {NodeKind::Page, 0, ValueType::None, BindingKind::None, 0, 0, 0, 0,
       "main", "", "Main", "", "", "", ""});
  const std::string desc(96, 'D');
  for (int i = 0; i < 80; ++i) {
    doc.nodes.push_back(
        {NodeKind::Label, 0, ValueType::None, BindingKind::None, 0, 0, 0, 0,
         "lbl_" + std::to_string(i), "main", "Label " + std::to_string(i),
         desc, "", "", ""});
  }

  std::vector<uint8_t> encoded;
  TEST_ASSERT_EQ_INT(static_cast<int>(onion::plugin_ui::Status::Ok),
                     static_cast<int>(onion::plugin_ui::encode_document(
                         doc, encoded)));
  /* Exceeds legacy 4096-byte fixed frame by >3x, registered in 1 frame. */
  TEST_ASSERT_TRUE(encoded.size() > 12000u);

  onion::plugin_ui::Registry registry;
  onion::plugin_ui::ProtocolBroker broker(registry);
  const auto response = broker.dispatch(
      "TEST00001", static_cast<uint16_t>(onion::plugin_ui::WireCommand::Register),
      encoded);
  TEST_ASSERT_EQ_INT(static_cast<int>(onion::plugin_ui::Status::Ok),
                     static_cast<int>(response.status));
  TEST_ASSERT_EQ_U64(8u, response.data.size());
  const uint64_t handle = read_u64(response.data);
  const auto snap = registry.snapshot();
  const auto *entry = snap.find(handle);
  TEST_ASSERT_TRUE(entry && entry->document);
  TEST_ASSERT_EQ_U64(81u, entry->document->nodes.size());

  TEST_ASSERT_EQ_U64(1u, broker.disconnect("TEST00001"));
  TEST_ASSERT_TRUE(registry.snapshot().contributions.empty());
  return 0;
}

int test_protocol_broker(void) {
  using onion::plugin_ui::ProtocolBroker;
  using onion::plugin_ui::Status;
  using onion::plugin_ui::WireCommand;

  onion::plugin_ui::Registry registry;
  ProtocolBroker broker(registry);
  broker.set_snapshot_sink(snapshot_sink, nullptr);
  g_published_generation = 0;

  const std::vector<uint8_t> encoded = make_document();
  auto response = broker.dispatch(
      "TEST00001", static_cast<uint16_t>(WireCommand::Register), encoded);
  TEST_ASSERT_EQ_INT(static_cast<int>(Status::Ok),
                     static_cast<int>(response.status));
  TEST_ASSERT_EQ_U64(8, response.data.size());
  const uint64_t handle = read_u64(response.data);
  TEST_ASSERT_TRUE(handle != 0 && g_published_generation == 1);

  std::vector<uint8_t> set_value_payload;
  put_u64(set_value_payload, handle);
  put_u32(set_value_payload, static_cast<uint32_t>(ValueType::Bool));
  put_u16(set_value_payload, 7);
  put_u16(set_value_payload, 5);
  const std::string update = "enabledfalse";
  set_value_payload.insert(set_value_payload.end(), update.begin(), update.end());
  response = broker.dispatch(
      "TEST00001", static_cast<uint16_t>(WireCommand::SetValue),
      set_value_payload);
  TEST_ASSERT_EQ_INT(static_cast<int>(Status::Ok),
                     static_cast<int>(response.status));
  TEST_ASSERT_EQ_U64(2, g_published_generation);

  std::vector<uint8_t> unregister_payload;
  put_u64(unregister_payload, handle);
  response = broker.dispatch(
      "OTHER0001", static_cast<uint16_t>(WireCommand::Unregister),
      unregister_payload);
  TEST_ASSERT_EQ_INT(static_cast<int>(Status::NotFound),
                     static_cast<int>(response.status));

  TEST_ASSERT_EQ_U64(1, broker.disconnect("TEST00001"));
  TEST_ASSERT_EQ_U64(3, g_published_generation);
  TEST_ASSERT_TRUE(registry.snapshot().contributions.empty());
  return 0;
}

int test_connection_session(void) {
  using onion::plugin_session::ConnectionSession;
  using onion::plugin_session::SessionDirectory;
  using onion::plugin_ui::ProtocolBroker;
  using onion::plugin_ui::Status;
  using onion::plugin_ui::WireCommand;

  onion::plugin_ui::Registry registry;
  ProtocolBroker broker(registry);
  SessionDirectory directory;
  TestEventSource events;
  ConnectionSession first(directory, broker, &events);

  const std::vector<uint8_t> encoded = make_document();
  auto response = first.dispatch(
      static_cast<uint16_t>(WireCommand::Register), encoded);
  TEST_ASSERT_EQ_INT(static_cast<int>(Status::InvalidState),
                     static_cast<int>(response.status));

  response = first.dispatch(onion::plugin_session::kHelloCommand,
                            make_hello("TEST00001", 1u << 31));
  TEST_ASSERT_EQ_INT(static_cast<int>(Status::InvalidArgument),
                     static_cast<int>(response.status));

  response = first.dispatch(
      onion::plugin_session::kHelloCommand,
      make_hello("TEST00001", onion::plugin_session::Ui));
  TEST_ASSERT_EQ_INT(static_cast<int>(Status::Ok),
                     static_cast<int>(response.status));
  TEST_ASSERT_TRUE(first.is_open());
  std::string first_owner = first.owner();
  TEST_ASSERT_STREQ("TEST00001", first_owner.c_str());
  TEST_ASSERT_EQ_U64(onion::plugin_session::Ui, first.capabilities());
  TEST_ASSERT_TRUE(directory.contains("TEST00001"));

  response = first.dispatch(onion::plugin_session::kEventCommand, {});
  TEST_ASSERT_EQ_INT(static_cast<int>(Status::NotFound),
                     static_cast<int>(response.status));
  TEST_ASSERT_STREQ("TEST00001", events.polled_owner.c_str());
  events.event = {1, 2, 3};
  response = first.dispatch(onion::plugin_session::kEventCommand, {});
  TEST_ASSERT_EQ_INT(static_cast<int>(Status::Ok),
                     static_cast<int>(response.status));
  TEST_ASSERT_EQ_U64(3, response.data.size());

  response = first.dispatch(
      onion::plugin_session::kHelloCommand,
      make_hello("CHANGED01", onion::plugin_session::Ui));
  TEST_ASSERT_EQ_INT(static_cast<int>(Status::InvalidState),
                     static_cast<int>(response.status));
  first_owner = first.owner();
  TEST_ASSERT_STREQ("TEST00001", first_owner.c_str());

  response = first.dispatch(99, {});
  TEST_ASSERT_EQ_INT(static_cast<int>(Status::NotSupported),
                     static_cast<int>(response.status));
  /* Removed chunked registration opcodes (11..13) are rejected cleanly. */
  for (uint16_t removed_cmd : {uint16_t{11}, uint16_t{12}, uint16_t{13}}) {
    response = first.dispatch(removed_cmd, {});
    TEST_ASSERT_EQ_INT(static_cast<int>(Status::NotSupported),
                       static_cast<int>(response.status));
  }

  ConnectionSession duplicate(directory, broker);
  response = duplicate.dispatch(
      onion::plugin_session::kHelloCommand,
      make_hello("TEST00001", onion::plugin_session::Ui));
  TEST_ASSERT_EQ_INT(static_cast<int>(Status::Busy),
                     static_cast<int>(response.status));
  TEST_ASSERT_TRUE(!duplicate.is_open());

  ConnectionSession without_ui(directory, broker);
  response = without_ui.dispatch(
      onion::plugin_session::kHelloCommand,
      make_hello("OTHER0001", onion::plugin_session::Ipc));
  TEST_ASSERT_EQ_INT(static_cast<int>(Status::Ok),
                     static_cast<int>(response.status));
  response = without_ui.dispatch(
      static_cast<uint16_t>(WireCommand::Register), encoded);
  TEST_ASSERT_EQ_INT(static_cast<int>(Status::PermissionDenied),
                     static_cast<int>(response.status));

  response = first.dispatch(
      static_cast<uint16_t>(WireCommand::Register), encoded);
  TEST_ASSERT_EQ_INT(static_cast<int>(Status::Ok),
                     static_cast<int>(response.status));
  const uint64_t handle = read_u64(response.data);
  TEST_ASSERT_TRUE(handle != 0);

  ConnectionSession other(directory, broker);
  response = other.dispatch(
      onion::plugin_session::kHelloCommand,
      make_hello("OTHER0002", onion::plugin_session::Ui));
  TEST_ASSERT_EQ_INT(static_cast<int>(Status::Ok),
                     static_cast<int>(response.status));
  std::vector<uint8_t> unregister_payload;
  put_u64(unregister_payload, handle);
  response = other.dispatch(static_cast<uint16_t>(WireCommand::Unregister),
                            unregister_payload);
  TEST_ASSERT_EQ_INT(static_cast<int>(Status::NotFound),
                     static_cast<int>(response.status));

  first.disconnect();
  TEST_ASSERT_TRUE(!first.is_open());
  TEST_ASSERT_TRUE(!directory.contains("TEST00001"));
  TEST_ASSERT_TRUE(registry.snapshot().contributions.empty());
  TEST_ASSERT_STREQ("TEST00001", events.disconnected_owner.c_str());

  ConnectionSession reconnected(directory, broker);
  response = reconnected.dispatch(
      onion::plugin_session::kHelloCommand,
      make_hello("TEST00001", onion::plugin_session::Ui));
  TEST_ASSERT_EQ_INT(static_cast<int>(Status::Ok),
                     static_cast<int>(response.status));
  TEST_ASSERT_EQ_U64(3, directory.size());
  return 0;
}

int test_connection_frame_protocol(void) {
  onion::plugin_ui::Registry registry;
  onion::plugin_ui::ProtocolBroker broker(registry);
  onion::plugin_session::SessionDirectory directory;
  onion::plugin_session::ConnectionProtocol protocol(directory, broker);

  auto result = protocol.handle(make_frame(
      1, onion::plugin_session::kPingCommand));
  TEST_ASSERT_EQ_INT(-2, response_status(result.response));
  TEST_ASSERT_TRUE(!result.close_connection);

  result = protocol.handle(make_frame(
      2, onion::plugin_session::kHelloCommand,
      make_hello("TEST00001", onion::plugin_session::Ui)));
  TEST_ASSERT_EQ_INT(0, response_status(result.response));
  TEST_ASSERT_EQ_INT(onion::plugin_session::kResponseCommand,
                     result.response.command);
  TEST_ASSERT_EQ_U64(2, result.response.request_id);

  result = protocol.handle(make_frame(
      3, onion::plugin_session::kPingCommand));
  TEST_ASSERT_EQ_INT(0, response_status(result.response));

  onion::plugin_session::Frame malformed =
      make_frame(0, onion::plugin_session::kPingCommand);
  result = protocol.handle(malformed);
  TEST_ASSERT_EQ_INT(-8, response_status(result.response));
  TEST_ASSERT_TRUE(result.close_connection);
  return 0;
}

int test_plugin_socket_connection(void) {
  onion::plugin_ui::Registry registry;
  onion::plugin_ui::ProtocolBroker broker(registry);
  onion::plugin_session::SessionDirectory directory;
  int sockets[2] = {-1, -1};
  TEST_ASSERT_EQ_INT(0, socketpair(AF_UNIX, SOCK_STREAM, 0, sockets));

  std::jthread server([&] {
    onion::daemon::plugin_ipc::serve_connection(sockets[1], directory, broker);
    close(sockets[1]);
  });
  struct ClientSocketGuard {
    int &socket;
    ~ClientSocketGuard() {
      if (socket >= 0) {
        shutdown(socket, SHUT_RDWR);
        close(socket);
      }
    }
  } client_guard{sockets[0]};

  auto response = round_trip(
      sockets[0], 1, onion::plugin_session::kHelloCommand,
      make_hello("TEST00001", onion::plugin_session::Ui));
  TEST_ASSERT_EQ_INT(0, response_status(response));

  const std::vector<uint8_t> encoded = make_document();
  response = round_trip(
      sockets[0], 2,
      static_cast<uint16_t>(onion::plugin_ui::WireCommand::Register),
      encoded);
  TEST_ASSERT_EQ_INT(0, response_status(response));
  TEST_ASSERT_EQ_U64(8, response.payload.size());
  TEST_ASSERT_TRUE(read_u64(response.payload) != 0);
  TEST_ASSERT_TRUE(!registry.snapshot().contributions.empty());

  shutdown(sockets[0], SHUT_RDWR);
  close(sockets[0]);
  sockets[0] = -1;
  server.join();
  TEST_ASSERT_EQ_U64(0, directory.size());
  TEST_ASSERT_TRUE(registry.snapshot().contributions.empty());
  return 0;
}

int test_connection_host_services(void) {
  using onion::plugin_session::ConnectionSession;
  using onion::plugin_session::SessionDirectory;
  using onion::plugin_ui::ProtocolBroker;
  using onion::plugin_ui::Status;
  using onion::plugin_session::kLogCommand;
  using onion::plugin_session::kNotifyCommand;
  using onion::plugin_session::kConfigGetCommand;
  using onion::plugin_session::kConfigSetCommand;

  onion::plugin_ui::Registry registry;
  ProtocolBroker broker(registry);
  SessionDirectory directory;
  TestHostServices host;

  /* Notify capability is required before the NOTIFY command is accepted. */
  ConnectionSession without_notify(directory, broker, nullptr, &host);
  auto response = without_notify.dispatch(
      onion::plugin_session::kHelloCommand,
      make_hello("TEST00001", onion::plugin_session::Ui));
  TEST_ASSERT_EQ_INT(static_cast<int>(Status::Ok),
                     static_cast<int>(response.status));
  const std::string notify_text = "plugin says hi";
  std::vector<uint8_t> notify_payload(notify_text.begin(), notify_text.end());
  response = without_notify.dispatch(kNotifyCommand, notify_payload);
  TEST_ASSERT_EQ_INT(static_cast<int>(Status::PermissionDenied),
                     static_cast<int>(response.status));
  TEST_ASSERT_TRUE(host.notifications.empty());

  /* LOG is a baseline service: accepted without an extra capability. */
  std::vector<uint8_t> log_payload;
  put_u32(log_payload, 2);
  const std::string log_text = "boom";
  log_payload.insert(log_payload.end(), log_text.begin(), log_text.end());
  response = without_notify.dispatch(kLogCommand, log_payload);
  TEST_ASSERT_EQ_INT(static_cast<int>(Status::Ok),
                     static_cast<int>(response.status));
  TEST_ASSERT_EQ_U64(1, host.logged.size());
  TEST_ASSERT_STREQ("TEST00001:2:boom", host.logged[0].c_str());

  /* Configuration round-trips through the host config store. */
  const std::string config_key = "port";
  const std::string config_value = "1337";
  std::vector<uint8_t> set_payload;
  set_payload.insert(set_payload.end(), config_key.begin(), config_key.end());
  set_payload.push_back(0);
  set_payload.insert(set_payload.end(), config_value.begin(),
                     config_value.end());
  set_payload.push_back(0);
  response = without_notify.dispatch(kConfigSetCommand, set_payload);
  TEST_ASSERT_EQ_INT(static_cast<int>(Status::Ok),
                     static_cast<int>(response.status));

  std::vector<uint8_t> get_payload;
  get_payload.insert(get_payload.end(), config_key.begin(), config_key.end());
  get_payload.push_back(0);
  response = without_notify.dispatch(kConfigGetCommand, get_payload);
  TEST_ASSERT_EQ_INT(static_cast<int>(Status::Ok),
                     static_cast<int>(response.status));
  const std::string fetched_value(response.data.begin(), response.data.end());
  TEST_ASSERT_STREQ(config_value.c_str(), fetched_value.c_str());

  const std::string missing_key = "absent";
  std::vector<uint8_t> missing_payload(missing_key.begin(), missing_key.end());
  missing_payload.push_back(0);
  response = without_notify.dispatch(kConfigGetCommand, missing_payload);
  TEST_ASSERT_EQ_INT(static_cast<int>(Status::NotFound),
                     static_cast<int>(response.status));

  /* A session declaring Notify can send notifications. */
  ConnectionSession with_notify(directory, broker, nullptr, &host);
  response = with_notify.dispatch(
      onion::plugin_session::kHelloCommand,
      make_hello("TEST00002",
                 onion::plugin_session::Notify | onion::plugin_session::Ui));
  TEST_ASSERT_EQ_INT(static_cast<int>(Status::Ok),
                     static_cast<int>(response.status));
  response = with_notify.dispatch(kNotifyCommand, notify_payload);
  TEST_ASSERT_EQ_INT(static_cast<int>(Status::Ok),
                     static_cast<int>(response.status));
  TEST_ASSERT_EQ_U64(1, host.notifications.size());
  TEST_ASSERT_STREQ("TEST00002:plugin says hi",
                    host.notifications[0].c_str());

  /* Malformed host-service payloads fail closed. */
  response = with_notify.dispatch(kConfigSetCommand, {});
  TEST_ASSERT_EQ_INT(static_cast<int>(Status::InvalidArgument),
                     static_cast<int>(response.status));
  const std::vector<uint8_t> short_log = {1, 2, 3};
  response = with_notify.dispatch(kLogCommand, short_log);
  TEST_ASSERT_EQ_INT(static_cast<int>(Status::InvalidArgument),
                     static_cast<int>(response.status));
  return 0;
}

int test_plugin_ui_bridge_concurrent_publish_and_restart(void) {
  using onion::plugin_ui::ProtocolBroker;
  using onion::plugin_ui::WireCommand;

  onion::plugin_ui::Registry registry;
  ProtocolBroker broker(registry);
  int sockets[2] = {-1, -1};
  TEST_ASSERT_EQ_INT(0, socketpair(AF_UNIX, SOCK_STREAM, 0, sockets));

  const int server_fd = sockets[1];
  std::jthread server([&] {
    onion::daemon::plugin_ui_bridge::serve_connected_client(
        server_fd, broker, registry);
  });

  /* Read initial snapshot frame to confirm attach_client() published g_client. */
  uint8_t header_bytes[onion::plugin_bridge::kFrameHeaderSize]{};
  TEST_ASSERT_EQ_INT(
      static_cast<int>(sizeof(header_bytes)),
      onion::ipc_network_recv_full(sockets[0], header_bytes,
                                   static_cast<int32_t>(sizeof(header_bytes))));
  onion::plugin_bridge::FrameHeader header{};
  TEST_ASSERT_TRUE(
      onion::plugin_bridge::decode_frame_header(header_bytes, header));
  TEST_ASSERT_TRUE(header.type ==
                   onion::plugin_bridge::MessageType::Snapshot);
  std::vector<uint8_t> initial_payload(header.payload_size);
  if (!initial_payload.empty()) {
    TEST_ASSERT_EQ_INT(
        static_cast<int>(initial_payload.size()),
        onion::ipc_network_recv_full(
            sockets[0], initial_payload.data(),
            static_cast<int32_t>(initial_payload.size())));
  }

  /* Concurrently publish snapshots while restart() shuts down the client
   * without closing its FD out from under serve_client(). */
  std::atomic_bool stop_publishing{false};
  const std::vector<uint8_t> encoded = make_document("BRIDGE01");
  std::jthread publisher([&] {
    for (int iter = 0; iter < 40 && !stop_publishing.load(); ++iter) {
      (void)broker.dispatch(
          "BRIDGE01", static_cast<uint16_t>(WireCommand::Register), encoded);
      (void)broker.disconnect("BRIDGE01");
    }
  });

  usleep(5 * 1000);
  onion::daemon::plugin_ui_bridge::restart();
  server.join();

  /* Immediately reuse the closed FD slot with a canary pipe while publisher
   * finishes: no stray snapshot bytes may land in the canary pipe. */
  int canary[2] = {-1, -1};
  TEST_ASSERT_EQ_INT(0, pipe(canary));
  (void)fcntl(canary[0], F_SETFL, O_NONBLOCK);
  stop_publishing.store(true);
  publisher.join();

  uint8_t stray = 0;
  TEST_ASSERT_EQ_INT(-1, static_cast<int>(read(canary[0], &stray, 1)));
  close(canary[0]);
  close(canary[1]);
  close(sockets[0]);
  return 0;
}

int test_plugin_ipc_disconnect_owner_unblocks_fast_reload(void) {
  onion::plugin_ui::Registry registry;
  onion::plugin_ui::ProtocolBroker broker(registry);
  onion::plugin_session::SessionDirectory directory;

  int old_sockets[2] = {-1, -1};
  TEST_ASSERT_EQ_INT(0, socketpair(AF_UNIX, SOCK_STREAM, 0, old_sockets));
  std::jthread server1([&] {
    onion::daemon::plugin_ipc::serve_connection(old_sockets[1], directory,
                                                broker);
    close(old_sockets[1]);
  });

  auto response = round_trip(
      old_sockets[0], 1, onion::plugin_session::kHelloCommand,
      make_hello("TEST00001", onion::plugin_session::Ui));
  TEST_ASSERT_EQ_INT(0, response_status(response));
  TEST_ASSERT_TRUE(directory.contains("TEST00001"));

  /* Before disconnect_owner, a reloaded instance gets Status::Busy. */
  int busy_sockets[2] = {-1, -1};
  TEST_ASSERT_EQ_INT(0, socketpair(AF_UNIX, SOCK_STREAM, 0, busy_sockets));
  std::jthread server_busy([&] {
    onion::daemon::plugin_ipc::serve_connection(busy_sockets[1], directory,
                                                broker);
    close(busy_sockets[1]);
  });
  auto busy_resp = round_trip(
      busy_sockets[0], 1, onion::plugin_session::kHelloCommand,
      make_hello("TEST00001", onion::plugin_session::Ui));
  TEST_ASSERT_EQ_INT(
      onion::plugin_session::wire_status(onion::plugin_ui::Status::Busy),
      response_status(busy_resp));
  shutdown(busy_sockets[0], SHUT_RDWR);
  close(busy_sockets[0]);
  server_busy.join();

  /* Evict dying owner synchronously while old_sockets[0] is still open. */
  TEST_ASSERT_EQ_U64(1, onion::daemon::plugin_ipc::disconnect_owner("TEST00001"));
  TEST_ASSERT_TRUE(!directory.contains("TEST00001"));

  /* Reloaded instance can immediately claim TEST00001 without Status::Busy. */
  int new_sockets[2] = {-1, -1};
  TEST_ASSERT_EQ_INT(0, socketpair(AF_UNIX, SOCK_STREAM, 0, new_sockets));
  std::jthread server2([&] {
    onion::daemon::plugin_ipc::serve_connection(new_sockets[1], directory,
                                                broker);
    close(new_sockets[1]);
  });
  auto ok_resp = round_trip(
      new_sockets[0], 1, onion::plugin_session::kHelloCommand,
      make_hello("TEST00001", onion::plugin_session::Ui));
  TEST_ASSERT_EQ_INT(0, response_status(ok_resp));

  server1.join();
  close(old_sockets[0]);

  shutdown(new_sockets[0], SHUT_RDWR);
  close(new_sockets[0]);
  server2.join();
  TEST_ASSERT_EQ_U64(0, directory.size());
  return 0;
}

int test_plugin_ui_bridge_client_stoppable_lifecycle() {
  onion::shellui::dynamic_ui::configure(0x09000000);
  onion::shellui::dynamic_ui::replace_snapshot({});
  mkdir(ONION_SYSTEM_TMP_ROOT, 0777);
  mkdir(ONION_SYSTEM_TMP_IPC_ROOT, 0777);
  (void)unlink(ONION_SYSTEM_TMP_SHELLUI_PLUGIN_SOCKET);

  /* Case 1: Stop while backing off with no daemon listener must wake and join
   * promptly instead of sleeping out a full 1s backoff or spinning forever. */
  TEST_ASSERT_TRUE(onion::shellui::plugin_ui_bridge::start());
  TEST_ASSERT_TRUE(onion::shellui::plugin_ui_bridge::is_running());
  usleep(30 * 1000);
  const auto stop_t0 = std::chrono::steady_clock::now();
  onion::shellui::plugin_ui_bridge::stop();
  const auto stop_ms = std::chrono::duration_cast<std::chrono::milliseconds>(
                           std::chrono::steady_clock::now() - stop_t0)
                           .count();
  TEST_ASSERT_TRUE(!onion::shellui::plugin_ui_bridge::is_running());
  TEST_ASSERT_TRUE(stop_ms < 500);

  /* Case 2: Full end-to-end connect, snapshot receive, action dispatch, and
   * clean stop/join while blocked in recv(). */
  onion::plugin_ui::Registry registry;
  onion::plugin_ui::ProtocolBroker broker(registry);
  const auto reg_resp = broker.dispatch(
      "TEST00001", static_cast<uint16_t>(onion::plugin_ui::WireCommand::Register),
      make_document());
  TEST_ASSERT_EQ_INT(static_cast<int>(onion::plugin_ui::Status::Ok),
                     static_cast<int>(reg_resp.status));
  TEST_ASSERT_EQ_U64(8u, reg_resp.data.size());
  const uint64_t handle = read_u64(reg_resp.data);
  const auto snap = registry.snapshot();
  const auto *entry = snap.find(handle);
  TEST_ASSERT_TRUE(entry && entry->document);

  TEST_ASSERT_TRUE(onion::daemon::plugin_ui_bridge::start(broker, registry));

  /* start() launches the listener thread asynchronously. Wait until the
   * Unix socket is actually registered before starting the reconnecting
   * client, otherwise its first connect can race the bind and incur the full
   * one-second retry backoff (the sync assertion below has a one-second cap). */
  bool daemon_listening = false;
  for (int i = 0; i < 100; ++i) {
    if (onion::daemon::plugin_ui_bridge::is_listening()) {
      daemon_listening = true;
      break;
    }
    usleep(10 * 1000);
  }
  TEST_ASSERT_TRUE(daemon_listening);
  TEST_ASSERT_TRUE(onion::shellui::plugin_ui_bridge::start());

  bool synced = false;
  for (int i = 0; i < 100; ++i) {
    if (!onion::shellui::dynamic_ui::plugin_settings_links().empty()) {
      synced = true;
      break;
    }
    usleep(10 * 1000);
  }
  TEST_ASSERT_TRUE(synced);

  /* Render advanced page -> dispatch reload action over live bridge client ->
   * verify daemon event queue receives it. */
  std::string xml;
  const std::string advanced_res =
      onion::shellui::dynamic_ui::resource_name(*entry->document, "advanced");
  TEST_ASSERT_TRUE(
      onion::shellui::dynamic_ui::render_resource(advanced_res, xml));
  const std::string reload_id =
      onion::shellui::dynamic_ui::control_id(*entry->document, "reload");
  const auto dispatch_res =
      onion::shellui::dynamic_ui::dispatch_control(reload_id, "");
  TEST_ASSERT_EQ_INT(
      static_cast<int>(onion::shellui::dynamic_ui::DispatchResult::Accepted),
      static_cast<int>(dispatch_res));

  bool action_delivered = false;
  for (int i = 0; i < 100; ++i) {
    const auto polled =
        onion::daemon::plugin_ui_bridge::event_source().poll("TEST00001");
    if (polled.status == onion::plugin_ui::Status::Ok) {
      action_delivered = true;
      break;
    }
    usleep(10 * 1000);
  }
  TEST_ASSERT_TRUE(action_delivered);

  onion::shellui::plugin_ui_bridge::stop();
  TEST_ASSERT_TRUE(!onion::shellui::plugin_ui_bridge::is_running());
  TEST_ASSERT_TRUE(onion::shellui::dynamic_ui::plugin_settings_links().empty());

  onion::daemon::plugin_ui_bridge::stop();
  return 0;
}

int test_plugin_host_config_store_persistence_and_rollback(void) {
  using onion::daemon::plugin_host::ConfigStore;
  using onion::plugin_ui::Status;

  const std::string base =
      "/tmp/oh_plugin_cfg_" + std::to_string(static_cast<int>(getpid()));
  (void)rmtree(base.c_str());

  /* Missing nested directory is created automatically and written atomically. */
  const std::string cfg_root = base + "/plugins/config";
  {
    ConfigStore store(cfg_root);
    TEST_ASSERT_EQ_INT(static_cast<int>(Status::Ok),
                       static_cast<int>(store.set("FTPSRV01", "port", "2121")));
    TEST_ASSERT_EQ_INT(
        static_cast<int>(Status::InvalidArgument),
        static_cast<int>(store.set("../escape", "port", "2121")));
  }
  {
    ConfigStore reloaded(cfg_root);
    std::vector<uint8_t> val;
    TEST_ASSERT_EQ_INT(static_cast<int>(Status::Ok),
                       static_cast<int>(reloaded.get("FTPSRV01", "port", val)));
    const std::string text(val.begin(), val.end());
    TEST_ASSERT_STREQ("2121", text.c_str());
  }

  /* Obstructed directory reports Status::IoError and rolls back in-memory cache
   * instead of silently returning Status::Ok. */
  const std::string blocker_file = base + "/blocker";
  const int bfd =
      open(blocker_file.c_str(), O_WRONLY | O_CREAT | O_TRUNC, 0666);
  TEST_ASSERT_TRUE(bfd >= 0);
  close(bfd);

  ConfigStore broken_store(blocker_file + "/config");
  const Status fail_status = broken_store.set("FTPSRV01", "port", "9999");
  TEST_ASSERT_EQ_INT(static_cast<int>(Status::IoError),
                     static_cast<int>(fail_status));
  TEST_ASSERT_EQ_INT(-2, onion::plugin_session::wire_status(fail_status));

  std::vector<uint8_t> after_fail;
  TEST_ASSERT_EQ_INT(
      static_cast<int>(Status::NotFound),
      static_cast<int>(broken_store.get("FTPSRV01", "port", after_fail)));

  (void)rmtree(base.c_str());
  return 0;
}

} // namespace

extern "C" int test_plugin_ui_suite(void) {
  int failures = 0;
  failures += onion_test_run("plugin_ui_registry_renderer",
                             test_registry_and_renderer);
  failures += onion_test_run("plugin_ui_owner_encoding",
                             test_owner_and_encoding_validation);
  failures += onion_test_run("plugin_ui_bridge_protocol",
                             test_bridge_protocol_and_actions);
  failures += onion_test_run("plugin_ui_unknown_firmware",
                             test_unknown_firmware_fails_closed);
  failures += onion_test_run("plugin_ui_firmware_13x",
                             test_firmware_13x_supported);
  failures += onion_test_run("plugin_ui_single_frame_large_doc",
                             test_single_frame_large_document_and_disconnect);
  failures += onion_test_run("plugin_ui_protocol_broker",
                             test_protocol_broker);
  failures += onion_test_run("plugin_ui_connection_session",
                             test_connection_session);
  failures += onion_test_run("plugin_ui_connection_frame_protocol",
                             test_connection_frame_protocol);
  failures += onion_test_run("plugin_ui_socket_connection",
                             test_plugin_socket_connection);
  failures += onion_test_run("plugin_ui_host_services",
                             test_connection_host_services);
  failures += onion_test_run(
      "plugin_ui_bridge_concurrent_publish_restart",
      test_plugin_ui_bridge_concurrent_publish_and_restart);
  failures += onion_test_run(
      "plugin_ui_disconnect_owner_fast_reload",
      test_plugin_ipc_disconnect_owner_unblocks_fast_reload);
  failures += onion_test_run(
      "plugin_ui_bridge_client_stoppable_lifecycle",
      test_plugin_ui_bridge_client_stoppable_lifecycle);
  failures += onion_test_run(
      "plugin_ui_config_store_persistence_and_rollback",
      test_plugin_host_config_store_persistence_and_rollback);
  return failures;
}
