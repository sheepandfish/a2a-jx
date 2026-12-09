#include "a2a/signing.hpp"

#include "json.hpp"

#include "a2a/errors.hpp"

#include <algorithm>
#include <charconv>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <sstream>
#include <string>
#include <vector>

namespace a2a {
namespace {

constexpr int kMaxDepth = 128;
constexpr std::int64_t kSafeIntMax = 9007199254740991LL;
constexpr std::int64_t kSafeIntMin = -9007199254740991LL;

std::u16string ToUtf16(const std::u32string& text) {
  std::u16string out;
  for (char32_t cp : text) {
    if (cp > 0x10FFFF) {
      throw CanonicalizationError("value contains text that is not valid Unicode");
    }
    if (cp >= 0x10000) {
      cp -= 0x10000;
      out.push_back(static_cast<char16_t>(0xD800 + (cp >> 10)));
      out.push_back(static_cast<char16_t>(0xDC00 + (cp & 0x3FF)));
    } else {
      out.push_back(static_cast<char16_t>(cp));
    }
  }
  return out;
}

bool KeyLess(const std::u32string& left, const std::u32string& right) {
  const std::u16string a = ToUtf16(left);
  const std::u16string b = ToUtf16(right);
  return std::lexicographical_compare(
      a.begin(), a.end(), b.begin(), b.end(),
      [](char16_t x, char16_t y) {
        return static_cast<std::uint16_t>(x) < static_cast<std::uint16_t>(y);
      });
}

void AppendUtf8(std::string& out, char32_t cp) {
  if ((cp >= 0xD800 && cp <= 0xDFFF) || cp > 0x10FFFF) {
    throw CanonicalizationError("value contains text that is not valid Unicode");
  }
  if (cp <= 0x7F) {
    out.push_back(static_cast<char>(cp));
  } else if (cp <= 0x7FF) {
    out.push_back(static_cast<char>(0xC0 | (cp >> 6)));
    out.push_back(static_cast<char>(0x80 | (cp & 0x3F)));
  } else if (cp <= 0xFFFF) {
    out.push_back(static_cast<char>(0xE0 | (cp >> 12)));
    out.push_back(static_cast<char>(0x80 | ((cp >> 6) & 0x3F)));
    out.push_back(static_cast<char>(0x80 | (cp & 0x3F)));
  } else {
    out.push_back(static_cast<char>(0xF0 | (cp >> 18)));
    out.push_back(static_cast<char>(0x80 | ((cp >> 12) & 0x3F)));
    out.push_back(static_cast<char>(0x80 | ((cp >> 6) & 0x3F)));
    out.push_back(static_cast<char>(0x80 | (cp & 0x3F)));
  }
}

void Quote(std::string& out, const std::u32string& text, bool invalid) {
  if (invalid) {
    throw CanonicalizationError("value contains text that is not valid Unicode");
  }
  out.push_back('"');
  for (char32_t cp : text) {
    switch (cp) {
      case '"':
        out += "\\\"";
        break;
      case '\\':
        out += "\\\\";
        break;
      case '\b':
        out += "\\b";
        break;
      case '\f':
        out += "\\f";
        break;
      case '\n':
        out += "\\n";
        break;
      case '\r':
        out += "\\r";
        break;
      case '\t':
        out += "\\t";
        break;
      default:
        if (cp < 0x20) {
          char buf[8];
          std::snprintf(buf, sizeof(buf), "\\u%04x", static_cast<unsigned>(cp));
          out += buf;
        } else {
          AppendUtf8(out, cp);
        }
        break;
    }
  }
  out.push_back('"');
}

std::string ShortestDouble(double value) {
  char buf[128];
  auto result = std::to_chars(buf, buf + sizeof(buf), value,
                              std::chars_format::general);
  if (result.ec != std::errc()) {
    throw CanonicalizationError("number has no canonical form");
  }
  return std::string(buf, result.ptr);
}

std::string FormatNumber(double value) {
  if (!std::isfinite(value)) {
    throw CanonicalizationError("value is not a JSON number");
  }
  if (value == 0) return "0";
  if (value < 0) return "-" + FormatNumber(-value);

  std::string stringified = ShortestDouble(value);
  std::string exponent_str;
  int exponent_value = 0;
  const auto exp_pos = stringified.find_first_of("eE");
  if (exp_pos != std::string::npos) {
    exponent_str = stringified.substr(exp_pos);
    if (!exponent_str.empty() && (exponent_str[0] == 'E')) exponent_str[0] = 'e';
    if (exponent_str.size() >= 3 && exponent_str[1] == '+' ) {
      // keep
    }
    // Drop a leading zero in a two-digit exponent (e+06 -> e+6, e-07 -> e-7).
    if (exponent_str.size() >= 4 && exponent_str[2] == '0') {
      exponent_str.erase(2, 1);
    }
    exponent_value = std::stoi(exponent_str.substr(1));
    stringified.resize(exp_pos);
  }

  std::string first = stringified;
  std::string dot;
  std::string last;
  const auto dot_pos = stringified.find('.');
  if (dot_pos != std::string::npos) {
    dot = ".";
    first = stringified.substr(0, dot_pos);
    last = stringified.substr(dot_pos + 1);
  }
  if (last == "0") {
    dot.clear();
    last.clear();
  }

  if (exponent_value > 0 && exponent_value < 21) {
    first += last;
    last.clear();
    dot.clear();
    exponent_str.clear();
    if (exponent_value >= static_cast<int>(first.size()) - 1) {
      first.append(static_cast<std::size_t>(exponent_value - static_cast<int>(first.size()) + 1), '0');
    }
  } else if (exponent_value < 0 && exponent_value > -7) {
    last = first + last;
    first = "0";
    dot = ".";
    exponent_str.clear();
    last.insert(0, static_cast<std::size_t>(-exponent_value - 1), '0');
  } else if (!exponent_str.empty()) {
    if (exponent_str.size() >= 2 && exponent_str[1] == '+') {
      // ECMAScript uses e+ for positive exponents. Keep it.
    }
  }

  return first + dot + last + exponent_str;
}

void Write(const json::Value& value, std::string& out, int depth) {
  if ((value.type == json::Value::Type::Array ||
       value.type == json::Value::Type::Object) &&
      depth > kMaxDepth) {
    throw CanonicalizationError("nesting exceeds the maximum depth of 128");
  }
  if (value.invalid_unicode) {
    throw CanonicalizationError("value contains text that is not valid Unicode");
  }
  switch (value.type) {
    case json::Value::Type::Null:
      out += "null";
      break;
    case json::Value::Type::Bool:
      out += value.b ? "true" : "false";
      break;
    case json::Value::Type::Number:
      if (value.is_int) {
        if (value.i < kSafeIntMin || value.i > kSafeIntMax) {
          throw CanonicalizationError(
              "integer is outside the range JSON numbers can represent exactly");
        }
        out += std::to_string(value.i);
      } else {
        out += FormatNumber(value.number);
      }
      break;
    case json::Value::Type::String:
      Quote(out, value.text, value.invalid_unicode);
      break;
    case json::Value::Type::Array:
      out.push_back('[');
      for (std::size_t i = 0; i < value.array.size(); ++i) {
        if (i) out.push_back(',');
        Write(value.array[i], out, depth + 1);
      }
      out.push_back(']');
      break;
    case json::Value::Type::Object: {
      std::vector<std::pair<std::u32string, const json::Value*>> items;
      items.reserve(value.object.size());
      for (const auto& entry : value.object) {
        items.emplace_back(entry.first, &entry.second);
      }
      std::sort(items.begin(), items.end(),
                [](const auto& a, const auto& b) { return KeyLess(a.first, b.first); });
      out.push_back('{');
      for (std::size_t i = 0; i < items.size(); ++i) {
        if (i) out.push_back(',');
        Quote(out, items[i].first, false);
        out.push_back(':');
        Write(*items[i].second, out, depth + 1);
      }
      out.push_back('}');
      break;
    }
  }
}

}  // namespace

std::string CanonicalizeJson(const std::string& json_text) {
  json::Value value = json::Parse(json_text);
  std::string out;
  Write(value, out, 1);
  return out;
}

}  // namespace a2a
