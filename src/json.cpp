#include "json.hpp"

#include <cmath>
#include <cstdio>
#include <sstream>
#include <stdexcept>

namespace a2a::json {
namespace {

constexpr int kMaxDepth = 128;

class Parser {
 public:
  explicit Parser(std::string_view in) : in_(in) {}

  Value ParseValue(int depth) {
    Skip();
    if (pos_ >= in_.size()) {
      throw ParseError("unexpected end of JSON");
    }
    const char c = in_[pos_];
    if (c == 'n') return Literal("null", Value{});
    if (c == 't') {
      Value v;
      v.type = Value::Type::Bool;
      v.b = true;
      return Literal("true", v);
    }
    if (c == 'f') {
      Value v;
      v.type = Value::Type::Bool;
      v.b = false;
      return Literal("false", v);
    }
    if (c == '"') return ParseString();
    if (c == '[') return ParseArray(depth);
    if (c == '{') return ParseObject(depth);
    if (c == '-' || (c >= '0' && c <= '9')) return ParseNumber();
    throw ParseError("invalid JSON value");
  }

  void Finish() {
    Skip();
    if (pos_ != in_.size()) throw ParseError("trailing data after JSON value");
  }

 private:
  Value Literal(const char* word, Value v) {
    const std::size_t n = std::char_traits<char>::length(word);
    if (in_.substr(pos_, n) != word) throw ParseError("invalid literal");
    pos_ += n;
    return v;
  }

  void Skip() {
    while (pos_ < in_.size() &&
           (in_[pos_] == ' ' || in_[pos_] == '\t' || in_[pos_] == '\n' ||
            in_[pos_] == '\r')) {
      ++pos_;
    }
  }

  Value ParseString() {
    ++pos_;
    Value v;
    v.type = Value::Type::String;
    while (pos_ < in_.size()) {
      unsigned char c = static_cast<unsigned char>(in_[pos_++]);
      if (c == '"') return v;
      if (c == '\\') {
        if (pos_ >= in_.size()) throw ParseError("bad escape");
        char e = in_[pos_++];
        if (e == '"' || e == '\\' || e == '/')
          v.text.push_back(static_cast<char32_t>(e));
        else if (e == 'b')
          v.text.push_back(0x08);
        else if (e == 'f')
          v.text.push_back(0x0c);
        else if (e == 'n')
          v.text.push_back('\n');
        else if (e == 'r')
          v.text.push_back('\r');
        else if (e == 't')
          v.text.push_back('\t');
        else if (e == 'u')
          AppendUnicode(v);
        else
          throw ParseError("bad escape");
      } else if (c < 0x20) {
        throw ParseError("raw control character in string");
      } else {
        --pos_;
        v.text.push_back(DecodeUtf8());
      }
    }
    throw ParseError("unterminated string");
  }

  void AppendUnicode(Value& v) {
    char32_t unit = ReadHex4();
    if (unit >= 0xD800 && unit <= 0xDBFF && pos_ + 1 < in_.size() &&
        in_[pos_] == '\\' && in_[pos_ + 1] == 'u') {
      const std::size_t saved = pos_;
      pos_ += 2;
      char32_t low = ReadHex4();
      if (low >= 0xDC00 && low <= 0xDFFF) {
        char32_t cp = 0x10000 + ((unit - 0xD800) << 10) + (low - 0xDC00);
        v.text.push_back(cp);
        return;
      }
      pos_ = saved;
    }
    if (unit >= 0xD800 && unit <= 0xDFFF) v.invalid_unicode = true;
    v.text.push_back(unit);
  }

  char32_t ReadHex4() {
    if (pos_ + 4 > in_.size()) throw ParseError("short unicode escape");
    char32_t value = 0;
    for (int i = 0; i < 4; ++i) {
      char c = in_[pos_++];
      value <<= 4;
      if (c >= '0' && c <= '9')
        value += static_cast<char32_t>(c - '0');
      else if (c >= 'a' && c <= 'f')
        value += static_cast<char32_t>(c - 'a' + 10);
      else if (c >= 'A' && c <= 'F')
        value += static_cast<char32_t>(c - 'A' + 10);
      else
        throw ParseError("bad unicode escape");
    }
    return value;
  }

  char32_t DecodeUtf8() {
    if (pos_ >= in_.size()) throw ParseError("bad utf-8");
    unsigned char c = static_cast<unsigned char>(in_[pos_++]);
    int need = 0;
    char32_t cp = 0;
    if (c < 0x80) return c;
    if ((c & 0xE0) == 0xC0) {
      need = 1;
      cp = c & 0x1F;
    } else if ((c & 0xF0) == 0xE0) {
      need = 2;
      cp = c & 0x0F;
    } else if ((c & 0xF8) == 0xF0) {
      need = 3;
      cp = c & 0x07;
    } else {
      throw ParseError("bad utf-8");
    }
    for (int i = 0; i < need; ++i) {
      if (pos_ >= in_.size()) throw ParseError("bad utf-8");
      unsigned char n = static_cast<unsigned char>(in_[pos_++]);
      if ((n & 0xC0) != 0x80) throw ParseError("bad utf-8");
      cp = (cp << 6) | (n & 0x3F);
    }
    return cp;
  }

  Value ParseNumber() {
    const std::size_t start = pos_;
    if (in_[pos_] == '-') ++pos_;
    if (pos_ >= in_.size() || in_[pos_] < '0' || in_[pos_] > '9')
      throw ParseError("bad number");
    if (in_[pos_] == '0') {
      ++pos_;
    } else {
      while (pos_ < in_.size() && in_[pos_] >= '0' && in_[pos_] <= '9') ++pos_;
    }
    bool is_int = true;
    if (pos_ < in_.size() && in_[pos_] == '.') {
      is_int = false;
      ++pos_;
      if (pos_ >= in_.size() || in_[pos_] < '0' || in_[pos_] > '9')
        throw ParseError("bad number");
      while (pos_ < in_.size() && in_[pos_] >= '0' && in_[pos_] <= '9') ++pos_;
    }
    if (pos_ < in_.size() && (in_[pos_] == 'e' || in_[pos_] == 'E')) {
      is_int = false;
      ++pos_;
      if (pos_ < in_.size() && (in_[pos_] == '+' || in_[pos_] == '-')) ++pos_;
      if (pos_ >= in_.size() || in_[pos_] < '0' || in_[pos_] > '9')
        throw ParseError("bad number");
      while (pos_ < in_.size() && in_[pos_] >= '0' && in_[pos_] <= '9') ++pos_;
    }
    const std::string token(in_.substr(start, pos_ - start));
    Value v;
    v.type = Value::Type::Number;
    if (is_int) {
      try {
        std::size_t used = 0;
        long long parsed = std::stoll(token, &used, 10);
        if (used == token.size()) {
          v.is_int = true;
          v.i = static_cast<std::int64_t>(parsed);
          v.number = static_cast<double>(v.i);
          return v;
        }
      } catch (const std::exception&) {
      }
    }
    v.is_int = false;
    v.number = std::stod(token);
    if (!std::isfinite(v.number)) throw ParseError("non-finite number");
    return v;
  }

  Value ParseArray(int depth) {
    if (depth > kMaxDepth) throw ParseError("JSON nesting is too deep");
    ++pos_;
    Value v;
    v.type = Value::Type::Array;
    Skip();
    if (pos_ < in_.size() && in_[pos_] == ']') {
      ++pos_;
      return v;
    }
    while (true) {
      v.array.push_back(ParseValue(depth + 1));
      Skip();
      if (pos_ >= in_.size()) throw ParseError("unterminated array");
      if (in_[pos_] == ',') {
        ++pos_;
        continue;
      }
      if (in_[pos_] == ']') {
        ++pos_;
        return v;
      }
      throw ParseError("expected comma or end of array");
    }
  }

  Value ParseObject(int depth) {
    if (depth > kMaxDepth) throw ParseError("JSON nesting is too deep");
    ++pos_;
    Value v;
    v.type = Value::Type::Object;
    Skip();
    if (pos_ < in_.size() && in_[pos_] == '}') {
      ++pos_;
      return v;
    }
    while (true) {
      Skip();
      if (pos_ >= in_.size() || in_[pos_] != '"')
        throw ParseError("expected object key");
      Value key = ParseString();
      Skip();
      if (pos_ >= in_.size() || in_[pos_] != ':')
        throw ParseError("expected colon");
      ++pos_;
      v.object.emplace_back(key.text, ParseValue(depth + 1));
      if (key.invalid_unicode) v.object.back().second.invalid_unicode = true;
      // Keep the invalid bit on the key by stashing it in a parallel way:
      // store it on the value's sibling via a dummy. The key itself is
      // u32string. Attach invalid by encoding a marker on the first... 
      // Handled below by wrapping. See ParseObject note in the value.
      if (key.invalid_unicode) {
        v.invalid_unicode = true;
      }
      Skip();
      if (pos_ >= in_.size()) throw ParseError("unterminated object");
      if (in_[pos_] == ',') {
        ++pos_;
        continue;
      }
      if (in_[pos_] == '}') {
        ++pos_;
        return v;
      }
      throw ParseError("expected comma or end of object");
    }
  }

  std::string_view in_;
  std::size_t pos_ = 0;
};

void AppendUtf8(std::string& out, char32_t cp) {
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

void Escape(std::string& out, const std::u32string& text) {
  out.push_back('"');
  for (char32_t cp : text) {
    if (cp == '"' || cp == '\\') {
      out.push_back('\\');
      out.push_back(static_cast<char>(cp));
    } else if (cp == '\b') {
      out += "\\b";
    } else if (cp == '\f') {
      out += "\\f";
    } else if (cp == '\n') {
      out += "\\n";
    } else if (cp == '\r') {
      out += "\\r";
    } else if (cp == '\t') {
      out += "\\t";
    } else if (cp < 0x20) {
      char buf[8];
      std::snprintf(buf, sizeof(buf), "\\u%04x", static_cast<unsigned>(cp));
      out += buf;
    } else {
      AppendUtf8(out, cp);
    }
  }
  out.push_back('"');
}

void Write(std::string& out, const Value& value) {
  switch (value.type) {
    case Value::Type::Null:
      out += "null";
      break;
    case Value::Type::Bool:
      out += value.b ? "true" : "false";
      break;
    case Value::Type::Number:
      if (value.is_int) {
        out += std::to_string(value.i);
      } else {
        std::ostringstream stream;
        stream.setf(std::ios::fmtflags(0), std::ios::floatfield);
        stream.precision(17);
        stream << value.number;
        out += stream.str();
      }
      break;
    case Value::Type::String:
      Escape(out, value.text);
      break;
    case Value::Type::Array: {
      out.push_back('[');
      for (std::size_t i = 0; i < value.array.size(); ++i) {
        if (i) out.push_back(',');
        Write(out, value.array[i]);
      }
      out.push_back(']');
      break;
    }
    case Value::Type::Object: {
      out.push_back('{');
      for (std::size_t i = 0; i < value.object.size(); ++i) {
        if (i) out.push_back(',');
        Escape(out, value.object[i].first);
        out.push_back(':');
        Write(out, value.object[i].second);
      }
      out.push_back('}');
      break;
    }
  }
}

}  // namespace

const Value* Value::Find(const std::u32string& key) const {
  for (const auto& entry : object) {
    if (entry.first == key) return &entry.second;
  }
  return nullptr;
}

Value* Value::Find(const std::u32string& key) {
  for (auto& entry : object) {
    if (entry.first == key) return &entry.second;
  }
  return nullptr;
}

void Value::Set(const std::u32string& key, Value value) {
  if (Value* existing = Find(key)) {
    *existing = std::move(value);
    return;
  }
  object.emplace_back(key, std::move(value));
}

void Value::Erase(const std::u32string& key) {
  for (auto it = object.begin(); it != object.end(); ++it) {
    if (it->first == key) {
      object.erase(it);
      return;
    }
  }
}

Value Parse(std::string_view input) {
  Parser parser(input);
  Value value = parser.ParseValue(1);
  parser.Finish();
  return value;
}

std::string Stringify(const Value& value) {
  std::string out;
  Write(out, value);
  return out;
}

std::u32string Utf8ToU32(std::string_view utf8) {
  std::u32string out;
  std::string_view in = utf8;
  std::size_t pos = 0;
  auto next = [&]() -> unsigned char {
    if (pos >= in.size()) throw ParseError("bad utf-8");
    return static_cast<unsigned char>(in[pos++]);
  };
  while (pos < in.size()) {
    unsigned char c = next();
    if (c < 0x80) {
      out.push_back(c);
      continue;
    }
    int need = 0;
    char32_t cp = 0;
    if ((c & 0xE0) == 0xC0) {
      need = 1;
      cp = c & 0x1F;
    } else if ((c & 0xF0) == 0xE0) {
      need = 2;
      cp = c & 0x0F;
    } else if ((c & 0xF8) == 0xF0) {
      need = 3;
      cp = c & 0x07;
    } else {
      throw ParseError("bad utf-8");
    }
    for (int i = 0; i < need; ++i) {
      unsigned char n = next();
      if ((n & 0xC0) != 0x80) throw ParseError("bad utf-8");
      cp = (cp << 6) | (n & 0x3F);
    }
    out.push_back(cp);
  }
  return out;
}

std::string U32ToUtf8(const std::u32string& text) {
  std::string out;
  for (char32_t cp : text) AppendUtf8(out, cp);
  return out;
}

std::string KeyUtf8(const std::u32string& text) { return U32ToUtf8(text); }

std::optional<Value> CleanEmpty(const Value& value, int depth) {
  if ((value.type == Value::Type::Array || value.type == Value::Type::Object) &&
      depth > kMaxDepth) {
    throw ParseError("JSON nesting is too deep");
  }
  if (value.type == Value::Type::Object) {
    Value cleaned;
    cleaned.type = Value::Type::Object;
    for (const auto& entry : value.object) {
      if (auto child = CleanEmpty(entry.second, depth + 1)) {
        cleaned.object.emplace_back(entry.first, std::move(*child));
      }
    }
    if (cleaned.object.empty()) return std::nullopt;
    return cleaned;
  }
  if (value.type == Value::Type::Array) {
    Value cleaned;
    cleaned.type = Value::Type::Array;
    for (const auto& child : value.array) {
      if (auto kept = CleanEmpty(child, depth + 1)) {
        cleaned.array.push_back(std::move(*kept));
      }
    }
    if (cleaned.array.empty()) return std::nullopt;
    return cleaned;
  }
  if (value.type == Value::Type::String && value.text.empty()) {
    return std::nullopt;
  }
  return value;
}

}  // namespace a2a::json
