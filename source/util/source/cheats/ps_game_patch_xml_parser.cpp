#include <onion/log.h>
#include "cheats/i_cheat_parser.hpp"

#include <cerrno>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <limits>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "cheats/cheat_engine_internal.h"
#include "cheats/xml_patch_service.hpp"

namespace onion::cheats {
namespace {

struct XmlAttribute {
  std::string name;
  std::string value;
};

struct XmlNode {
  std::string name;
  std::string text;
  std::vector<XmlAttribute> attributes;
  std::vector<size_t> children;
};

bool is_space(char c) {
  return c == ' ' || c == '\t' || c == '\r' || c == '\n';
}

std::string_view trim(std::string_view value) {
  while (!value.empty() && is_space(value.front())) {
    value.remove_prefix(1);
  }
  while (!value.empty() && is_space(value.back())) {
    value.remove_suffix(1);
  }
  return value;
}

bool append_utf8(uint32_t cp, std::string &out) {
  if (cp == 0 || cp > 0x10ffff || (cp >= 0xd800 && cp <= 0xdfff)) {
    return false;
  }
  if (cp <= 0x7f) {
    out.push_back(static_cast<char>(cp));
  } else if (cp <= 0x7ff) {
    out.push_back(static_cast<char>(0xc0 | (cp >> 6)));
    out.push_back(static_cast<char>(0x80 | (cp & 0x3f)));
  } else if (cp <= 0xffff) {
    out.push_back(static_cast<char>(0xe0 | (cp >> 12)));
    out.push_back(static_cast<char>(0x80 | ((cp >> 6) & 0x3f)));
    out.push_back(static_cast<char>(0x80 | (cp & 0x3f)));
  } else {
    out.push_back(static_cast<char>(0xf0 | (cp >> 18)));
    out.push_back(static_cast<char>(0x80 | ((cp >> 12) & 0x3f)));
    out.push_back(static_cast<char>(0x80 | ((cp >> 6) & 0x3f)));
    out.push_back(static_cast<char>(0x80 | (cp & 0x3f)));
  }
  return true;
}

bool parse_codepoint(std::string_view digits, unsigned base, uint32_t &out) {
  if (digits.empty()) {
    return false;
  }
  uint64_t value = 0;
  for (char c : digits) {
    unsigned digit;
    if (c >= '0' && c <= '9') {
      digit = static_cast<unsigned>(c - '0');
    } else if (c >= 'a' && c <= 'f') {
      digit = static_cast<unsigned>(c - 'a' + 10);
    } else if (c >= 'A' && c <= 'F') {
      digit = static_cast<unsigned>(c - 'A' + 10);
    } else {
      return false;
    }
    if (digit >= base || value > (0x10ffffu - digit) / base) {
      return false;
    }
    value = value * base + digit;
  }
  out = static_cast<uint32_t>(value);
  return true;
}

bool decode_entities(std::string_view input, std::string &out) {
  for (size_t i = 0; i < input.size();) {
    if (input[i] != '&') {
      if (input[i] == '\0') {
        return false;
      }
      out.push_back(input[i++]);
      continue;
    }
    const size_t end = input.find(';', i + 1);
    if (end == std::string_view::npos) {
      return false;
    }
    const std::string_view entity = input.substr(i + 1, end - i - 1);
    if (entity == "amp") {
      out.push_back('&');
    } else if (entity == "lt") {
      out.push_back('<');
    } else if (entity == "gt") {
      out.push_back('>');
    } else if (entity == "quot") {
      out.push_back('"');
    } else if (entity == "apos") {
      out.push_back('\'');
    } else if (!entity.empty() && entity.front() == '#') {
      const bool hex = entity.size() > 1 &&
                       (entity[1] == 'x' || entity[1] == 'X');
      const std::string_view digits = entity.substr(hex ? 2 : 1);
      uint32_t cp = 0;
      if (!parse_codepoint(digits, hex ? 16u : 10u, cp) ||
          !append_utf8(cp, out)) {
        return false;
      }
    } else {
      return false;
    }
    i = end + 1;
  }
  return true;
}

bool is_name_start(char c) {
  return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || c == '_' ||
         c == ':';
}

bool is_name_char(char c) {
  return is_name_start(c) || (c >= '0' && c <= '9') || c == '-' || c == '.';
}

class XmlDocumentParser {
public:
  bool parse(const uint8_t *data, size_t size) {
    if (data == nullptr || size == 0 || size > 4 * 1024 * 1024) {
      return false;
    }
    input_ = std::string_view(reinterpret_cast<const char *>(data), size);
    if (input_.size() >= 3 &&
        static_cast<uint8_t>(input_[0]) == 0xef &&
        static_cast<uint8_t>(input_[1]) == 0xbb &&
        static_cast<uint8_t>(input_[2]) == 0xbf) {
      pos_ = 3;
    }
    XmlNode document_node;
    document_node.name = "#document";
    nodes_.push_back(std::move(document_node));
    stack_.push_back(0);
    size_t root_count = 0;

    while (pos_ < input_.size()) {
      if (input_[pos_] != '<') {
        if (!parse_text()) {
          return false;
        }
        continue;
      }
      if (starts_with("<!--")) {
        if (!parse_comment()) {
          return false;
        }
      } else if (starts_with("<?")) {
        if (!parse_processing_instruction()) {
          return false;
        }
      } else if (starts_with("</")) {
        if (!parse_end_tag()) {
          return false;
        }
      } else if (starts_with("<!")) {
        return false; // DTD and other declarations are not needed here.
      } else {
        if (!parse_start_tag(root_count)) {
          return false;
        }
      }
    }
    return root_count == 1 && stack_.size() == 1 &&
           nodes_[0].children.size() == 1;
  }

  const std::vector<XmlNode> &nodes() const { return nodes_; }

private:
  bool starts_with(std::string_view value) const {
    return input_.substr(pos_, value.size()) == value;
  }

  void skip_space() {
    while (pos_ < input_.size() && is_space(input_[pos_])) {
      ++pos_;
    }
  }

  bool parse_name(std::string &out) {
    if (pos_ >= input_.size() || !is_name_start(input_[pos_])) {
      return false;
    }
    const size_t begin = pos_++;
    while (pos_ < input_.size() && is_name_char(input_[pos_])) {
      ++pos_;
    }
    out.assign(input_.substr(begin, pos_ - begin));
    return true;
  }

  bool parse_text() {
    const size_t end = input_.find('<', pos_);
    const size_t stop = end == std::string_view::npos ? input_.size() : end;
    std::string decoded;
    if (!decode_entities(input_.substr(pos_, stop - pos_), decoded)) {
      return false;
    }
    if (stack_.size() == 1) {
      if (!trim(decoded).empty()) {
        return false;
      }
    } else {
      nodes_[stack_.back()].text += decoded;
    }
    pos_ = stop;
    return true;
  }

  bool parse_comment() {
    const size_t end = input_.find("-->", pos_ + 4);
    if (end == std::string_view::npos ||
        input_.substr(pos_ + 4, end - pos_ - 4).find("--") !=
            std::string_view::npos) {
      return false;
    }
    pos_ = end + 3;
    return true;
  }

  bool parse_processing_instruction() {
    const size_t end = input_.find("?>", pos_ + 2);
    if (end == std::string_view::npos) {
      return false;
    }
    pos_ = end + 2;
    return true;
  }

  bool parse_end_tag() {
    pos_ += 2;
    std::string name;
    if (!parse_name(name)) {
      return false;
    }
    skip_space();
    if (pos_ >= input_.size() || input_[pos_++] != '>' || stack_.size() <= 1 ||
        nodes_[stack_.back()].name != name) {
      return false;
    }
    stack_.pop_back();
    return true;
  }

  bool parse_start_tag(size_t &root_count) {
    ++pos_; // '<'
    XmlNode node;
    if (!parse_name(node.name)) {
      return false;
    }
    for (;;) {
      const size_t before_space = pos_;
      skip_space();
      const bool separated = pos_ != before_space;
      if (pos_ >= input_.size()) {
        return false;
      }
      if (input_[pos_] == '>') {
        ++pos_;
        break;
      }
      if (input_[pos_] == '/' && pos_ + 1 < input_.size() &&
          input_[pos_ + 1] == '>') {
        pos_ += 2;
        break;
      }
      if (!separated) {
        return false;
      }

      XmlAttribute attr;
      if (node.attributes.size() >= 64) {
        return false;
      }
      if (!parse_name(attr.name)) {
        return false;
      }
      for (const XmlAttribute &previous : node.attributes) {
        if (previous.name == attr.name) {
          return false;
        }
      }
      skip_space();
      if (pos_ >= input_.size() || input_[pos_++] != '=') {
        return false;
      }
      skip_space();
      if (pos_ >= input_.size() ||
          (input_[pos_] != '\'' && input_[pos_] != '"')) {
        return false;
      }
      const char quote = input_[pos_++];
      const size_t end = input_.find(quote, pos_);
      if (end == std::string_view::npos ||
          input_.substr(pos_, end - pos_).find('<') != std::string_view::npos ||
          !decode_entities(input_.substr(pos_, end - pos_), attr.value)) {
        return false;
      }
      pos_ = end + 1;
      node.attributes.push_back(std::move(attr));
    }

    if (nodes_.size() >= 200000) {
      return false;
    }
    const bool self_closing = input_[pos_ - 2] == '/' &&
                              input_[pos_ - 1] == '>';
    const size_t parent = stack_.back();
    if (parent == 0 && ++root_count > 1) {
      return false;
    }
    const size_t index = nodes_.size();
    nodes_.push_back(std::move(node));
    nodes_[parent].children.push_back(index);
    if (!self_closing) {
      stack_.push_back(index);
    }
    return true;
  }

  std::string_view input_;
  size_t pos_ = 0;
  std::vector<XmlNode> nodes_;
  std::vector<size_t> stack_;
};

std::vector<const XmlNode *> children_named(const std::vector<XmlNode> &nodes,
                                           const XmlNode &parent,
                                           const char *name) {
  std::vector<const XmlNode *> result;
  for (size_t index : parent.children) {
    if (nodes[index].name == name) {
      result.push_back(&nodes[index]);
    }
  }
  return result;
}

const std::string *attribute(const XmlNode &node, const char *name) {
  for (const XmlAttribute &attr : node.attributes) {
    if (attr.name == name) {
      return &attr.value;
    }
  }
  return nullptr;
}

bool unique_node_value(const std::vector<XmlNode> &nodes, const XmlNode &node,
                     const char *name, std::string_view &value) {
  const std::string *attr = attribute(node, name);
  const XmlNode *child = nullptr;
  size_t child_count = 0;
  for (size_t index : node.children) {
    if (nodes[index].name == name) {
      child = &nodes[index];
      ++child_count;
    }
  }
  if (child_count > 1 || (attr != nullptr && child_count != 0)) {
    return false;
  }
  if (attr != nullptr) {
    value = trim(*attr);
  } else if (child != nullptr) {
    value = trim(child->text);
  } else {
    value = {};
  }
  return true;
}

std::string_view node_value(const std::vector<XmlNode> &nodes,
                           const XmlNode &node, const char *name) {
  std::string_view value;
  return unique_node_value(nodes, node, name, value) ? value
                                                   : std::string_view{};
}

bool copy_string(std::string_view value, char *out, size_t capacity,
                bool required) {
  value = trim(value);
  if (capacity == 0 || (required && value.empty()) || value.size() >= capacity) {
    return false;
  }
  if (!value.empty()) {
    std::memcpy(out, value.data(), value.size());
  }
  out[value.size()] = '\0';
  return true;
}

void copy_string_truncated_utf8(std::string_view value, char *out,
                             size_t capacity) {
  if (capacity == 0) {
    return;
  }
  value = trim(value);
  size_t len = value.size();
  if (len >= capacity) {
    len = capacity - 1;
    /* Step back over UTF-8 continuation bytes (10xxxxxx) to stay valid UTF-8. */
    while (len > 0 &&
           (static_cast<unsigned char>(value[len]) & 0xc0u) == 0x80u) {
      --len;
    }
  }
  if (len > 0) {
    std::memcpy(out, value.data(), len);
  }
  out[len] = '\0';
}

bool version_matches(std::string_view versions, std::string_view target) {
  while (!versions.empty()) {
    const size_t comma = versions.find(',');
    const std::string_view candidate =
        trim(versions.substr(0, comma));
    const bool mask_version =
        candidate.size() == 4 &&
        (candidate[0] == 'm' || candidate[0] == 'M') &&
        (candidate[1] == 'a' || candidate[1] == 'A') &&
        (candidate[2] == 's' || candidate[2] == 'S') &&
        (candidate[3] == 'k' || candidate[3] == 'K');
    if (candidate == target || mask_version) {
      return true;
    }
    if (comma == std::string_view::npos) {
      break;
    }
    versions.remove_prefix(comma + 1);
  }
  return false;
}

std::string uppercase_ascii(std::string_view value) {
  std::string result(value);
  for (char &c : result) {
    if (c >= 'a' && c <= 'z') {
      c = static_cast<char>(c - 'a' + 'A');
    }
  }
  return result;
}

bool parse_unsigned_digits(std::string_view value, unsigned base,
                         uint64_t &out) {
  if (value.empty()) {
    return false;
  }
  uint64_t result = 0;
  for (char c : value) {
    unsigned digit;
    if (c >= '0' && c <= '9') {
      digit = static_cast<unsigned>(c - '0');
    } else if (c >= 'a' && c <= 'f') {
      digit = static_cast<unsigned>(c - 'a' + 10);
    } else if (c >= 'A' && c <= 'F') {
      digit = static_cast<unsigned>(c - 'A' + 10);
    } else {
      return false;
    }
    if (digit >= base ||
        result > (std::numeric_limits<uint64_t>::max() - digit) / base) {
      return false;
    }
    result = result * base + digit;
  }
  out = result;
  return true;
}

bool parse_hex(std::string_view value, uint64_t &out) {
  value = trim(value);
  if (value.size() >= 2 && value[0] == '0' &&
      (value[1] == 'x' || value[1] == 'X')) {
    value.remove_prefix(2);
  } else if (!value.empty() && (value.front() == '#' || value.front() == '$')) {
    value.remove_prefix(1);
  }
  return parse_unsigned_digits(value, 16, out);
}

bool parse_address_number(std::string_view value, uint64_t &out) {
  value = trim(value);
  if (value.size() >= 2 && value[0] == '0' &&
      (value[1] == 'x' || value[1] == 'X')) {
    value.remove_prefix(2);
    return parse_unsigned_digits(value, 16, out);
  }
  if (value.size() > 1 && value.front() == '0') {
    return parse_unsigned_digits(value.substr(1), 8, out);
  }
  return parse_unsigned_digits(value, 10, out);
}

bool parse_signed_offset(std::string_view value, int64_t &out) {
  value = trim(value);
  if (value.empty()) {
    out = 0;
    return true;
  }
  bool negative = false;
  if (value.front() == '-' || value.front() == '+') {
    negative = value.front() == '-';
    value.remove_prefix(1);
  }
  unsigned base = 10;
  if (value.size() >= 2 && value[0] == '0' &&
      (value[1] == 'x' || value[1] == 'X')) {
    value.remove_prefix(2);
    base = 16;
  } else if (!value.empty() && (value.front() == '#' || value.front() == '$')) {
    value.remove_prefix(1);
    base = 16;
  } else if (value.size() > 1 && value.front() == '0') {
    value.remove_prefix(1);
    base = 8;
  }
  uint64_t magnitude = 0;
  const uint64_t negative_limit =
      static_cast<uint64_t>(std::numeric_limits<int64_t>::max()) + 1;
  if (!parse_unsigned_digits(value, base, magnitude) ||
      magnitude > (negative ? negative_limit
                            : static_cast<uint64_t>(
                                  std::numeric_limits<int64_t>::max()))) {
    return false;
  }
  if (negative && magnitude == negative_limit) {
    out = std::numeric_limits<int64_t>::min();
  } else {
    out = negative ? -static_cast<int64_t>(magnitude)
                   : static_cast<int64_t>(magnitude);
  }
  return true;
}

int hex_nibble(char c) {
  if (c >= '0' && c <= '9') {
    return c - '0';
  }
  if (c >= 'a' && c <= 'f') {
    return c - 'a' + 10;
  }
  if (c >= 'A' && c <= 'F') {
    return c - 'A' + 10;
  }
  return -1;
}

bool decode_pattern(std::string_view value, onion_patch_t &patch) {
  size_t fixed_bytes = 0;
  for (size_t i = 0; i < value.size();) {
    if (is_space(value[i])) {
      ++i;
      continue;
    }
    if (patch.pattern_len >= ONION_MAX_PATTERN_BYTES) {
      return false;
    }
    if (value[i] == '?') {
      ++i;
      if (i < value.size() && value[i] == '?') {
        ++i;
      }
      patch.pattern[patch.pattern_len] = 0;
      patch.pattern_mask[patch.pattern_len++] = 0;
      continue;
    }
    if (i + 1 >= value.size()) {
      return false;
    }
    const int high = hex_nibble(value[i]);
    const int low = hex_nibble(value[i + 1]);
    if (high < 0 || low < 0) {
      return false;
    }
    patch.pattern[patch.pattern_len] =
        static_cast<uint8_t>((high << 4) | low);
    patch.pattern_mask[patch.pattern_len++] = 0xff;
    ++fixed_bytes;
    i += 2;
  }
  return patch.pattern_len > 0 && fixed_bytes > 0;
}

bool parse_jump_size(std::string_view value, uint16_t &out) {
  value = trim(value);
  if (value.empty()) {
    out = 5;
    return true;
  }
  uint64_t parsed = 0;
  if (!parse_unsigned_digits(value, 10, parsed) || parsed < 5 ||
      parsed > ONION_MAX_PATCH_BYTES) {
    return false;
  }
  out = static_cast<uint16_t>(parsed);
  return true;
}

bool has_hex_alpha(std::string_view value) {
  for (char c : value) {
    if ((c >= 'a' && c <= 'f') || (c >= 'A' && c <= 'F')) {
      return true;
    }
  }
  return false;
}

bool parse_typed_integer(std::string_view value, size_t width, uint64_t &out) {
  value = trim(value);
  bool negative = false;
  if (!value.empty() && value.front() == '-') {
    negative = true;
    value.remove_prefix(1);
  }
  unsigned base = 10;
  if (value.size() >= 2 && value[0] == '0' &&
      (value[1] == 'x' || value[1] == 'X')) {
    value.remove_prefix(2);
    base = 16;
  } else if (!value.empty() &&
             (value.front() == '#' || value.front() == '$')) {
    value.remove_prefix(1);
    base = 16;
  } else if (!negative && has_hex_alpha(value)) {
    /* Upstream PS-Game-Patch occasionally omits 0x on hex literals (e.g. "6a0159"). */
    base = 16;
  }
  uint64_t number = 0;
  if (!parse_unsigned_digits(value, base, number)) {
    return false;
  }
  if (negative) {
    const unsigned bits = static_cast<unsigned>(width * 8);
    const uint64_t max_magnitude = uint64_t{1} << (bits - 1);
    if (number > max_magnitude) {
      return false;
    }
    number = uint64_t{0} - number;
  } else if (width < sizeof(number) && (number >> (width * 8)) != 0) {
    return false;
  }
  out = number;
  return true;
}

bool decode_bytes(std::string_view value, uint8_t *out, size_t capacity,
                 size_t &length) {
  value = trim(value);
  if (value.size() >= 2 && value[0] == '0' &&
      (value[1] == 'x' || value[1] == 'X')) {
    value.remove_prefix(2);
  } else if (!value.empty() && (value.front() == '#' || value.front() == '$')) {
    value.remove_prefix(1);
  }
  std::string digits;
  digits.reserve(value.size());
  for (char c : value) {
    if (is_space(c) || c == '-' || c == '_') {
      continue;
    }
    digits.push_back(c);
  }
  if (digits.empty() || (digits.size() & 1) != 0 ||
      digits.size() / 2 > capacity) {
    return false;
  }
  for (size_t i = 0; i < digits.size(); i += 2) {
    uint64_t byte = 0;
    if (!parse_hex(std::string_view(digits).substr(i, 2), byte)) {
      return false;
    }
    out[i / 2] = static_cast<uint8_t>(byte);
  }
  length = digits.size() / 2;
  return true;
}

bool decode_utf8(std::string_view input, std::vector<uint32_t> &codepoints) {
  for (size_t i = 0; i < input.size();) {
    const uint8_t first = static_cast<uint8_t>(input[i++]);
    uint32_t cp;
    size_t following;
    if (first <= 0x7f) {
      cp = first;
      following = 0;
    } else if (first >= 0xc2 && first <= 0xdf) {
      cp = first & 0x1f;
      following = 1;
    } else if (first >= 0xe0 && first <= 0xef) {
      cp = first & 0x0f;
      following = 2;
    } else if (first >= 0xf0 && first <= 0xf4) {
      cp = first & 0x07;
      following = 3;
    } else {
      return false;
    }
    if (following > input.size() - i) {
      return false;
    }
    for (size_t n = 0; n < following; ++n) {
      const uint8_t next = static_cast<uint8_t>(input[i++]);
      if ((next & 0xc0) != 0x80) {
        return false;
      }
      cp = (cp << 6) | (next & 0x3f);
    }
    if ((following == 1 && cp < 0x80) ||
        (following == 2 && cp < 0x800) ||
        (following == 3 && cp < 0x10000) || cp > 0x10ffff ||
        (cp >= 0xd800 && cp <= 0xdfff) || cp == 0) {
      return false;
    }
    codepoints.push_back(cp);
  }
  return true;
}

bool parse_string_escape(std::string_view input, size_t &position,
                       uint32_t &codepoint) {
  if (position >= input.size() || input[position] != '\\' ||
      position + 1 >= input.size()) {
    return false;
  }
  position += 1;
  const char escaped = input[position++];
  switch (escaped) {
  case 'n':
    codepoint = '\n';
    return true;
  case 't':
    codepoint = '\t';
    return true;
  case 'r':
    codepoint = '\r';
    return true;
  case '0':
    codepoint = 0;
    return true;
  case '\\':
    codepoint = '\\';
    return true;
  case 'x': {
    if (input.size() - position < 2) {
      return false;
    }
    uint64_t byte = 0;
    if (!parse_unsigned_digits(input.substr(position, 2), 16, byte)) {
      return false;
    }
    position += 2;
    codepoint = static_cast<uint32_t>(byte);
    return true;
  }
  default:
    return false;
  }
}

bool append_utf8_value(std::string_view value, onion_patch_t &patch) {
  for (size_t position = 0; position < value.size();) {
    if (value[position] == '\\') {
      uint32_t cp = 0;
      if (!parse_string_escape(value, position, cp) || cp > 0xff ||
          patch.on_len >= sizeof(patch.on)) {
        return false;
      }
      patch.on[patch.on_len++] = static_cast<uint8_t>(cp);
      continue;
    }
    const size_t escape = value.find('\\', position);
    const size_t end = escape == std::string_view::npos ? value.size() : escape;
    std::vector<uint32_t> codepoints;
    const std::string_view segment = value.substr(position, end - position);
    if (!decode_utf8(segment, codepoints) ||
        segment.size() > sizeof(patch.on) - patch.on_len) {
      return false;
    }
    std::memcpy(patch.on + patch.on_len, segment.data(), segment.size());
    patch.on_len += segment.size();
    position = end;
  }
  return patch.on_len > 0;
}

bool decode_string_codepoints(std::string_view value,
                            std::vector<uint32_t> &codepoints) {
  for (size_t position = 0; position < value.size();) {
    if (value[position] == '\\') {
      uint32_t cp = 0;
      if (!parse_string_escape(value, position, cp)) {
        return false;
      }
      codepoints.push_back(cp);
      continue;
    }
    const size_t escape = value.find('\\', position);
    const size_t end = escape == std::string_view::npos ? value.size() : escape;
    std::vector<uint32_t> segment;
    if (!decode_utf8(value.substr(position, end - position), segment)) {
      return false;
    }
    codepoints.insert(codepoints.end(), segment.begin(), segment.end());
    position = end;
  }
  return !codepoints.empty();
}

bool decode_value(std::string_view type, std::string_view value,
                 onion_patch_t &patch) {
  if (type == "bytes") {
    return decode_bytes(value, patch.on, sizeof(patch.on), patch.on_len);
  }
  if (type == "utf8") {
    if (value.empty() || value.size() > sizeof(patch.on) ||
        !append_utf8_value(value, patch)) {
      return false;
    }
    return true;
  }
  if (type == "utf16") {
    std::vector<uint32_t> codepoints;
    if (value.empty() || value.size() > sizeof(patch.on) ||
        !decode_string_codepoints(value, codepoints)) {
      return false;
    }
    for (uint32_t cp : codepoints) {
      if (cp <= 0xffff) {
        if (patch.on_len + 2 > sizeof(patch.on)) {
          return false;
        }
        patch.on[patch.on_len++] = static_cast<uint8_t>(cp);
        patch.on[patch.on_len++] = static_cast<uint8_t>(cp >> 8);
      } else {
        if (patch.on_len + 4 > sizeof(patch.on)) {
          return false;
        }
        cp -= 0x10000;
        const uint16_t high = static_cast<uint16_t>(0xd800 | (cp >> 10));
        const uint16_t low = static_cast<uint16_t>(0xdc00 | (cp & 0x3ff));
        patch.on[patch.on_len++] = static_cast<uint8_t>(high);
        patch.on[patch.on_len++] = static_cast<uint8_t>(high >> 8);
        patch.on[patch.on_len++] = static_cast<uint8_t>(low);
        patch.on[patch.on_len++] = static_cast<uint8_t>(low >> 8);
      }
    }
    return true;
  }
  if (type == "float32") {
    std::string text(trim(value));
    if (text.empty()) {
      return false;
    }
    char *end = nullptr;
    errno = 0;
    const float number = std::strtof(text.c_str(), &end);
    if (errno == ERANGE || end == text.c_str() || *end != '\0' ||
        !std::isfinite(number)) {
      return false;
    }
    uint32_t bits;
    std::memcpy(&bits, &number, sizeof(bits));
    for (size_t i = 0; i < 4; ++i) {
      patch.on[i] = static_cast<uint8_t>(bits >> (i * 8));
    }
    patch.on_len = 4;
    return true;
  }
  if (type == "float64") {
    std::string text(trim(value));
    if (text.empty()) {
      return false;
    }
    char *end = nullptr;
    errno = 0;
    const double number = std::strtod(text.c_str(), &end);
    if (errno == ERANGE || end == text.c_str() || *end != '\0' ||
        !std::isfinite(number)) {
      return false;
    }
    uint64_t bits;
    std::memcpy(&bits, &number, sizeof(bits));
    for (size_t i = 0; i < 8; ++i) {
      patch.on[i] = static_cast<uint8_t>(bits >> (i * 8));
    }
    patch.on_len = 8;
    return true;
  }

  size_t width = 0;
  if (type == "byte") {
    width = 1;
  } else if (type == "bytes16") {
    width = 2;
  } else if (type == "bytes32") {
    width = 4;
  } else if (type == "bytes64") {
    width = 8;
  } else {
    return false;
  }
  uint64_t number = 0;
  if (!parse_typed_integer(value, width, number)) {
    return false;
  }
  for (size_t i = 0; i < width; ++i) {
    patch.on[i] = static_cast<uint8_t>(number >> (i * 8));
  }
  patch.on_len = width;
  return true;
}

bool is_patch_line_field(std::string_view name) {
  return name == "Type" || name == "Address" || name == "Value" ||
         name == "Offset" || name == "Target" || name == "Size";
}

bool has_node_field(const std::vector<XmlNode> &nodes, const XmlNode &node,
                  const char *name) {
  if (attribute(node, name) != nullptr) {
    return true;
  }
  for (size_t child : node.children) {
    if (nodes[child].name == name) {
      return true;
    }
  }
  return false;
}

bool build_metadata(const std::vector<XmlNode> &nodes, const XmlNode &metadata,
                   uint64_t image_base, onion_cheat_entry_t &entry,
                   std::string &reason) {
  std::string_view name;
  std::string_view app_elf;
  std::string_view note;
  if (!unique_node_value(nodes, metadata, "Name", name) ||
      !unique_node_value(nodes, metadata, "AppElf", app_elf) ||
      !unique_node_value(nodes, metadata, "Note", note)) {
    reason = "repeated or ambiguous Name/AppElf/Note";
    return false;
  }
  if (!copy_string(name, entry.name, sizeof(entry.name), true) ||
      !copy_string(app_elf, entry.module_name, sizeof(entry.module_name), true)) {
    reason = "missing or oversized Name/AppElf";
    return false;
  }
  copy_string_truncated_utf8(note, entry.description, sizeof(entry.description));
  const std::vector<const XmlNode *> patch_lists =
      children_named(nodes, metadata, "PatchList");
  if (patch_lists.size() != 1) {
    reason = "PatchList is missing or repeated";
    return false;
  }
  const XmlNode *list = patch_lists.front();
  const std::vector<const XmlNode *> lines = children_named(nodes, *list, "Line");
  if (lines.empty()) {
    reason = "PatchList is empty";
    return false;
  }
  if (lines.size() > 4096) {
    reason = "PatchList exceeds the supported line count";
    return false;
  }
  for (size_t child : list->children) {
    if (nodes[child].name != "Line") {
      reason = "PatchList contains an unsupported element";
      return false;
    }
  }
  std::vector<onion_patch_t> patches;
  patches.reserve(lines.size());
  for (const XmlNode *line : lines) {
    if (!trim(line->text).empty()) {
      reason = "Line contains unsupported text";
      return false;
    }
    for (const XmlAttribute &attr : line->attributes) {
      if (!is_patch_line_field(attr.name)) {
        reason = "Line contains an unsupported attribute";
        return false;
      }
    }
    for (size_t child : line->children) {
      if (!is_patch_line_field(nodes[child].name) ||
          !nodes[child].children.empty() ||
          !nodes[child].attributes.empty()) {
        reason = "Line contains an unsupported element";
        return false;
      }
    }
    onion_patch_t patch{};
    std::string_view type;
    std::string_view address;
    std::string_view value;
    std::string_view offset_text;
    std::string_view target_text;
    std::string_view size_text;
    if (!unique_node_value(nodes, *line, "Type", type) ||
        !unique_node_value(nodes, *line, "Address", address) ||
        !unique_node_value(nodes, *line, "Value", value) ||
        !unique_node_value(nodes, *line, "Offset", offset_text) ||
        !unique_node_value(nodes, *line, "Target", target_text) ||
        !unique_node_value(nodes, *line, "Size", size_text)) {
      reason = "line has repeated or ambiguous fields";
      return false;
    }

    const bool has_offset = has_node_field(nodes, *line, "Offset");
    const bool has_target = has_node_field(nodes, *line, "Target");
    const bool has_size = has_node_field(nodes, *line, "Size");
    const bool is_pattern = type == "mask" || type == "mask_jump32";
    if ((!is_pattern && (has_offset || has_target || has_size)) ||
        (type == "mask" && (has_target || has_size))) {
      reason = "line contains fields that are not supported by its Type";
      return false;
    }

    bool is_direct = false;
    if (type == "mask" || type == "mask_jump32") {
      patch.kind = type == "mask" ? ONION_PATCH_MASK
                                  : ONION_PATCH_MASK_JUMP32;
      if (address.empty() || value.empty() ||
          (has_offset && offset_text.empty()) ||
          !decode_pattern(address, patch) ||
          !parse_signed_offset(offset_text, patch.pattern_offset) ||
          !decode_value("bytes", value, patch)) {
        reason = "malformed pattern, offset, or payload";
        return false;
      }
      if (type == "mask_jump32") {
        size_t target_len = 0;
        if (!decode_bytes(target_text, patch.target, sizeof(patch.target),
                         target_len) ||
            target_len > ONION_MAX_PATTERN_BYTES ||
            (has_size && size_text.empty()) ||
            !parse_jump_size(size_text, patch.jump_size)) {
          reason = "mask_jump32 requires valid Target bytes and Size >= 5";
          return false;
        }
        patch.target_len = static_cast<uint16_t>(target_len);
      }
    } else {
      patch.kind = ONION_PATCH_DIRECT;
      uint64_t parsed_address = 0;
      if (type.empty() || address.empty() || value.empty() ||
          !parse_address_number(address, parsed_address) ||
          parsed_address < image_base ||
          !decode_value(type, value, patch)) {
        reason = "malformed address/value or unsupported Type";
        return false;
      }
      patch.offset = parsed_address - image_base;
      if (patch.offset > std::numeric_limits<uint64_t>::max() - patch.on_len) {
        reason = "patch address range overflows";
        return false;
      }
      is_direct = true;
    }

    if (is_direct) {
      for (const onion_patch_t &previous : patches) {
        if (previous.kind != ONION_PATCH_DIRECT) {
          continue;
        }
        const uint64_t previous_end = previous.offset + previous.on_len;
        const uint64_t current_end = patch.offset + patch.on_len;
        if (patch.offset < previous_end && previous.offset < current_end) {
          reason = "PatchList contains overlapping direct-address lines";
          return false;
        }
      }
    }
    patch.restore_original = true;
    patches.push_back(patch);
  }
  entry.patch_count = patches.size();
  entry.patch_capacity = patches.size();
  entry.patches = static_cast<onion_patch_t *>(
      std::calloc(patches.size(), sizeof(onion_patch_t)));
  if (entry.patches == nullptr) {
    entry.patch_count = 0;
    entry.patch_capacity = 0;
    reason = "out of memory";
    return false;
  }
  std::memcpy(entry.patches, patches.data(), patches.size() * sizeof(patches[0]));
  return true;
}

} // namespace

class PsGamePatchXmlParser final : public ICheatParser {
public:
  const char *name() const override { return "xml"; }

  void set_target_game(const char *title_id, const char *version) override {
    target_title_id_ = title_id ? title_id : "";
    target_version_ = version ? version : "";
  }

  int parse(const uint8_t *data, size_t size, onion_cheat_file_t &out) override {
    onion_cheat_file_clear(&out);
    if (target_title_id_.empty() || target_version_.empty()) {
      LOG_WARN("[cheats] Illusion XML requires title and version context");
      return -1;
    }
    XmlDocumentParser parser;
    if (!parser.parse(data, size)) {
      LOG_WARN("[cheats] malformed or unsupported Illusion XML document");
      return -1;
    }
    const std::vector<XmlNode> &nodes = parser.nodes();
    const XmlNode &root = nodes[nodes[0].children[0]];
    if (root.name != "Patch") {
      LOG_WARN("[cheats] Illusion XML root is not Patch");
      return -1;
    }
    const std::vector<const XmlNode *> title_lists =
        children_named(nodes, root, "TitleID");
    if (title_lists.size() != 1) {
      LOG_WARN("[cheats] Illusion XML TitleID list is missing or repeated");
      return -1;
    }
    const XmlNode *title_list = title_lists.front();
    bool title_matches = false;
    for (const XmlNode *id : children_named(nodes, *title_list, "ID")) {
      if (uppercase_ascii(trim(id->text)) == target_title_id_) {
        title_matches = true;
        break;
      }
    }
    if (!title_matches) {
      LOG_DEBUG("[cheats] Illusion XML title does not match %s",
                target_title_id_.c_str());
      return -1;
    }

    std::snprintf(out.name, sizeof(out.name), "XML Game Patch");
    bool title_populated = false;
    const std::vector<const XmlNode *> metadata_nodes =
        children_named(nodes, root, "Metadata");
    size_t accepted = 0;
    size_t total_patches = 0;
    for (const XmlNode *metadata : metadata_nodes) {
      std::string_view app_version;
      if (!unique_node_value(nodes, *metadata, "AppVer", app_version)) {
        LOG_WARN("[cheats] skip Illusion metadata with ambiguous AppVer");
        continue;
      }
      if (!version_matches(app_version, target_version_)) {
        continue;
      }
      uint64_t image_base = 0x00400000;
      std::string_view base;
      if (!unique_node_value(nodes, *metadata, "ImageBase", base) ||
          (!base.empty() && !parse_address_number(base, image_base))) {
        LOG_WARN("[cheats] Illusion metadata has invalid or ambiguous ImageBase");
        continue;
      }
      onion_cheat_entry_t entry{};
      std::string reason;
      if (!build_metadata(nodes, *metadata, image_base, entry, reason)) {
        std::string metadata_name(node_value(nodes, *metadata, "Name"));
        if (metadata_name.size() > 127) {
          metadata_name.resize(127);
        }
        LOG_WARN("[cheats] skip Illusion metadata '%s': %s",
                 metadata_name.c_str(), reason.c_str());
        if (entry.patches != nullptr) {
          onion_cheat_secure_zero(entry.patches,
                                  entry.patch_capacity * sizeof(onion_patch_t));
          std::free(entry.patches);
        }
        continue;
      }
      if (entry.patch_count > 4096 - total_patches) {
        onion_cheat_secure_zero(entry.patches,
                                entry.patch_capacity * sizeof(onion_patch_t));
        std::free(entry.patches);
        LOG_WARN("[cheats] Illusion XML exceeds total patch limit");
        onion_cheat_file_clear(&out);
        return -1;
      }
      if (!title_populated) {
        const std::string_view game_title = node_value(nodes, *metadata, "Title");
        if (!game_title.empty()) {
          copy_string_truncated_utf8(game_title, out.name, sizeof(out.name));
          title_populated = true;
        }
      }
      const std::string_view author_field = node_value(nodes, *metadata, "Author");
      if (!author_field.empty()) {
        std::string_view remaining = author_field;
        while (!remaining.empty()) {
          const size_t sep = remaining.find(',');
          const std::string_view part = trim(remaining.substr(0, sep));
          if (!part.empty()) {
            std::string author_str(part);
            (void)onion_cheat_file_add_author(&out, author_str.c_str());
          }
          if (sep == std::string_view::npos) {
            break;
          }
          remaining.remove_prefix(sep + 1);
        }
      }
      if (out.process[0] == '\0') {
        std::snprintf(out.process, sizeof(out.process), "%s", entry.module_name);
      }
      if (onion_cheat_file_ensure_cheat(&out) != 0) {
        onion_cheat_secure_zero(entry.patches,
                                entry.patch_capacity * sizeof(onion_patch_t));
        std::free(entry.patches);
        onion_cheat_file_clear(&out);
        return -1;
      }
      out.cheats[out.cheat_count++] = entry;
      ++accepted;
      total_patches += entry.patch_count;
    }
    return accepted > 0 ? 0 : -1;
  }

private:
  std::string target_title_id_;
  std::string target_version_;
};

bool inspect_ps_game_patch_xml_summary(const uint8_t *data, size_t size,
                                  PsGamePatchXmlSummary &out) {
  out = {};
  XmlDocumentParser parser;
  if (!parser.parse(data, size)) {
    return false;
  }
  const std::vector<XmlNode> &nodes = parser.nodes();
  const XmlNode &root = nodes[nodes[0].children[0]];
  if (root.name != "Patch") {
    return false;
  }
  const std::vector<const XmlNode *> title_lists =
      children_named(nodes, root, "TitleID");
  if (title_lists.size() != 1) {
    return false;
  }
  for (const XmlNode *id : children_named(nodes, *title_lists.front(), "ID")) {
    const std::string tid = uppercase_ascii(trim(id->text));
    if (!tid.empty()) {
      out.title_ids.push_back(tid);
    }
  }
  if (out.title_ids.empty()) {
    return false;
  }
  const std::vector<const XmlNode *> metas =
      children_named(nodes, root, "Metadata");
  for (const XmlNode *meta : metas) {
    const std::string_view title = node_value(nodes, *meta, "Title");
    if (!title.empty()) {
      out.game_title.assign(title);
      break;
    }
  }
  return true;
}

std::unique_ptr<ICheatParser> make_ps_game_patch_xml_parser() {
  return std::make_unique<PsGamePatchXmlParser>();
}

} // namespace onion::cheats
