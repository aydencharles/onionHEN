/* Host unit tests for standalone PS-Game-Patch XML parser fixes, state store,
 * repository, auto-apply lifecycle, and ShellUI patch routing. */
#include "test_harness.h"

#include "cheats/cheat_service.hpp"
#include "cheats/i_cheat_parser.hpp"
#include "cheats/runtime.h"
#include "cheats/xml_patch_service.hpp"
#include "onpress_policy.hpp"
#include "onion_cjson.hpp"
#include "toolbox_route.hpp"

#include <onion/fs.h>
#include <onion/tree.h>

#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <map>
#include <memory>
#include <set>
#include <string>
#include <unistd.h>
#include <vector>

using namespace onion::cheats;

namespace {

std::string make_temp_dir() {
  char tmpl[] = "/tmp/onion-xml-patch-XXXXXX";
  char *created = mkdtemp(tmpl);
  return created ? std::string(created) : std::string();
}

bool write_text(const std::string &path, const std::string &content) {
  return write_file_atomic(path.c_str(), content.data(), content.size());
}

std::string read_text(const std::string &path) {
  std::ifstream in(path);
  return std::string((std::istreambuf_iterator<char>(in)),
                     std::istreambuf_iterator<char>());
}

class FakeMemoryBackend final : public IMemoryBackend {
public:
  explicit FakeMemoryBackend(std::map<uint64_t, uint8_t> *mem) : mem_(mem) {}

  int read(pid_t, uint64_t address, void *buffer, size_t len) override {
    auto *out = static_cast<uint8_t *>(buffer);
    for (size_t i = 0; i < len; ++i) {
      const auto it = mem_->find(address + i);
      out[i] = it == mem_->end() ? 0u : it->second;
    }
    return 0;
  }

  int write(pid_t, uint64_t address, const void *buffer,
            size_t len) override {
    const auto *in = static_cast<const uint8_t *>(buffer);
    for (size_t i = 0; i < len; ++i) {
      (*mem_)[address + i] = in[i];
    }
    return 0;
  }

  int map_code_cave(pid_t, uint64_t, size_t) override { return 0; }

private:
  std::map<uint64_t, uint8_t> *mem_;
};

class FakeRuntime final : public ICheatRuntime {
public:
  std::map<uint64_t, uint8_t> memory;
  uint64_t base_addr = 0x10000000ULL;
  std::string present_module = "eboot.bin";

  uint32_t firmware_major() const override { return 0x1000; }

  std::unique_ptr<IMemoryBackend> create_backend(uint32_t) const override {
    return std::make_unique<FakeMemoryBackend>(
        const_cast<std::map<uint64_t, uint8_t> *>(&memory));
  }

  int find_module(pid_t, const char *name,
                 util_module_info_t *out) const override {
    if (!name || present_module != name) {
      return -1;
    }
    std::memset(out, 0, sizeof(*out));
    out->sections[0].vaddr = base_addr;
    out->sections[0].size = 0x40000;
    out->sections[0].prot = 5;
    return 0;
  }

  int find_module_in_app(int32_t, const char *name, pid_t *pid_out,
                      util_module_info_t *out) const override {
    if (find_module(1, name, out) == 0) {
      if (pid_out)
        *pid_out = 100;
      return 0;
    }
    return -1;
  }
};

} // namespace

static int test_parser_real_world_compatibility(void) {
  const std::string long_note(380, 'N');
  const std::string xml =
      "<?xml version=\"1.0\" encoding=\"utf-8\"?>\n"
      "<Patch>\n"
      "  <TitleID><ID>PPSA01339</ID><ID>PPSA01340</ID></TitleID>\n"
      "  <Metadata Title=\"Demons Souls\" Name=\"60 FPS Unlock\" "
      "Author=\"illusion, MrS0m1\" PatchVer=\"1.0\" AppVer=\"01.007.000\" "
      "ImageBase=\"0x00400000\" AppElf=\"eboot.bin\" Note=\"" +
      long_note +
      "\">\n"
      "    <PatchList>\n"
      "      <Line Type=\"bytes32\" Address=\"0x00401000\" Value=\"0x426fc28f\"/>\n"
      "      <Line Type=\"bytes32\" Address=\"0x00401010\" Value=\"6a0159\"/>\n"
      "      <Line Type=\"bytes32\" Address=\"0x00401020\" Value=\"1280\"/>\n"
      "    </PatchList>\n"
      "  </Metadata>\n"
      "</Patch>\n";

  PsGamePatchXmlSummary summary;
  TEST_ASSERT_TRUE(inspect_ps_game_patch_xml_summary(
      reinterpret_cast<const uint8_t *>(xml.data()), xml.size(), summary));
  TEST_ASSERT_EQ_INT(2, static_cast<int>(summary.title_ids.size()));
  TEST_ASSERT_STREQ("PPSA01339", summary.title_ids[0].c_str());
  TEST_ASSERT_STREQ("Demons Souls", summary.game_title.c_str());

  auto parser = CheatParserFactory::create_by_format("xml");
  TEST_ASSERT_TRUE(parser != nullptr);
  parser->set_target_game("PPSA01339", "01.007.000");
  onion_cheat_file_t parsed{};
  TEST_ASSERT_EQ_INT(
      0, parser->parse(reinterpret_cast<const uint8_t *>(xml.data()),
                       xml.size(), parsed));
  TEST_ASSERT_STREQ("Demons Souls", parsed.name);
  TEST_ASSERT_EQ_INT(2, static_cast<int>(parsed.author_count));
  TEST_ASSERT_STREQ("illusion", parsed.authors[0]);
  TEST_ASSERT_STREQ("MrS0m1", parsed.authors[1]);
  TEST_ASSERT_EQ_INT(1, static_cast<int>(parsed.cheat_count));
  TEST_ASSERT_EQ_INT(3, static_cast<int>(parsed.cheats[0].patch_count));
  /* Long Note is truncated safely rather than rejecting the metadata block. */
  TEST_ASSERT_EQ_INT(255, static_cast<int>(std::strlen(parsed.cheats[0].description)));
  /* Decimal 1280 = 0x00000500 little-endian: 00 05 00 00. */
  TEST_ASSERT_EQ_INT(0x00, parsed.cheats[0].patches[2].on[0]);
  TEST_ASSERT_EQ_INT(0x05, parsed.cheats[0].patches[2].on[1]);
  /* Unprefixed hex 6a0159 = 0x006a0159 little-endian: 59 01 6a 00. */
  TEST_ASSERT_EQ_INT(0x59, parsed.cheats[0].patches[1].on[0]);
  TEST_ASSERT_EQ_INT(0x01, parsed.cheats[0].patches[1].on[1]);
  TEST_ASSERT_EQ_INT(0x6a, parsed.cheats[0].patches[1].on[2]);
  onion_cheat_file_clear(&parsed);
  return 0;
}

static int test_xml_patch_lifecycle_and_auto_apply(void) {
  const std::string tmp = make_temp_dir();
  TEST_ASSERT_TRUE(!tmp.empty());
  const std::string xml_dir = tmp + "/patches/xml";
  const std::string state_dir = tmp + "/patches/state";
  TEST_ASSERT_TRUE(mkdir_tree(xml_dir.c_str()));
  TEST_ASSERT_TRUE(mkdir_tree(state_dir.c_str()));

  /* Game-named upstream XML (not renamed to PPSA05684.xml) works natively. */
  const std::string xml =
      "<?xml version=\"1.0\" encoding=\"utf-8\"?>\n"
      "<Patch>\n"
      "  <TitleID><ID>PPSA05684</ID><ID>PPSA05685</ID></TitleID>\n"
      "  <Metadata Title=\"Uncharted Collection\" Name=\"60 FPS\" "
      "Author=\"illusion\" PatchVer=\"1.0\" AppVer=\"01.000.000\" "
      "ImageBase=\"0x01000000\" AppElf=\"eboot.bin\">\n"
      "    <PatchList>\n"
      "      <Line Type=\"bytes\" Address=\"0x01000010\" Value=\"eb2a\"/>\n"
      "    </PatchList>\n"
      "  </Metadata>\n"
      "  <Metadata Title=\"Uncharted Collection\" Name=\"Lost Legacy Debug\" "
      "Author=\"illusion\" PatchVer=\"1.0\" AppVer=\"01.000.000\" "
      "ImageBase=\"0x01000000\" AppElf=\"tllr-boot.bin\">\n"
      "    <PatchList>\n"
      "      <Line Type=\"bytes\" Address=\"0x01000020\" Value=\"9090\"/>\n"
      "    </PatchList>\n"
      "  </Metadata>\n"
      "</Patch>\n";
  TEST_ASSERT_TRUE(write_text(xml_dir + "/Uncharted_Legacy.xml", xml));

  FakeRuntime runtime;
  runtime.memory[runtime.base_addr + 0x10] = 0x74;
  runtime.memory[runtime.base_addr + 0x11] = 0x05;

  bool alive = true;
  XmlPatchService service(
      xml_dir, state_dir, &runtime,
      [&](pid_t) { return alive; }, /*wait_timeout_ms=*/50, /*poll_ms=*/5);

  /* Direct in-memory serialization produces identical JSON with zero files written. */
  std::string inline_games_json;
  TEST_ASSERT_EQ_INT(0, service.serialize_installed_games(inline_games_json));
  onion_cjson::Root inline_games_root(inline_games_json);
  TEST_ASSERT_TRUE(inline_games_root);
  TEST_ASSERT_EQ_INT(
      2, cJSON_GetArraySize(cJSON_GetObjectItem(inline_games_root.get(), "games")));

  /* Installed games list exposes both TitleIDs from upstream XML. */
  const std::string games_json = tmp + "/games.json";
  TEST_ASSERT_EQ_INT(0, service.export_installed_games(games_json));
  onion_cjson::Root games_root(read_text(games_json));
  TEST_ASSERT_TRUE(games_root);
  cJSON *games_arr = cJSON_GetObjectItem(games_root.get(), "games");
  TEST_ASSERT_EQ_INT(2, cJSON_GetArraySize(games_arr));

  /* Browse mode (game not running): canToggle=true, pre-enable persists state. */
  CheatRequest browse_req;
  browse_req.mode = CheatViewMode::Browse;
  browse_req.game = {"PPSA05684", "01.000.000"};
  std::string inline_patches_json;
  TEST_ASSERT_EQ_INT(0,
                     service.serialize_game_patches(browse_req, inline_patches_json));
  onion_cjson::Root inline_patches_root(inline_patches_json);
  TEST_ASSERT_TRUE(inline_patches_root);
  TEST_ASSERT_EQ_INT(
      2, cJSON_GetArraySize(cJSON_GetObjectItem(inline_patches_root.get(), "patches")));

  const std::string list_json = tmp + "/patches.json";
  TEST_ASSERT_EQ_INT(0, service.export_game_patches(browse_req, list_json));
  onion_cjson::Root list_root(read_text(list_json));
  TEST_ASSERT_TRUE(list_root);
  TEST_ASSERT_TRUE(onion_cjson::bool_item(list_root.get(), "canToggle"));
  cJSON *patches_arr = cJSON_GetObjectItem(list_root.get(), "patches");
  TEST_ASSERT_EQ_INT(2, cJSON_GetArraySize(patches_arr));

  const std::string key_eboot =
      onion_cjson::string_item(cJSON_GetArrayItem(patches_arr, 0), "key", "");
  const std::string key_tllr =
      onion_cjson::string_item(cJSON_GetArrayItem(patches_arr, 1), "key", "");
  TEST_ASSERT_STREQ("eboot.bin|60 FPS", key_eboot.c_str());
  TEST_ASSERT_STREQ("tllr-boot.bin|Lost Legacy Debug", key_tllr.c_str());

  std::string status;
  TEST_ASSERT_EQ_INT(0, service.set_patch_enabled({"PPSA05684", "01.000.000"},
                                                key_eboot, true, std::nullopt,
                                                status));
  TEST_ASSERT_EQ_INT(0, service.set_patch_enabled({"PPSA05684", "01.000.000"},
                                                key_tllr, true, std::nullopt,
                                                status));
  /* Memory untouched while game is closed. */
  TEST_ASSERT_EQ_INT(0x74, runtime.memory[runtime.base_addr + 0x10]);

  /* Game launches as eboot.bin -> auto-applies only the eboot.bin patch. */
  ProcessIdentity proc{100, 1, "eboot.bin", 1};
  XmlPatchApplySummary summary;
  TEST_ASSERT_EQ_INT(
      0, service.apply_on_launch({"PPSA05684", "01.000.000"}, proc, summary));
  TEST_ASSERT_EQ_INT(1, static_cast<int>(summary.applied));
  TEST_ASSERT_EQ_INT(0, static_cast<int>(summary.failed));
  TEST_ASSERT_EQ_INT(0xeb, runtime.memory[runtime.base_addr + 0x10]);
  TEST_ASSERT_EQ_INT(0x2a, runtime.memory[runtime.base_addr + 0x11]);

  /* Live toggle OFF restores original bytes and updates persistent state. */
  TEST_ASSERT_EQ_INT(0, service.set_patch_enabled({"PPSA05684", "01.000.000"},
                                                key_eboot, false, proc,
                                                status));
  TEST_ASSERT_EQ_INT(0x74, runtime.memory[runtime.base_addr + 0x10]);
  TEST_ASSERT_EQ_INT(0x05, runtime.memory[runtime.base_addr + 0x11]);

  PatchStateStore store(state_dir);
  PatchStateMap persisted;
  TEST_ASSERT_TRUE(store.load("PPSA05684", persisted));
  TEST_ASSERT_TRUE(persisted.enabled.find(key_eboot) == persisted.enabled.end());
  TEST_ASSERT_TRUE(persisted.enabled[key_tllr]);

  /* Re-enable eboot patch, then simulate game restart reusing PID 100 with a
   * new session_generation (when BigAppExited was missed): must re-apply! */
  TEST_ASSERT_EQ_INT(0, service.set_patch_enabled({"PPSA05684", "01.000.000"},
                                                  key_eboot, true, proc,
                                                  status));
  TEST_ASSERT_EQ_INT(0xeb, runtime.memory[runtime.base_addr + 0x10]);
  runtime.memory[runtime.base_addr + 0x10] = 0x74;
  runtime.memory[runtime.base_addr + 0x11] = 0x05;

  ProcessIdentity restarted_same_pid{100, 1, "eboot.bin", 2};
  XmlPatchApplySummary restart_summary;
  TEST_ASSERT_EQ_INT(
      0, service.apply_on_launch({"PPSA05684", "01.000.000"}, restarted_same_pid,
                                 restart_summary));
  TEST_ASSERT_EQ_INT(1, static_cast<int>(restart_summary.applied));
  TEST_ASSERT_EQ_INT(0xeb, runtime.memory[runtime.base_addr + 0x10]);
  TEST_ASSERT_EQ_INT(0x2a, runtime.memory[runtime.base_addr + 0x11]);

  alive = false;
  service.on_app_exited(100, "PPSA05684");
  return 0;
}

namespace {

class PidTrackingBackend final : public IMemoryBackend {
public:
  PidTrackingBackend(std::map<pid_t, std::map<uint64_t, uint8_t>> *mem,
                     std::map<pid_t, int> *writes)
      : mem_(mem), writes_(writes) {}

  int read(pid_t pid, uint64_t address, void *buffer, size_t len) override {
    auto *out = static_cast<uint8_t *>(buffer);
    const auto &proc_mem = (*mem_)[pid];
    for (size_t i = 0; i < len; ++i) {
      const auto it = proc_mem.find(address + i);
      out[i] = it == proc_mem.end() ? 0u : it->second;
    }
    return 0;
  }

  int write(pid_t pid, uint64_t address, const void *buffer,
            size_t len) override {
    const auto *in = static_cast<const uint8_t *>(buffer);
    ++(*writes_)[pid];
    for (size_t i = 0; i < len; ++i) {
      (*mem_)[pid][address + i] = in[i];
    }
    return 0;
  }

  int map_code_cave(pid_t, uint64_t, size_t) override { return 0; }

private:
  std::map<pid_t, std::map<uint64_t, uint8_t>> *mem_;
  std::map<pid_t, int> *writes_;
};

class PidTrackingRuntime final : public ICheatRuntime {
public:
  mutable std::map<pid_t, std::map<uint64_t, uint8_t>> memory;
  mutable std::map<pid_t, int> write_counts;
  uint64_t base_addr = 0x20000000ULL;

  uint32_t firmware_major() const override { return 0x1000; }

  std::unique_ptr<IMemoryBackend> create_backend(uint32_t) const override {
    return std::make_unique<PidTrackingBackend>(&memory, &write_counts);
  }

  int find_module(pid_t, const char *name,
                  util_module_info_t *out) const override {
    if (!name || std::strcmp(name, "libScePs2EmuMenuDialog.sprx") == 0) {
      return -1;
    }
    std::memset(out, 0, sizeof(*out));
    out->sections[0].vaddr = base_addr;
    out->sections[0].size = 0x40000;
    out->sections[0].prot = 5;
    out->sections[1].vaddr = base_addr;
    out->sections[1].size = 0x40000;
    out->sections[1].prot = 5;
    return 0;
  }

  int find_module_in_app(int32_t, const char *name, pid_t *pid_out,
                         util_module_info_t *out) const override {
    if (pid_out)
      *pid_out = 501;
    return find_module(501, name, out);
  }
};

} // namespace

static int test_cheat_service_session_isolation_and_exit_safety(void) {
  CheatRepository::ensure_cheats_dir();
  const std::string launcher_file =
      std::string(ONION_CHEATS_DIR) + "/PPSA99100_01.000.000_launcher.elf.json";
  const std::string game_file =
      std::string(ONION_CHEATS_DIR) + "/PPSA99100_01.000.000_game.elf.json";
  struct CleanupGuard {
    std::string a;
    std::string b;
    ~CleanupGuard() {
      ::unlink(a.c_str());
      ::unlink(b.c_str());
    }
  } guard{launcher_file, game_file};

  TEST_ASSERT_TRUE(write_text(
      launcher_file,
      "{\"process\":\"launcher.elf\",\"name\":\"Collection Launcher\","
      "\"mods\":[{\"name\":\"Launcher Flag\",\"memory\":[{\"offset\":\"100\","
      "\"on\":\"AABB\",\"off\":\"1122\",\"section\":1}]}],\"credits\":[\"T\"]}"));
  TEST_ASSERT_TRUE(write_text(
      game_file,
      "{\"process\":\"game.elf\",\"name\":\"Main Game\","
      "\"mods\":[{\"name\":\"Infinite Ammo\",\"memory\":[{\"offset\":\"200\","
      "\"on\":\"CCDD\",\"off\":\"3344\",\"section\":1}]}],\"credits\":[\"T\"]}"));

  const std::string tmp = make_temp_dir();
  TEST_ASSERT_TRUE(!tmp.empty());

  PidTrackingRuntime rt;
  rt.memory[501][rt.base_addr + 0x100] = 0x11;
  rt.memory[501][rt.base_addr + 0x101] = 0x22;
  rt.memory[502][rt.base_addr + 0x200] = 0x33;
  rt.memory[502][rt.base_addr + 0x201] = 0x44;

  std::set<pid_t> live_pids{501, 502};
  CheatService service(&rt, [&](pid_t p) { return live_pids.count(p) > 0; });

  /* 1. Start runtime session on launcher.elf (pid=501) via in-memory serialize_list
   * (zero temp files needed) and enable its cheat. */
  CheatRequest req_launcher;
  req_launcher.mode = CheatViewMode::Runtime;
  req_launcher.game = {"PPSA99100", "01.000.000"};
  req_launcher.process = ProcessIdentity{501, 1, "launcher.elf", 1};
  std::string inline_cheat_json;
  TEST_ASSERT_EQ_INT(0, service.serialize_list(req_launcher, inline_cheat_json));
  onion_cjson::Root root1(inline_cheat_json);
  TEST_ASSERT_TRUE(root1);
  const std::string out1 = tmp + "/list1.json";
  const std::string session1 =
      onion_cjson::string_item(root1.get(), "sessionId", "");
  cJSON *cheats1 = cJSON_GetObjectItem(root1.get(), "cheats");
  TEST_ASSERT_EQ_INT(1, cJSON_GetArraySize(cheats1));
  const std::string key1 =
      onion_cjson::string_item(cJSON_GetArrayItem(cheats1, 0), "key", "");

  std::string status;
  TEST_ASSERT_EQ_INT(0, service.toggle(session1, key1, true, status));
  TEST_ASSERT_EQ_INT(0xAA, rt.memory[501][rt.base_addr + 0x100]);
  TEST_ASSERT_EQ_INT(0xBB, rt.memory[501][rt.base_addr + 0x101]);
  TEST_ASSERT_EQ_INT(1, rt.write_counts[501]);

  /* Hot-reloading modified cheat file for the SAME live ProcessIdentity DOES
   * restore original bytes before opening the refreshed session. */
  TEST_ASSERT_TRUE(write_text(
      launcher_file,
      "{\"process\":\"launcher.elf\",\"name\":\"Collection Launcher v2\","
      "\"mods\":[{\"name\":\"Launcher Flag\",\"memory\":[{\"offset\":\"100\","
      "\"on\":\"AABB\",\"off\":\"1122\"}]}],\"credits\":[\"T\"]}"));
  TEST_ASSERT_EQ_INT(0, service.export_list(req_launcher, out1));
  TEST_ASSERT_EQ_INT(0x11, rt.memory[501][rt.base_addr + 0x100]);
  TEST_ASSERT_EQ_INT(0x22, rt.memory[501][rt.base_addr + 0x101]);
  TEST_ASSERT_EQ_INT(2, rt.write_counts[501]);

  onion_cjson::Root root1b(read_text(out1));
  const std::string session1b =
      onion_cjson::string_item(root1b.get(), "sessionId", "");
  const std::string key1b = onion_cjson::string_item(
      cJSON_GetArrayItem(cJSON_GetObjectItem(root1b.get(), "cheats"), 0), "key",
      "");
  TEST_ASSERT_EQ_INT(0, service.toggle(session1b, key1b, true, status));
  TEST_ASSERT_EQ_INT(3, rt.write_counts[501]);

  /* 2. Sub-ELF switch to game.elf (pid=502) while pid=501 is STILL ALIVE:
   * must switch session to pid=502 instead of sticking to stale pid=501, and
   * must NOT write restore bytes into pid=501! */
  CheatRequest req_game;
  req_game.mode = CheatViewMode::Runtime;
  req_game.game = {"PPSA99100", "01.000.000"};
  req_game.process = ProcessIdentity{502, 1, "game.elf", 2};
  const std::string out2 = tmp + "/list2.json";
  TEST_ASSERT_EQ_INT(0, service.export_list(req_game, out2));
  onion_cjson::Root root2(read_text(out2));
  TEST_ASSERT_TRUE(root2);
  const std::string session2 =
      onion_cjson::string_item(root2.get(), "sessionId", "");
  TEST_ASSERT_TRUE(session2 != session1b);
  TEST_ASSERT_TRUE(session2.find("-502-2") != std::string::npos);
  TEST_ASSERT_EQ_INT(3, rt.write_counts[501]);

  cJSON *cheats2 = cJSON_GetObjectItem(root2.get(), "cheats");
  TEST_ASSERT_EQ_INT(1, cJSON_GetArraySize(cheats2));
  TEST_ASSERT_STREQ(
      "Infinite Ammo",
      onion_cjson::string_item(cJSON_GetArrayItem(cheats2, 0), "name", ""));
  const std::string key2 =
      onion_cjson::string_item(cJSON_GetArrayItem(cheats2, 0), "key", "");

  /* Stale session1b is rejected; session2 toggles pid=502 cleanly. */
  TEST_ASSERT_EQ_INT(-1, service.toggle(session1b, key1b, false, status));
  TEST_ASSERT_EQ_INT(0, service.toggle(session2, key2, true, status));
  TEST_ASSERT_EQ_INT(0xCC, rt.memory[502][rt.base_addr + 0x200]);
  TEST_ASSERT_EQ_INT(0xDD, rt.memory[502][rt.base_addr + 0x201]);
  TEST_ASSERT_EQ_INT(1, rt.write_counts[502]);

  /* 3. BigAppExited / process death clears session without writing to dead PID. */
  live_pids.erase(502);
  service.on_app_exited(502, "PPSA99100");
  TEST_ASSERT_EQ_INT(1, rt.write_counts[502]);
  TEST_ASSERT_EQ_INT(-1, service.toggle(session2, key2, false, status));
  TEST_ASSERT_EQ_INT(1, rt.write_counts[502]);
  return 0;
}

static int test_patch_routes_and_domains(void) {
  const toolbox::ResourceNames names{"payloads.xml", "debug_settings.xml",
                                     "cheats.xml"};
  const auto r1 = toolbox::resolve_resource(
      {.resource = toolbox::kPatchesXml, .names = names});
  TEST_ASSERT_TRUE(r1.page == toolbox::Page::Patches);
  TEST_ASSERT_TRUE(toolbox::onpress_domain_for_page(r1.page) ==
                   toolbox::OnPressDomain::Patches);

  const std::string game_res =
      std::string(toolbox::kSettingsPluginsPrefix) +
      toolbox::patch_game_xml("PPSA01339");
  std::string parsed_tid;
  TEST_ASSERT_TRUE(toolbox::parse_patch_game_resource(game_res, &parsed_tid));
  TEST_ASSERT_STREQ("PPSA01339", parsed_tid.c_str());

  const auto r2 =
      toolbox::resolve_resource({.resource = game_res, .names = names});
  TEST_ASSERT_TRUE(r2.page == toolbox::Page::PatchGame);
  TEST_ASSERT_TRUE(toolbox::restores_parent_on_pop(r2.page));
  TEST_ASSERT_TRUE(toolbox::onpress_domain_for_page(r2.page) ==
                   toolbox::OnPressDomain::Patches);

  const auto r3 = toolbox::resolve_resource({.resource = "debug_settings.xml",
                                             .names = names,
                                             .patches_shortcut_not_open = true});
  TEST_ASSERT_TRUE(r3.page == toolbox::Page::Patches);
  TEST_ASSERT_TRUE(r3.shortcut_forced_patches);
  TEST_ASSERT_TRUE(r3.clear_patch_shortcuts_after);
  return 0;
}

extern "C" int test_xml_patch_service_suite(void) {
  int failures = 0;
  failures += onion_test_run("xml_patch.parser_real_world",
                             test_parser_real_world_compatibility);
  failures += onion_test_run("xml_patch.lifecycle_auto_apply",
                             test_xml_patch_lifecycle_and_auto_apply);
  failures += onion_test_run("xml_patch.routes_and_domains",
                             test_patch_routes_and_domains);
  failures += onion_test_run(
      "cheat_service.session_isolation_and_exit_safety",
      test_cheat_service_session_isolation_and_exit_safety);
  return failures;
}
