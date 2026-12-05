/* Copyright (C) 2025 OnionHEN / LightningMods

This program is free software; you can redistribute it and/or modify it
under the terms of the GNU General Public License as published by the
Free Software Foundation; either version 3, or (at your option) any
later version.

This program is distributed in the hope that it will be useful,
but WITHOUT ANY WARRANTY; without even the implied warranty of
MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
GNU General Public License for more details.

You should have received a copy of the GNU General Public License
along with this program; see the file COPYING. If not, see
<http://www.gnu.org/licenses/>.  */

#include <onion/settings.hpp>
#include <onion/system_tmp.h>

#include <algorithm>
#include <atomic>
#include <cctype>
#include <cerrno>
#include <cstdlib>
#include <cstdio>
#include <cstring>
#include <fcntl.h>
#include <map>
#include <sched.h>
#include <sys/mman.h>
#include <string>
#include <string_view>
#include <sys/stat.h>
#include <unistd.h>

namespace onion {
namespace {

const char *g_last_loaded = "";

bool path_exists(const char *path) {
  struct stat st {};
  return path && stat(path, &st) == 0 && S_ISREG(st.st_mode);
}

bool dir_writable_parent(const char *path) {
  // Best-effort: try open with create; callers still check write result.
  (void)path;
  return true;
}

int atoi_def(const char *s, int def) {
  return s ? atoi(s) : def;
}

bool streq_ci(const char *a, const char *b) {
  if (!a || !b) {
    return false;
  }
  while (*a && *b) {
    if (std::tolower(static_cast<unsigned char>(*a)) !=
        std::tolower(static_cast<unsigned char>(*b))) {
      return false;
    }
    ++a;
    ++b;
  }
  return *a == '\0' && *b == '\0';
}

struct IniDoc {
  std::map<std::string, std::string> pairs;
};

std::string trim_view_copy(std::string_view sv) {
  std::size_t first = 0;
  while (first < sv.size() &&
         std::isspace(static_cast<unsigned char>(sv[first]))) {
    ++first;
  }
  std::size_t last = sv.size();
  while (last > first &&
         std::isspace(static_cast<unsigned char>(sv[last - 1]))) {
    --last;
  }
  return std::string(sv.substr(first, last - first));
}

bool ini_doc_load(IniDoc *doc, const char *filename) {
  if (!doc || !filename) {
    return false;
  }
  const int fd = open(filename, O_RDONLY, 0);
  if (fd < 0) {
    return false;
  }
  constexpr std::size_t kMaxConfigBytes = 256 * 1024;
  std::string content;
  char buf[4096];
  ssize_t n = 0;
  while ((n = read(fd, buf, sizeof(buf))) > 0) {
    if (content.size() + static_cast<std::size_t>(n) > kMaxConfigBytes) {
      close(fd);
      return false;
    }
    content.append(buf, static_cast<std::size_t>(n));
  }
  close(fd);
  if (n < 0) {
    return false;
  }

  doc->pairs.clear();
  std::string section;
  std::size_t pos = 0;
  while (pos <= content.size()) {
    const std::size_t nl = content.find('\n', pos);
    const std::size_t end = (nl == std::string::npos) ? content.size() : nl;
    const std::string line =
        trim_view_copy(std::string_view(content).substr(pos, end - pos));
    if (!line.empty() && line.front() != ';' && line.front() != '#') {
      if (line.front() == '[' && line.back() == ']' && line.size() >= 2) {
        section = trim_view_copy(
            std::string_view(line).substr(1, line.size() - 2));
      } else {
        const std::size_t eq = line.find('=');
        if (eq != std::string::npos) {
          const std::string key = trim_view_copy(
              std::string_view(line).substr(0, eq));
          const std::string val = trim_view_copy(
              std::string_view(line).substr(eq + 1));
          if (!key.empty()) {
            doc->pairs.emplace(section + "." + key, val);
          }
        }
      }
    }
    if (nl == std::string::npos) {
      break;
    }
    pos = nl + 1;
  }
  return true;
}

const char *ini_get(const IniDoc *doc, const char *key) {
  if (!doc || !key) {
    return nullptr;
  }
  const auto it = doc->pairs.find(key);
  return it == doc->pairs.end() ? nullptr : it->second.c_str();
}

bool parse_bool(const char *s, bool def) {
  if (!s) {
    return def;
  }
  if (streq_ci(s, "true") || streq_ci(s, "yes") || streq_ci(s, "on") ||
      std::strcmp(s, "1") == 0) {
    return true;
  }
  if (streq_ci(s, "false") || streq_ci(s, "no") || streq_ci(s, "off") ||
      std::strcmp(s, "0") == 0) {
    return false;
  }
  return def;
}

int parse_int_range(const char *s, int def, int min, int max) {
  const int v = atoi_def(s, def);
  return v < min || v > max ? def : v;
}

int parse_language(const char *s, int def) {
  if (streq_ci(s, "system")) {
    return kUiLanguageSystem;
  }
  if (streq_ci(s, "zh-Hant") || streq_ci(s, "zh_hant") ||
      streq_ci(s, "zh-TW") || streq_ci(s, "zh_tw") ||
      streq_ci(s, "zh-HK") || streq_ci(s, "zh_hk")) {
    return kUiLanguageZhHant;
  }
  if (streq_ci(s, "zh-Hans") || streq_ci(s, "zh_hans") ||
      streq_ci(s, "zh")) {
    return kUiLanguageZhHans;
  }
  if (streq_ci(s, "en") || streq_ci(s, "english")) {
    return kUiLanguageEn;
  }
  if (streq_ci(s, "ar") || streq_ci(s, "arabic") ||
      streq_ci(s, "ar-SA") || streq_ci(s, "ar_sa")) {
    return kUiLanguageAr;
  }
  if (streq_ci(s, "ja") || streq_ci(s, "japanese") ||
      streq_ci(s, "ja-JP") || streq_ci(s, "ja_jp")) {
    return kUiLanguageJa;
  }
  if (streq_ci(s, "fr") || streq_ci(s, "french") ||
      streq_ci(s, "fr-FR") || streq_ci(s, "fr_fr") ||
      streq_ci(s, "francais") || streq_ci(s, "français")) {
    return kUiLanguageFr;
  }
  if (streq_ci(s, "de") || streq_ci(s, "german") ||
      streq_ci(s, "de-DE") || streq_ci(s, "de_de") ||
      streq_ci(s, "deutsch")) {
    return kUiLanguageDe;
  }
  if (streq_ci(s, "ko") || streq_ci(s, "korean") ||
      streq_ci(s, "ko-KR") || streq_ci(s, "ko_kr")) {
    return kUiLanguageKo;
  }
  if (streq_ci(s, "es") || streq_ci(s, "spanish") ||
      streq_ci(s, "es-ES") || streq_ci(s, "es_es") ||
      streq_ci(s, "es-MX") || streq_ci(s, "es_mx") ||
      streq_ci(s, "es-419") || streq_ci(s, "es_419")) {
    return kUiLanguageEs;
  }
  if (streq_ci(s, "pt-PT") || streq_ci(s, "pt_pt") ||
      streq_ci(s, "pt-pt")) {
    return kUiLanguagePtPt;
  }
  if (streq_ci(s, "pt-BR") || streq_ci(s, "pt_br") ||
      streq_ci(s, "pt-br") || streq_ci(s, "pt") ||
      streq_ci(s, "portuguese")) {
    return kUiLanguagePtBr;
  }
  if (streq_ci(s, "it") || streq_ci(s, "italian") ||
      streq_ci(s, "it-IT") || streq_ci(s, "it_it") ||
      streq_ci(s, "italiano")) {
    return kUiLanguageIt;
  }
  if (streq_ci(s, "ru") || streq_ci(s, "russian") ||
      streq_ci(s, "ru-RU") || streq_ci(s, "ru_ru")) {
    return kUiLanguageRu;
  }
  if (streq_ci(s, "pl") || streq_ci(s, "polish") ||
      streq_ci(s, "pl-PL") || streq_ci(s, "pl_pl") ||
      streq_ci(s, "polski")) {
    return kUiLanguagePl;
  }
  if (streq_ci(s, "th") || streq_ci(s, "thai") ||
      streq_ci(s, "th-TH") || streq_ci(s, "th_th")) {
    return kUiLanguageTh;
  }
  if (streq_ci(s, "nl") || streq_ci(s, "dutch") ||
      streq_ci(s, "nl-NL") || streq_ci(s, "nl_nl") ||
      streq_ci(s, "nederlands")) {
    return kUiLanguageNl;
  }
  if (streq_ci(s, "fi") || streq_ci(s, "finnish") ||
      streq_ci(s, "fi-FI") || streq_ci(s, "fi_fi") ||
      streq_ci(s, "suomi")) {
    return kUiLanguageFi;
  }
  if (streq_ci(s, "sv") || streq_ci(s, "swedish") ||
      streq_ci(s, "sv-SE") || streq_ci(s, "sv_se") ||
      streq_ci(s, "svenska")) {
    return kUiLanguageSv;
  }
  if (streq_ci(s, "da") || streq_ci(s, "danish") ||
      streq_ci(s, "da-DK") || streq_ci(s, "da_dk") ||
      streq_ci(s, "dansk")) {
    return kUiLanguageDa;
  }
  if (streq_ci(s, "no") || streq_ci(s, "nb") || streq_ci(s, "norwegian") ||
      streq_ci(s, "no-NO") || streq_ci(s, "no_no") ||
      streq_ci(s, "norsk")) {
    return kUiLanguageNo;
  }
  if (streq_ci(s, "tr") || streq_ci(s, "turkish") ||
      streq_ci(s, "tr-TR") || streq_ci(s, "tr_tr")) {
    return kUiLanguageTr;
  }
  if (streq_ci(s, "cs") || streq_ci(s, "czech") ||
      streq_ci(s, "cs-CZ") || streq_ci(s, "cs_cz")) {
    return kUiLanguageCs;
  }
  if (streq_ci(s, "hu") || streq_ci(s, "hungarian") ||
      streq_ci(s, "hu-HU") || streq_ci(s, "hu_hu") ||
      streq_ci(s, "magyar")) {
    return kUiLanguageHu;
  }
  if (streq_ci(s, "el") || streq_ci(s, "greek") ||
      streq_ci(s, "el-GR") || streq_ci(s, "el_gr")) {
    return kUiLanguageEl;
  }
  if (streq_ci(s, "ro") || streq_ci(s, "romanian") ||
      streq_ci(s, "ro-RO") || streq_ci(s, "ro_ro")) {
    return kUiLanguageRo;
  }
  if (streq_ci(s, "vi") || streq_ci(s, "vietnamese") ||
      streq_ci(s, "vi-VN") || streq_ci(s, "vi_vn")) {
    return kUiLanguageVi;
  }
  if (streq_ci(s, "id") || streq_ci(s, "in") || streq_ci(s, "indonesian") ||
      streq_ci(s, "id-ID") || streq_ci(s, "id_id") ||
      streq_ci(s, "indonesia")) {
    return kUiLanguageId;
  }
  if (streq_ci(s, "uk") || streq_ci(s, "ukrainian") ||
      streq_ci(s, "uk-UA") || streq_ci(s, "uk_ua")) {
    return kUiLanguageUk;
  }
  return def;
}

} // namespace

const char *language_name(int v) {
  switch (v) {
  case kUiLanguageZhHans:
    return "zh-Hans";
  case kUiLanguageEn:
    return "en";
  case kUiLanguageAr:
    return "ar";
  case kUiLanguageZhHant:
    return "zh-Hant";
  case kUiLanguageJa:
    return "ja";
  case kUiLanguageFr:
    return "fr";
  case kUiLanguageDe:
    return "de";
  case kUiLanguageKo:
    return "ko";
  case kUiLanguageEs:
    return "es";
  case kUiLanguagePtBr:
    return "pt-BR";
  case kUiLanguageIt:
    return "it";
  case kUiLanguageRu:
    return "ru";
  case kUiLanguagePl:
    return "pl";
  case kUiLanguageTh:
    return "th";
  case kUiLanguageNl:
    return "nl";
  case kUiLanguageFi:
    return "fi";
  case kUiLanguageSv:
    return "sv";
  case kUiLanguageDa:
    return "da";
  case kUiLanguageNo:
    return "no";
  case kUiLanguageTr:
    return "tr";
  case kUiLanguageCs:
    return "cs";
  case kUiLanguageHu:
    return "hu";
  case kUiLanguageEl:
    return "el";
  case kUiLanguageRo:
    return "ro";
  case kUiLanguageVi:
    return "vi";
  case kUiLanguageId:
    return "id";
  case kUiLanguageUk:
    return "uk";
  case kUiLanguagePtPt:
    return "pt-PT";
  case kUiLanguageSystem:
  default:
    return "system";
  }
}

namespace {

int parse_startup_open_after_load(const char *s, int def) {
  if (streq_ci(s, "none")) {
    return kStartupOpenNone;
  }
  if (streq_ci(s, "home_menu")) {
    return kStartupOpenHomeMenu;
  }
  return def;
}

const char *startup_open_after_load_name(int v) {
  return v == kStartupOpenHomeMenu ? "home_menu" : "none";
}

int parse_log_level(const char *s, int def) {
  if (streq_ci(s, "off")) return kLogLevelOff;
  if (streq_ci(s, "error")) return kLogLevelError;
  if (streq_ci(s, "warn") || streq_ci(s, "warning")) return kLogLevelWarn;
  if (streq_ci(s, "info")) return kLogLevelInfo;
  if (streq_ci(s, "debug")) return kLogLevelDebug;
  if (streq_ci(s, "trace")) return kLogLevelTrace;
  return def;
}

const char *log_level_name(int v) {
  switch (v) {
  case kLogLevelOff:
    return "off";
  case kLogLevelError:
    return "error";
  case kLogLevelWarn:
    return "warn";
  case kLogLevelDebug:
    return "debug";
  case kLogLevelTrace:
    return "trace";
  case kLogLevelInfo:
  default:
    return "info";
  }
}

/*
 * Accepts a raw byte count or a k/m suffixed one ("512k", "2m", "2097152").
 * 0, negative, and unparseable all fall back to `def`; anything else is clamped
 * by clamp_log_max_bytes().
 */
int parse_max_bytes(const char *s, int def) {
  if (!s) {
    return def;
  }
  char *end = nullptr;
  const long long v = std::strtoll(s, &end, 10);
  if (end == s) {
    return def;
  }
  while (*end == ' ' || *end == '\t') {
    ++end;
  }
  long long mult = 1;
  if (*end == 'k' || *end == 'K') {
    mult = 1024;
    ++end;
  } else if (*end == 'm' || *end == 'M') {
    mult = 1024 * 1024;
    ++end;
  } else if (*end != '\0') {
    return def; /* trailing junk */
  }
  /* Bound before multiplying so a huge literal cannot overflow. */
  if (v > kLogMaxBytesMax || v < -kLogMaxBytesMax) {
    return kLogMaxBytesMax;
  }
  return clamp_log_max_bytes(v * mult);
}

int parse_cheats_mirror(const char *s, int def) {
  if (streq_ci(s, "auto")) {
    return kCheatsMirrorAuto;
  }
  if (streq_ci(s, "github")) {
    return kCheatsMirrorGithub;
  }
  if (streq_ci(s, "cnb") || streq_ci(s, "cnb.cool")) {
    return kCheatsMirrorCnb;
  }
  return def;
}

const char *cheats_mirror_name(int v) {
  switch (v) {
  case kCheatsMirrorGithub:
    return "github";
  case kCheatsMirrorCnb:
    return "cnb";
  case kCheatsMirrorAuto:
  default:
    return "auto";
  }
}

std::string trim_copy(const std::string &value) {
  std::size_t first = 0;
  while (first < value.size() &&
         std::isspace(static_cast<unsigned char>(value[first]))) {
    ++first;
  }
  std::size_t last = value.size();
  while (last > first &&
         std::isspace(static_cast<unsigned char>(value[last - 1]))) {
    --last;
  }
  return value.substr(first, last - first);
}

bool is_upper_alnum(char c) {
  const unsigned char uc = static_cast<unsigned char>(c);
  return std::isdigit(uc) || std::isupper(uc);
}

bool valid_exact_title_id(const std::string &value) {
  if (value.size() != 9) {
    return false;
  }
  for (char c : value) {
    if (!is_upper_alnum(c)) {
      return false;
    }
  }
  return true;
}

bool valid_title_id_prefix(const std::string &value) {
  if (value.empty() || value.size() >= 9) {
    return false;
  }
  for (char c : value) {
    if (!is_upper_alnum(c)) {
      return false;
    }
  }
  return true;
}

template <std::size_t N>
bool parse_allowlist_csv(const char *raw, bool (*validator)(const std::string &),
                         std::array<FixedTitleId, N> *values,
                         std::size_t *count) {
  if (!raw || !values || !count) {
    return false;
  }

  const std::string input = trim_copy(raw);
  std::array<FixedTitleId, N> parsed{};
  std::size_t parsed_count = 0;

  if (streq_ci(input.c_str(), "none")) {
    *values = parsed;
    *count = 0;
    return true;
  }
  if (input.empty()) {
    return false;
  }

  std::size_t start = 0;
  while (start <= input.size()) {
    const std::size_t comma = input.find(',', start);
    const std::string token = trim_copy(input.substr(
        start, comma == std::string::npos ? std::string::npos : comma - start));
    if (!validator(token)) {
      return false;
    }

    bool duplicate = false;
    for (std::size_t i = 0; i < parsed_count; ++i) {
      if (parsed[i] == std::string_view(token)) {
        duplicate = true;
        break;
      }
    }
    if (!duplicate) {
      if (parsed_count >= N) {
        return false;
      }
      parsed[parsed_count++] = FixedTitleId(token);
    }

    if (comma == std::string::npos) {
      break;
    }
    start = comma + 1;
  }

  *values = parsed;
  *count = parsed_count;
  return true;
}

template <std::size_t N>
std::string serialize_allowlist_csv(const std::array<FixedTitleId, N> &values,
                                    std::size_t count) {
  if (count == 0) {
    return "none";
  }
  if (count > N) {
    count = N;
  }

  std::string out;
  for (std::size_t i = 0; i < count; ++i) {
    if (i != 0) {
      out += ',';
    }
    out.append(values[i].c_str(), values[i].size());
  }
  return out;
}

bool parse_fan_control(const char *s, bool def) {
  if (streq_ci(s, "automatic")) {
    return false;
  }
  if (streq_ci(s, "temperature_threshold")) {
    return true;
  }
  return def;
}

const char *fan_control_name(bool enabled) {
  return enabled ? "temperature_threshold" : "automatic";
}

int parse_overlay_edge(const char *s, int def) {
  if (streq_ci(s, "top")) {
    return 0;
  }
  if (streq_ci(s, "bottom")) {
    return 2;
  }
  return def;
}

const char *overlay_edge_name(int pos) {
  return pos == 2 || pos == 3 ? "bottom" : "top";
}

int parse_overlay_align(const char *s, int def) {
  if (streq_ci(s, "left")) {
    return kOverlayAlignLeft;
  }
  if (streq_ci(s, "center")) {
    return kOverlayAlignCenter;
  }
  if (streq_ci(s, "right")) {
    return kOverlayAlignRight;
  }
  return def;
}

const char *overlay_align_name(int align) {
  if (align == kOverlayAlignLeft) {
    return "left";
  }
  if (align == kOverlayAlignRight) {
    return "right";
  }
  return "center";
}

bool parse_per_core_cpu(const char *s, bool def) {
  if (streq_ci(s, "average")) {
    return false;
  }
  if (streq_ci(s, "per_core")) {
    return true;
  }
  return def;
}

const char *cpu_usage_mode_name(bool per_core) {
  return per_core ? "per_core" : "average";
}

int parse_overlay_font_size(const char *s, int def) {
  if (streq_ci(s, "small")) {
    return kOverlayFontSmall;
  }
  if (streq_ci(s, "medium")) {
    return kOverlayFontMedium;
  }
  if (streq_ci(s, "large")) {
    return kOverlayFontLarge;
  }
  return def;
}

int parse_overlay_metric_token(const char *s) {
  if (streq_ci(s, "fps")) {
    return kOverlayMetricFps;
  }
  if (streq_ci(s, "cpu")) {
    return kOverlayMetricCpu;
  }
  if (streq_ci(s, "gpu")) {
    return kOverlayMetricGpu;
  }
  if (streq_ci(s, "memory") || streq_ci(s, "ram")) {
    return kOverlayMetricMemory;
  }
  if (streq_ci(s, "ip")) {
    return kOverlayMetricIp;
  }
  if (streq_ci(s, "fan")) {
    return kOverlayMetricFan;
  }
  return -1;
}

void parse_overlay_order(const char *s,
                         std::array<int, kOverlayMetricCount> *out) {
  if (!s || !out) {
    return;
  }
  std::array<int, kOverlayMetricCount> parsed{};
  bool seen[kOverlayMetricCount] = {};
  int n = 0;
  const std::string input(s);
  std::size_t start = 0;
  while (start <= input.size()) {
    const std::size_t comma = input.find(',', start);
    const std::string token = trim_copy(input.substr(
        start, comma == std::string::npos ? std::string::npos : comma - start));
    const int metric = parse_overlay_metric_token(token.c_str());
    if (metric >= 0 && !seen[metric] && n < kOverlayMetricCount) {
      seen[metric] = true;
      parsed[n++] = metric;
    }
    if (comma == std::string::npos) {
      break;
    }
    start = comma + 1;
  }
  overlay_normalize_order(parsed);
  *out = parsed;
}

std::string
serialize_overlay_order(const std::array<int, kOverlayMetricCount> &order) {
  auto normalized = order;
  overlay_normalize_order(normalized);
  std::string out;
  for (int i = 0; i < kOverlayMetricCount; ++i) {
    if (i != 0) {
      out += ',';
    }
    out += overlay_metric_name(normalized[i]);
  }
  return out;
}

int parse_cheats_shortcut(const char *s, int def) {
  if (streq_ci(s, "off")) {
    return 0;
  }
  if (streq_ci(s, "r3_l3")) {
    return 1;
  }
  if (streq_ci(s, "l2_triangle")) {
    return 2;
  }
  if (streq_ci(s, "long_options")) {
    return 3;
  }
  if (streq_ci(s, "long_share")) {
    return 4;
  }
  if (streq_ci(s, "share")) {
    return 5;
  }
  return def;
}

const char *cheats_shortcut_name(int v) {
  switch (v) {
  case 1:
    return "r3_l3";
  case 2:
    return "l2_triangle";
  case 3:
    return "long_options";
  case 4:
    return "long_share";
  case 5:
    return "share";
  case 0:
  default:
    return "off";
  }
}

int parse_toolbox_shortcut(const char *s, int def) {
  if (streq_ci(s, "off")) {
    return 0;
  }
  if (streq_ci(s, "l2_r3")) {
    return 1;
  }
  if (streq_ci(s, "long_share")) {
    return 2;
  }
  if (streq_ci(s, "share")) {
    return 3;
  }
  return def;
}

const char *toolbox_shortcut_name(int v) {
  switch (v) {
  case 1:
    return "l2_r3";
  case 2:
    return "long_share";
  case 3:
    return "share";
  case 0:
  default:
    return "off";
  }
}

std::string bool_text(bool value) { return value ? "true" : "false"; }

void apply_doc_fields(const IniDoc *parser, Settings *out) {
  out->ui_lang =
      parse_language(ini_get(parser, "toolbox.language"), out->ui_lang);
  out->startup_open_after_load = parse_startup_open_after_load(
      ini_get(parser, "startup.open_after_load"),
      out->startup_open_after_load);
  out->show_boot_thanks = parse_bool(ini_get(parser, "startup.show_thanks"),
                                     out->show_boot_thanks);
  out->log_level =
      parse_log_level(ini_get(parser, "logging.level"), out->log_level);
  out->log_max_bytes =
      parse_max_bytes(ini_get(parser, "logging.max_bytes"), out->log_max_bytes);
  out->display_tids = parse_bool(
      ini_get(parser, "home_screen.show_title_ids"), out->display_tids);
  out->onionhen_game_opts =
      parse_bool(ini_get(parser, "game_menu.show_onionhen_options"),
                 out->onionhen_game_opts);
  out->unlock_hfr_vrr = parse_bool(ini_get(parser, "display.unlock_hfr_vrr"),
                                   out->unlock_hfr_vrr);
  out->force_120hz =
      parse_bool(ini_get(parser, "display.force_120hz"), out->force_120hz);
  out->rest_mode_delay_seconds = static_cast<uint64_t>(parse_int_range(
      ini_get(parser, "rest_mode.resume_reinject_delay_seconds"),
      static_cast<int>(out->rest_mode_delay_seconds), kRestModeDelayMinSeconds,
      kRestModeDelayMaxSeconds));
  out->cheats_mirror = parse_cheats_mirror(ini_get(parser, "cheats.mirror"),
                                           out->cheats_mirror);
  out->app_jailbreak_enabled =
      parse_bool(ini_get(parser, "app_jailbreak.enabled"),
                 out->app_jailbreak_enabled);
  out->debug_app_jb_msg =
      parse_bool(ini_get(parser, "app_jailbreak.debug_notifications"),
                 out->debug_app_jb_msg);
  if (const char *exact = ini_get(parser, "app_jailbreak.exact_title_ids")) {
    (void)parse_allowlist_csv(
        exact, valid_exact_title_id,
        &out->app_jailbreak_allowlist.exact_title_ids,
        &out->app_jailbreak_allowlist.exact_title_id_count);
  }
  if (const char *prefixes =
          ini_get(parser, "app_jailbreak.title_id_prefixes")) {
    (void)parse_allowlist_csv(
        prefixes, valid_title_id_prefix,
        &out->app_jailbreak_allowlist.title_id_prefixes,
        &out->app_jailbreak_allowlist.title_id_prefix_count);
  }
  out->enable_fan_speed =
      parse_fan_control(ini_get(parser, "cooling.fan_control"),
                        out->enable_fan_speed);
  out->fan_threshold =
      parse_int_range(ini_get(parser, "cooling.temperature_threshold_celsius"),
                      out->fan_threshold, kFanThresholdMinCelsius,
                      kFanThresholdMaxCelsius);
  out->overlay_enabled =
      parse_bool(ini_get(parser, "overlay.enabled"), out->overlay_enabled);
  out->overlay_background = parse_bool(
      ini_get(parser, "overlay.background"), out->overlay_background);
  out->overlay_pos =
      parse_overlay_edge(ini_get(parser, "overlay.edge"), out->overlay_pos);
  out->overlay_align =
      parse_overlay_align(ini_get(parser, "overlay.align"), out->overlay_align);
  out->overlay_offset_x = parse_int_range(
      ini_get(parser, "overlay.offset_x"), out->overlay_offset_x, -300, 300);
  out->overlay_offset_y = parse_int_range(
      ini_get(parser, "overlay.offset_y"), out->overlay_offset_y, -300, 300);
  out->overlay_cpu =
      parse_bool(ini_get(parser, "overlay.show_cpu"), out->overlay_cpu);
  out->all_cpu_usage =
      parse_per_core_cpu(ini_get(parser, "overlay.cpu_usage_mode"),
                         out->all_cpu_usage);
  out->overlay_gpu =
      parse_bool(ini_get(parser, "overlay.show_gpu"), out->overlay_gpu);
  out->overlay_fps =
      parse_bool(ini_get(parser, "overlay.show_fps"), out->overlay_fps);
  out->overlay_ram =
      parse_bool(ini_get(parser, "overlay.show_memory"), out->overlay_ram);
  out->overlay_ip = parse_bool(ini_get(parser, "overlay.show_ip_address"),
                               out->overlay_ip);
  out->overlay_fan = parse_bool(ini_get(parser, "overlay.show_fan_duty"),
                                out->overlay_fan);
  out->overlay_font_size = parse_overlay_font_size(
      ini_get(parser, "overlay.font_size"), out->overlay_font_size);
  if (const char *order = ini_get(parser, "overlay.order")) {
    parse_overlay_order(order, &out->overlay_order);
  }
  out->cheats_shortcut_opt =
      parse_cheats_shortcut(ini_get(parser, "shortcuts.cheats_menu"),
                            out->cheats_shortcut_opt);
  out->toolbox_shortcut_opt =
      parse_toolbox_shortcut(ini_get(parser, "shortcuts.toolbox"),
                             out->toolbox_shortcut_opt);
}

bool apply_parser(const IniDoc *parser, Settings *out) {
  const int version = atoi_def(ini_get(parser, "meta.schema_version"), -1);
  if (version != kSettingsSchemaVersion) {
    return false;
  }
  out->schema_version = version;
  apply_doc_fields(parser, out);
  return true;
}

bool is_known_settings_key(std::string_view k) {
  static constexpr std::string_view kKeys[] = {
      "toolbox.language",
      "startup.open_after_load",
      "startup.show_thanks",
      "logging.level",
      "logging.max_bytes",
      "home_screen.show_title_ids",
      "game_menu.show_onionhen_options",
      "display.unlock_hfr_vrr",
      "display.force_120hz",
      "rest_mode.resume_reinject_delay_seconds",
      "cheats.mirror",
      "app_jailbreak.enabled",
      "app_jailbreak.debug_notifications",
      "app_jailbreak.exact_title_ids",
      "app_jailbreak.title_id_prefixes",
      "cooling.fan_control",
      "cooling.temperature_threshold_celsius",
      "overlay.enabled",
      "overlay.background",
      "overlay.edge",
      "overlay.align",
      "overlay.offset_x",
      "overlay.offset_y",
      "overlay.show_cpu",
      "overlay.cpu_usage_mode",
      "overlay.show_gpu",
      "overlay.show_fps",
      "overlay.show_memory",
      "overlay.show_ip_address",
      "overlay.show_fan_duty",
      "overlay.font_size",
      "overlay.order",
      "shortcuts.cheats_menu",
      "shortcuts.toolbox",
  };
  for (std::string_view known : kKeys) {
    if (k == known)
      return true;
  }
  return false;
}

void ensure_parent_dir(const char *path) {
  if (!path)
    return;
  const char *slash = std::strrchr(path, '/');
  if (!slash || slash == path)
    return;
  std::string dir(path, static_cast<std::size_t>(slash - path));
  (void)mkdir(dir.c_str(), 0777);
}

std::atomic<uint32_t> g_tmp_seq{0};

bool write_all_fd(int fd, const char *data, std::size_t len) {
  std::size_t off = 0;
  while (off < len) {
    const ssize_t n = write(fd, data + off, len - off);
    if (n < 0) {
      if (errno == EINTR)
        continue;
      return false;
    }
    if (n == 0)
      return false;
    off += static_cast<std::size_t>(n);
  }
  return true;
}

bool write_path(const char *path, const std::string &body) {
  if (!path || !*path || !dir_writable_parent(path)) {
    return false;
  }
  ensure_parent_dir(path);

  const uint32_t seq = g_tmp_seq.fetch_add(1u, std::memory_order_relaxed);
  std::string tmp_path = std::string(path) + ".tmp." +
                         std::to_string(static_cast<long>(getpid())) + "." +
                         std::to_string(seq);

  const int fd = open(tmp_path.c_str(), O_WRONLY | O_CREAT | O_TRUNC, 0644);
  if (fd < 0) {
    return false;
  }
  (void)fchmod(fd, 0644);
  const bool wrote = write_all_fd(fd, body.data(), body.size());
  const bool synced = wrote && (fsync(fd) == 0);
  const bool closed = (close(fd) == 0);
  if (!wrote || !synced || !closed) {
    (void)unlink(tmp_path.c_str());
    return false;
  }
  if (rename(tmp_path.c_str(), path) != 0) {
    (void)unlink(tmp_path.c_str());
    return false;
  }
  return true;
}

bool try_load_path(const char *path, Settings *out) {
  if (!path_exists(path)) {
    return false;
  }
  IniDoc parser;
  if (!ini_doc_load(&parser, path)) {
    return false;
  }
  Settings parsed = *out;
  if (!apply_parser(&parser, &parsed)) {
    return false;
  }
  *out = parsed;
  g_last_loaded = path;
  return true;
}

} // namespace

std::string settings_serialize(const Settings &in) {
  std::string b;
  b.reserve(4096);
  b += "# OnionHEN configuration\n";
  b += "#\n";
  b += "# This file uses semantic schema version 1.\n";
  b += "# Boolean fields accept true or false.\n";
  b += "# Keep key names lowercase and do not add inline comments after values.\n";
  b += "\n";
  b += "[meta]\n";
  b += "# schema_version identifies this config format.\n";
  b += "# Available values: 1\n";
  b += "schema_version=" + std::to_string(kSettingsSchemaVersion) + "\n";
  b += "\n";
  b += "[toolbox]\n";
  b += "# language controls the Toolbox UI and notification language.\n";
  b += "# Available values: system, zh-Hans, zh-Hant, en, ja, ko, fr, de, it, es, pt-BR, pl, ru, ar, th\n";
  b += "# system follows the PS5 system language when it can be detected.\n";
  b += "language=" + std::string(language_name(in.ui_lang)) + "\n";
  b += "\n";
  b += "[startup]\n";
  b += "# open_after_load chooses which page opens after OnionHEN finishes loading.\n";
  b += "# Available values: none, home_menu\n";
  b += "open_after_load=" +
       std::string(startup_open_after_load_name(in.startup_open_after_load)) +
       "\n";
  b += "# show_thanks shows the contributor thanks toast when OnionHEN starts.\n";
  b += "# Available values: true, false\n";
  b += "show_thanks=" + bool_text(in.show_boot_thanks) + "\n";
  b += "\n";
  b += "[logging]\n";
  b += "# level controls how much OnionHEN records to its log files.\n";
  b += "# Available values: off, error, warn, info, debug, trace\n";
  b += "# Raise to debug when reproducing an issue for a bug report.\n";
  b += "# Release builds compile out trace, so trace behaves as debug.\n";
  b += "level=" + std::string(log_level_name(in.log_level)) + "\n";
  b += "# max_bytes caps a single log file before it rotates, in bytes.\n";
  b += "# A k or m suffix is accepted, e.g. 512k or 2m.\n";
  b += "# Three backups are kept next to the live file, so the retained\n";
  b += "# history is 4x this value (the default 786432 keeps 3 MiB).\n";
  b += "# Range: 65536 .. 67108864 (256 KiB .. 64 MiB per file).\n";
  b += "# Raise it before enabling debug or trace: at trace the default\n";
  b += "# budget can fill in seconds and evict the startup records.\n";
  b += "max_bytes=" + std::to_string(in.log_max_bytes) + "\n";
  b += "\n";
  b += "[home_screen]\n";
  b += "# show_title_ids displays app Title IDs on the PS5 home screen.\n";
  b += "# Available values: true, false\n";
  b += "show_title_ids=" + bool_text(in.display_tids) + "\n";
  b += "\n";
  b += "[game_menu]\n";
  b += "# show_onionhen_options adds OnionHEN entries to the game options menu.\n";
  b += "# Available values: true, false\n";
  b += "show_onionhen_options=" + bool_text(in.onionhen_game_opts) + "\n";
  b += "\n";
  b += "[display]\n";
  b += "# unlock_hfr_vrr unlocks HFR/VRR app attributes in SceShellCore.\n";
  b += "# Available values: true, false\n";
  b += "unlock_hfr_vrr=" + bool_text(in.unlock_hfr_vrr) + "\n";
  b += "# force_120hz hooks game VideoOut calls to force 120Hz output.\n";
  b += "# Based on ps-patch-system by illusionyy.\n";
  b += "# Available values: true, false\n";
  b += "force_120hz=" + bool_text(in.force_120hz) + "\n";
  b += "\n";
  b += "[rest_mode]\n";
  b += "# resume_reinject_delay_seconds waits after trophy SPRX are ready,\n";
  b += "# then re-injects the Toolbox on Rest Mode resume.\n";
  b += "# Available values: 0 through 255 seconds.\n";
  b += "resume_reinject_delay_seconds=" +
       std::to_string(static_cast<unsigned long long>(in.rest_mode_delay_seconds)) +
       "\n";
  b += "\n";
  b += "[cheats]\n";
  b += "# mirror selects the git host for online cheat catalogs.\n";
  b += "# Available values: auto, github, cnb\n";
  b += "# auto uses cnb.cool when the UI/system language is zh-Hans, otherwise GitHub.\n";
  b += "mirror=" + std::string(cheats_mirror_name(in.cheats_mirror)) + "\n";
  b += "\n";
  b += "[app_jailbreak]\n";
  b += "# enabled controls the App lifecycle and sandbox event listeners. "
       "When false,\n";
  b += "# OnionHEN does not register either listener.\n";
  b += "# Available values: true, false\n";
  b += "enabled=" + bool_text(in.app_jailbreak_enabled) + "\n";
  b += "# debug_notifications shows a notification when OnionHEN jailbreaks an app.\n";
  b += "# Available values: true, false\n";
  b += "debug_notifications=" + bool_text(in.debug_app_jb_msg) + "\n";
  b += "# exact_title_ids is a comma-separated list of exact 9-character Title IDs.\n";
  b += "# Use none to disable all exact Title IDs; maximum 20 entries.\n";
  b += "exact_title_ids=" +
       serialize_allowlist_csv(
           in.app_jailbreak_allowlist.exact_title_ids,
           in.app_jailbreak_allowlist.exact_title_id_count) +
       "\n";
  b += "# title_id_prefixes is a comma-separated list of uppercase prefixes.\n";
  b += "# Use none to disable prefix matching; bare wildcards are not accepted.\n";
  b += "title_id_prefixes=" +
       serialize_allowlist_csv(
           in.app_jailbreak_allowlist.title_id_prefixes,
           in.app_jailbreak_allowlist.title_id_prefix_count) +
       "\n";
  b += "\n";
  b += "[cooling]\n";
  b += "# fan_control chooses between stock fan behavior and a manual threshold.\n";
  b += "# Available values: automatic, temperature_threshold\n";
  b += "fan_control=" + std::string(fan_control_name(in.enable_fan_speed)) + "\n";
  b += "# temperature_threshold_celsius is used when fan_control is temperature_threshold.\n";
  b += "# Available values: 0 through 100\n";
  b += "temperature_threshold_celsius=" + std::to_string(in.fan_threshold) + "\n";
  b += "\n";
  b += "[overlay]\n";
  b += "# enabled shows or hides the complete game monitor bar.\n";
  b += "# Available values: true, false\n";
  b += "enabled=" + bool_text(in.overlay_enabled) + "\n";
  b += "# background controls the translucent panel behind the monitor bar.\n";
  b += "# Available values: true, false\n";
  b += "background=" + bool_text(in.overlay_background) + "\n";
  b += "# edge chooses the screen edge used by the monitor bar.\n";
  b += "# Available values: top, bottom\n";
  b += "edge=" + std::string(overlay_edge_name(in.overlay_pos)) + "\n";
  b += "# align packs metrics to the left, center, or right of the bar.\n";
  b += "# Available values: left, center, right\n";
  b += "align=" + std::string(overlay_align_name(in.overlay_align)) + "\n";
  b += "offset_x=" + std::to_string(in.overlay_offset_x) + "\n";
  b += "offset_y=" + std::to_string(in.overlay_offset_y) + "\n";
  b += "# show_cpu displays CPU temperature and usage.\n";
  b += "# Available values: true, false\n";
  b += "show_cpu=" + bool_text(in.overlay_cpu) + "\n";
  b += "# cpu_usage_mode controls whether CPU usage is averaged or per core.\n";
  b += "# Available values: average, per_core\n";
  b += "cpu_usage_mode=" + std::string(cpu_usage_mode_name(in.all_cpu_usage)) +
       "\n";
  b += "# show_gpu displays GPU temperature and usage.\n";
  b += "# Available values: true, false\n";
  b += "show_gpu=" + bool_text(in.overlay_gpu) + "\n";
  b += "# show_fps displays the skip-hook in-game frame rate.\n";
  b += "# Available values: true, false\n";
  b += "show_fps=" + bool_text(in.overlay_fps) + "\n";
  b += "# show_memory displays memory usage.\n";
  b += "# Available values: true, false\n";
  b += "show_memory=" + bool_text(in.overlay_ram) + "\n";
  b += "# show_ip_address displays the console LAN IP address.\n";
  b += "# Available values: true, false\n";
  b += "show_ip_address=" + bool_text(in.overlay_ip) + "\n";
  b += "# show_fan_duty displays the current fan duty in percent.\n";
  b += "# Available values: true, false\n";
  b += "show_fan_duty=" + bool_text(in.overlay_fan) + "\n";
  b += "# font_size sets the monitor bar text size.\n";
  b += "# Available values: small, medium, large\n";
  b += "font_size=" + std::string(overlay_font_size_name(in.overlay_font_size)) +
       "\n";
  b += "# order is the left-to-right metric sequence on the bar.\n";
  b += "# Available values: comma-separated fps, cpu, gpu, memory, ip, fan\n";
  b += "order=" + serialize_overlay_order(in.overlay_order) + "\n";
  b += "\n";
  b += "[shortcuts]\n";
  b += "# cheats_menu controls the shortcut that opens the cheats menu.\n";
  b += "# Available values: off, r3_l3, l2_triangle, long_options, long_share, share\n";
  b += "cheats_menu=" + std::string(cheats_shortcut_name(in.cheats_shortcut_opt)) +
       "\n";
  b += "# toolbox controls the shortcut that opens the OnionHEN Toolbox.\n";
  b += "# Available values: off, l2_r3, long_share, share\n";
  b += "toolbox=" + std::string(toolbox_shortcut_name(in.toolbox_shortcut_opt)) +
       "\n";
  return b;
}

namespace {

struct OnionSettingsShm {
  uint32_t magic;
  uint32_t seq;
  uint64_t generation;
  Settings payload;
};

static_assert(std::is_trivially_copyable_v<OnionSettingsShm>,
              "OnionSettingsShm must be trivially copyable");
static_assert(sizeof(OnionSettingsShm) <= kSettingsShmBytes,
              "OnionSettingsShm must fit inside kSettingsShmBytes");

std::mutex g_shm_mutex;
std::string g_custom_shm_path;
OnionSettingsShm *g_rw_map = nullptr;
std::atomic<const OnionSettingsShm *> g_ro_map{nullptr};
SettingsStore g_fallback_store{};

std::string active_shm_path_locked() {
  return g_custom_shm_path.empty()
             ? std::string(ONION_SYSTEM_TMP_SETTINGS_SNAPSHOT)
             : g_custom_shm_path;
}

template <std::size_t N>
bool allowlist_span_equal(const std::array<FixedTitleId, N> &a,
                          std::size_t a_count,
                          const std::array<FixedTitleId, N> &b,
                          std::size_t b_count) {
  const std::size_t ac = a_count < N ? a_count : N;
  const std::size_t bc = b_count < N ? b_count : N;
  if (ac != bc)
    return false;
  for (std::size_t i = 0; i < ac; ++i) {
    if (a[i] != b[i])
      return false;
  }
  return true;
}

} // namespace

bool settings_load_file(const char *path, Settings *out) {
  if (!out || !path) {
    return false;
  }
  *out = Settings{};
  return try_load_path(path, out);
}

bool settings_save_file(const char *path, const Settings &in) {
  if (!path) {
    return false;
  }
  return write_path(path, settings_serialize(in));
}

bool settings_load(Settings *out) {
  if (!out) {
    return false;
  }
  *out = Settings{}; // defaults
  g_last_loaded = "";
  return try_load_path(kConfigPathPrimary, out);
}

bool settings_save(const Settings &in) {
  return settings_save_file(kConfigPathPrimary, in);
}

bool settings_ensure_default() {
  if (path_exists(kConfigPathPrimary)) {
    return true;
  }
  Settings def{};
  return settings_save(def);
}

const char *settings_last_loaded_path() { return g_last_loaded; }

SettingsFileStamp settings_stat_stamp(const char *path) {
  SettingsFileStamp stamp{};
  if (!path || !*path)
    return stamp;
  struct stat st {};
  if (stat(path, &st) != 0 || !S_ISREG(st.st_mode))
    return stamp;
  stamp.ino = static_cast<uint64_t>(st.st_ino);
  stamp.size = static_cast<uint64_t>(st.st_size);
#if defined(__APPLE__)
  stamp.mtime_sec = static_cast<int64_t>(st.st_mtimespec.tv_sec);
  stamp.mtime_nsec = static_cast<int64_t>(st.st_mtimespec.tv_nsec);
#else
  stamp.mtime_sec = static_cast<int64_t>(st.st_mtim.tv_sec);
  stamp.mtime_nsec = static_cast<int64_t>(st.st_mtim.tv_nsec);
#endif
  return stamp;
}

std::vector<SettingsKeyValue> settings_diff_kv(const Settings &before,
                                               const Settings &after) {
  std::vector<SettingsKeyValue> out;
  auto push = [&out](const char *k, std::string v) {
    out.push_back(SettingsKeyValue{std::string(k), std::move(v)});
  };

  if (before.ui_lang != after.ui_lang)
    push("toolbox.language", language_name(after.ui_lang));
  if (before.startup_open_after_load != after.startup_open_after_load)
    push("startup.open_after_load",
         startup_open_after_load_name(after.startup_open_after_load));
  if (before.show_boot_thanks != after.show_boot_thanks)
    push("startup.show_thanks", bool_text(after.show_boot_thanks));
  if (before.log_level != after.log_level)
    push("logging.level", log_level_name(after.log_level));
  if (before.log_max_bytes != after.log_max_bytes)
    push("logging.max_bytes",
         std::to_string(clamp_log_max_bytes(after.log_max_bytes)));
  if (before.display_tids != after.display_tids)
    push("home_screen.show_title_ids", bool_text(after.display_tids));
  if (before.onionhen_game_opts != after.onionhen_game_opts)
    push("game_menu.show_onionhen_options", bool_text(after.onionhen_game_opts));
  if (before.unlock_hfr_vrr != after.unlock_hfr_vrr)
    push("display.unlock_hfr_vrr", bool_text(after.unlock_hfr_vrr));
  if (before.force_120hz != after.force_120hz)
    push("display.force_120hz", bool_text(after.force_120hz));
  if (before.rest_mode_delay_seconds != after.rest_mode_delay_seconds)
    push("rest_mode.resume_reinject_delay_seconds",
         std::to_string(
             static_cast<unsigned long long>(after.rest_mode_delay_seconds)));
  if (before.cheats_mirror != after.cheats_mirror)
    push("cheats.mirror", cheats_mirror_name(after.cheats_mirror));
  if (before.app_jailbreak_enabled != after.app_jailbreak_enabled)
    push("app_jailbreak.enabled", bool_text(after.app_jailbreak_enabled));
  if (before.debug_app_jb_msg != after.debug_app_jb_msg)
    push("app_jailbreak.debug_notifications", bool_text(after.debug_app_jb_msg));
  if (!allowlist_span_equal(
          before.app_jailbreak_allowlist.exact_title_ids,
          before.app_jailbreak_allowlist.exact_title_id_count,
          after.app_jailbreak_allowlist.exact_title_ids,
          after.app_jailbreak_allowlist.exact_title_id_count)) {
    push("app_jailbreak.exact_title_ids",
         serialize_allowlist_csv(
             after.app_jailbreak_allowlist.exact_title_ids,
             after.app_jailbreak_allowlist.exact_title_id_count));
  }
  if (!allowlist_span_equal(
          before.app_jailbreak_allowlist.title_id_prefixes,
          before.app_jailbreak_allowlist.title_id_prefix_count,
          after.app_jailbreak_allowlist.title_id_prefixes,
          after.app_jailbreak_allowlist.title_id_prefix_count)) {
    push("app_jailbreak.title_id_prefixes",
         serialize_allowlist_csv(
             after.app_jailbreak_allowlist.title_id_prefixes,
             after.app_jailbreak_allowlist.title_id_prefix_count));
  }
  if (before.enable_fan_speed != after.enable_fan_speed)
    push("cooling.fan_control", fan_control_name(after.enable_fan_speed));
  if (before.fan_threshold != after.fan_threshold)
    push("cooling.temperature_threshold_celsius",
         std::to_string(clamp_fan_threshold(after.fan_threshold)));
  if (before.overlay_enabled != after.overlay_enabled)
    push("overlay.enabled", bool_text(after.overlay_enabled));
  if (before.overlay_background != after.overlay_background)
    push("overlay.background", bool_text(after.overlay_background));
  if (std::strcmp(overlay_edge_name(before.overlay_pos),
                  overlay_edge_name(after.overlay_pos)) != 0) {
    push("overlay.edge", overlay_edge_name(after.overlay_pos));
  }
  if (before.overlay_align != after.overlay_align)
    push("overlay.align", overlay_align_name(after.overlay_align));
  if (before.overlay_offset_x != after.overlay_offset_x)
    push("overlay.offset_x", std::to_string(after.overlay_offset_x));
  if (before.overlay_offset_y != after.overlay_offset_y)
    push("overlay.offset_y", std::to_string(after.overlay_offset_y));
  if (before.overlay_cpu != after.overlay_cpu)
    push("overlay.show_cpu", bool_text(after.overlay_cpu));
  if (before.all_cpu_usage != after.all_cpu_usage)
    push("overlay.cpu_usage_mode", cpu_usage_mode_name(after.all_cpu_usage));
  if (before.overlay_gpu != after.overlay_gpu)
    push("overlay.show_gpu", bool_text(after.overlay_gpu));
  if (before.overlay_fps != after.overlay_fps)
    push("overlay.show_fps", bool_text(after.overlay_fps));
  if (before.overlay_ram != after.overlay_ram)
    push("overlay.show_memory", bool_text(after.overlay_ram));
  if (before.overlay_ip != after.overlay_ip)
    push("overlay.show_ip_address", bool_text(after.overlay_ip));
  if (before.overlay_fan != after.overlay_fan)
    push("overlay.show_fan_duty", bool_text(after.overlay_fan));
  if (before.overlay_font_size != after.overlay_font_size)
    push("overlay.font_size", overlay_font_size_name(after.overlay_font_size));
  if (before.overlay_order != after.overlay_order)
    push("overlay.order", serialize_overlay_order(after.overlay_order));
  if (before.cheats_shortcut_opt != after.cheats_shortcut_opt)
    push("shortcuts.cheats_menu",
         cheats_shortcut_name(after.cheats_shortcut_opt));
  if (before.toolbox_shortcut_opt != after.toolbox_shortcut_opt)
    push("shortcuts.toolbox",
         toolbox_shortcut_name(after.toolbox_shortcut_opt));
  return out;
}

bool settings_apply_kv_pairs(Settings *inout,
                             const std::vector<SettingsKeyValue> &changes) {
  if (!inout || changes.empty())
    return false;
  IniDoc doc;
  for (const auto &kv : changes) {
    if (!is_known_settings_key(kv.key))
      return false;
    doc.pairs[kv.key] = trim_view_copy(kv.value);
  }
  Settings next = *inout;
  if (const char *exact = ini_get(&doc, "app_jailbreak.exact_title_ids")) {
    if (!parse_allowlist_csv(exact, valid_exact_title_id,
                             &next.app_jailbreak_allowlist.exact_title_ids,
                             &next.app_jailbreak_allowlist.exact_title_id_count)) {
      return false;
    }
  }
  if (const char *prefixes = ini_get(&doc, "app_jailbreak.title_id_prefixes")) {
    if (!parse_allowlist_csv(prefixes, valid_title_id_prefix,
                             &next.app_jailbreak_allowlist.title_id_prefixes,
                             &next.app_jailbreak_allowlist.title_id_prefix_count)) {
      return false;
    }
  }
  apply_doc_fields(&doc, &next);
  next.schema_version = kSettingsSchemaVersion;
  *inout = next;
  return true;
}

bool settings_shm_publish(const Settings &in, uint64_t *generation_out) {
  std::lock_guard<std::mutex> lock(g_shm_mutex);
  if (g_rw_map == nullptr) {
    const std::string path = active_shm_path_locked();
    ensure_parent_dir(path.c_str());
    (void)chmod(ONION_SYSTEM_TMP_ROOT, 0777);
    const int fd = open(path.c_str(), O_RDWR | O_CREAT, 0644);
    if (fd < 0)
      return false;
    (void)fchmod(fd, 0644);
    if (ftruncate(fd, static_cast<off_t>(kSettingsShmBytes)) != 0) {
      close(fd);
      return false;
    }
    void *p = mmap(nullptr, kSettingsShmBytes, PROT_READ | PROT_WRITE,
                   MAP_SHARED, fd, 0);
    close(fd);
    if (p == MAP_FAILED)
      return false;
    g_rw_map = static_cast<OnionSettingsShm *>(p);
  }

  const bool had_valid =
      (__atomic_load_n(&g_rw_map->magic, __ATOMIC_RELAXED) == kSettingsShmMagic);
  const uint32_t base_seq =
      had_valid ? (__atomic_load_n(&g_rw_map->seq, __ATOMIC_RELAXED) & ~1u) : 0u;
  const uint64_t prev_gen =
      had_valid ? __atomic_load_n(&g_rw_map->generation, __ATOMIC_RELAXED)
                : 0ull;
  const uint32_t odd_seq = base_seq + 1u;
  const uint32_t even_seq = base_seq + 2u;
  const uint64_t next_gen = prev_gen + 1ull;

  __atomic_store_n(&g_rw_map->seq, odd_seq, __ATOMIC_RELEASE);
  __atomic_thread_fence(__ATOMIC_ACQ_REL);

  Settings clean = in;
  clean.schema_version = kSettingsSchemaVersion;
  __atomic_store_n(&g_rw_map->magic, kSettingsShmMagic, __ATOMIC_RELAXED);
  __atomic_store_n(&g_rw_map->generation, next_gen, __ATOMIC_RELAXED);
  std::memcpy(&g_rw_map->payload, &clean, sizeof(Settings));

  __atomic_thread_fence(__ATOMIC_RELEASE);
  __atomic_store_n(&g_rw_map->seq, even_seq, __ATOMIC_RELEASE);

  g_fallback_store.store(clean);
  if (generation_out)
    *generation_out = next_gen;
  return true;
}

bool settings_shm_read(Settings *out, uint64_t *generation_out) {
  if (!out)
    return false;
  const OnionSettingsShm *ro = g_ro_map.load(std::memory_order_acquire);
  if (ro == nullptr) {
    std::lock_guard<std::mutex> lock(g_shm_mutex);
    ro = g_ro_map.load(std::memory_order_relaxed);
    if (ro == nullptr) {
      const std::string path = active_shm_path_locked();
      const int fd = open(path.c_str(), O_RDONLY);
      if (fd < 0)
        return false;
      struct stat st {};
      if (fstat(fd, &st) != 0 ||
          static_cast<std::size_t>(st.st_size) < sizeof(OnionSettingsShm)) {
        close(fd);
        return false;
      }
      void *p =
          mmap(nullptr, kSettingsShmBytes, PROT_READ, MAP_SHARED, fd, 0);
      close(fd);
      if (p == MAP_FAILED)
        return false;
      ro = static_cast<const OnionSettingsShm *>(p);
      g_ro_map.store(ro, std::memory_order_release);
    }
  }

  for (int attempt = 0; attempt < 65536; ++attempt) {
    const uint32_t s1 = __atomic_load_n(&ro->seq, __ATOMIC_ACQUIRE);
    if (s1 == 0u)
      return false;
    if ((s1 & 1u) != 0u) {
      if (attempt >= 64)
        (void)sched_yield();
      continue;
    }
    const uint32_t magic = __atomic_load_n(&ro->magic, __ATOMIC_RELAXED);
    const uint64_t gen = __atomic_load_n(&ro->generation, __ATOMIC_RELAXED);
    Settings local{};
    std::memcpy(&local, &ro->payload, sizeof(Settings));
    __atomic_thread_fence(__ATOMIC_ACQUIRE);
    const uint32_t s2 = __atomic_load_n(&ro->seq, __ATOMIC_RELAXED);
    if (s1 == s2 && magic == kSettingsShmMagic &&
        local.schema_version == kSettingsSchemaVersion) {
      *out = local;
      if (generation_out)
        *generation_out = gen;
      return true;
    }
    if (attempt >= 64)
      (void)sched_yield();
  }
  return false;
}

Settings settings_current(uint64_t *generation_out) {
  Settings s{};
  if (settings_shm_read(&s, generation_out))
    return s;
  if (generation_out)
    *generation_out = 0;
  return g_fallback_store.snapshot();
}

void settings_set_fallback(const Settings &in) { g_fallback_store.store(in); }

void settings_shm_set_path_for_test(const char *path) {
  std::lock_guard<std::mutex> lock(g_shm_mutex);
  const OnionSettingsShm *ro = g_ro_map.exchange(nullptr, std::memory_order_acq_rel);
  if (ro != nullptr) {
    (void)munmap(const_cast<OnionSettingsShm *>(ro), kSettingsShmBytes);
  }
  if (g_rw_map != nullptr) {
    (void)munmap(g_rw_map, kSettingsShmBytes);
    g_rw_map = nullptr;
  }
  g_custom_shm_path = (path && *path) ? std::string(path) : std::string{};
  g_fallback_store.store(Settings{});
}

} // namespace onion
