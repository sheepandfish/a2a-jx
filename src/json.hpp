#pragma once

#include <cstdint>
#include <optional>
#include <stdexcept>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace a2a::json {

struct ParseError : std::runtime_error {
  using std::runtime_error::runtime_error;
};

// A JSON value. Strings keep Unicode code points so unpaired surrogates can
// be rejected later by the canonicalizer instead of at parse time.
struct Value {
  enum class Type { Null, Bool, Number, String, Array, Object };
  Type type = Type::Null;
  bool b = false;
  double number = 0;
  bool is_int = false;
  std::int64_t i = 0;
  std::u32string text;
  bool invalid_unicode = false;
  std::vector<Value> array;
  std::vector<std::pair<std::u32string, Value>> object;

  const Value* Find(const std::u32string& key) const;
  Value* Find(const std::u32string& key);
  void Set(const std::u32string& key, Value value);
  void Erase(const std::u32string& key);
};

Value Parse(std::string_view input);
std::string Stringify(const Value& value);
std::u32string Utf8ToU32(std::string_view utf8);
std::string U32ToUtf8(const std::u32string& text);
std::string KeyUtf8(const std::u32string& text);

inline Value JsonString(std::string_view text) {
  Value value;
  value.type = Value::Type::String;
  value.text = Utf8ToU32(text);
  return value;
}

inline std::u32string JsonKey(std::string_view text) { return Utf8ToU32(text); }

inline std::string JsonText(const Value& value) {
  if (value.type != Value::Type::String) return {};
  return U32ToUtf8(value.text);
}

// Drops empty strings, arrays, and objects. nullopt means "remove this value".
std::optional<Value> CleanEmpty(const Value& value, int depth = 1);

}  // namespace a2a::json
