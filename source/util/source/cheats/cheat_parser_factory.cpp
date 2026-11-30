#include <onion/log.h>
#include "cheats/i_cheat_parser.hpp"

#include <cctype>
#include <cstdlib>
#include <cstring>
#include <string>

#include "cheats/cheat_engine_internal.h"
#include "cheats/runtime.h"


namespace onion::cheats {

/* Factories implemented in format translation units */
std::unique_ptr<ICheatParser> make_json_cheat_parser();
std::unique_ptr<ICheatParser> make_xml_cheat_parser();
std::unique_ptr<ICheatParser> make_ps_game_patch_xml_parser();
std::unique_ptr<ICheatParser> make_mc4_cheat_parser();
std::unique_ptr<ICheatParser> make_shn_ext_cheat_parser();

namespace {

std::string normalize_format(std::string format) {
  while (!format.empty() && format.front() == '.') {
    format.erase(format.begin());
  }
  for (char &c : format) {
    c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
  }
  return format;
}

} // namespace

std::unique_ptr<ICheatParser>
CheatParserFactory::create_by_format(const std::string &format) {
  const std::string f = normalize_format(format);
  if (f == "shn") {
    return make_xml_cheat_parser();
  }
  if (f == "xml") {
    return make_ps_game_patch_xml_parser();
  }
  if (f == "mc4") {
    return make_mc4_cheat_parser();
  }
  if (f == "shnext") {
    return make_shn_ext_cheat_parser();
  }
  /* json or unknown → JSON (GoldHEN-style default) */
  return make_json_cheat_parser();
}

std::unique_ptr<ICheatParser>
CheatParserFactory::create_by_path(const std::string &path) {
  char format[16];
  if (!onion_cheat_match_ext(path.c_str(), format, sizeof(format))) {
    return create_by_format({});
  }
  return create_by_format(format);
}

int CheatParserFactory::load_buffer(const std::string &format,
                                   const uint8_t *data, size_t size,
                                   onion_cheat_file_t &out) {
  if (data == nullptr || size == 0) {
    return -1;
  }
  auto parser = create_by_format(format);
  LOG_DEBUG("[engine] parse format=%s size=%zu", parser->name(), size);
  return parser->parse(data, size, out);
}

int CheatParserFactory::load_file(const std::string &path,
                                 onion_cheat_file_t &out,
                                 const char *target_title_id,
                                 const char *target_version) {
  long size = 0;
  char *buf = nullptr;

  onion_cheat_file_clear(&out);
  if (path.empty()) {
    return -1;
  }

  LOG_DEBUG("[engine] load path=%s", path.c_str());
  buf = onion_cheat_load_file_buffer(path.c_str(), &size);
  if (buf == nullptr || size <= 0) {
    LOG_ERROR("[engine] load failed path=%s", path.c_str());
    free(buf);
    return -1;
  }

  auto parser = create_by_path(path);
  if (std::strcmp(parser->name(), "xml") == 0) {
    if (target_title_id != nullptr && target_title_id[0] != '\0' &&
        target_version != nullptr && target_version[0] != '\0') {
      parser->set_target_game(target_title_id, target_version);
    } else {
      const size_t slash = path.find_last_of("/\\");
      const std::string filename =
          slash == std::string::npos ? path : path.substr(slash + 1);
      onion_cheat_filename_t parts{};
      if (onion_cheat_parse_filename(filename.c_str(), &parts) == 0) {
        parser->set_target_game(parts.title_id, parts.version);
      }
    }
  }
  const int rc = parser->parse(reinterpret_cast<const uint8_t *>(buf),
                               static_cast<size_t>(size), out);

  onion_cheat_secure_zero(buf, static_cast<size_t>(size));
  free(buf);
  LOG_DEBUG("[engine] loaded format=%s cheats=%zu rc=%d", parser->name(),
            out.cheat_count, rc);
  return rc;
}

} // namespace onion::cheats
