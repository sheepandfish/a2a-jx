// Unit tests for the internal JSON value library (src/json.{hpp,cpp}) that
// backs the compat layer and JCS canonicalization.
#include "json.hpp"

#include "test_framework.hpp"

namespace json = a2a::json;
using a2atest::Expect;
using a2atest::ExpectThrows;

namespace {

void TestParseStringify() {
  const json::Value doc = json::Parse(R"({"a":1,"b":[true,null,2.5],"c":{"d":"x"}})");
  Expect(doc.type == json::Value::Type::Object, "doc is object");
  const json::Value* a = doc.Find(json::JsonKey("a"));
  Expect(a && a->is_int && a->i == 1, "integer member");
  const json::Value* b = doc.Find(json::JsonKey("b"));
  Expect(b && b->type == json::Value::Type::Array && b->array.size() == 3, "array member");
  Expect(b->array[0].type == json::Value::Type::Bool && b->array[0].b, "bool element");
  Expect(b->array[1].type == json::Value::Type::Null, "null element");
  Expect(b->array[2].type == json::Value::Type::Number && !b->array[2].is_int &&
             b->array[2].number == 2.5,
         "double element");
  Expect(json::JsonText(*doc.Find(json::JsonKey("c"))->Find(json::JsonKey("d"))) == "x",
         "nested string");
  Expect(doc.Find(json::JsonKey("missing")) == nullptr, "Find missing returns nullptr");

  // Stringify round-trips through Parse preserving structure.
  const json::Value again = json::Parse(json::Stringify(doc));
  Expect(json::JsonText(*again.Find(json::JsonKey("c"))->Find(json::JsonKey("d"))) == "x",
         "stringify/parse round trip");
}

void TestValueOps() {
  json::Value value;
  value.type = json::Value::Type::Object;
  value.Set(json::JsonKey("k"), json::JsonString("v"));
  Expect(json::JsonText(*value.Find(json::JsonKey("k"))) == "v", "Set then Find");
  value.Set(json::JsonKey("k"), json::JsonString("v2"));
  Expect(json::JsonText(*value.Find(json::JsonKey("k"))) == "v2", "Set overwrites");
  Expect(value.object.size() == 1, "Set keeps one entry");
  value.Erase(json::JsonKey("k"));
  Expect(value.Find(json::JsonKey("k")) == nullptr, "Erase removes");
  value.Erase(json::JsonKey("k"));
  Expect(value.object.empty(), "Erase missing is a no-op");

  // Object key order is insertion order (canonicalization re-sorts later).
  json::Value ordered;
  ordered.type = json::Value::Type::Object;
  ordered.Set(json::JsonKey("z"), json::JsonString("1"));
  ordered.Set(json::JsonKey("a"), json::JsonString("2"));
  Expect(json::Stringify(ordered) == R"({"z":"1","a":"2"})", "insertion order kept");
}

void TestNumbersAndStrings() {
  const json::Value ints = json::Parse("[0, -3, 9007199254740993]");
  Expect(ints.array[0].is_int && ints.array[0].i == 0, "zero is int");
  Expect(ints.array[1].is_int && ints.array[1].i == -3, "negative int");
  Expect(ints.array[2].is_int && ints.array[2].i == 9007199254740993LL, "large int stays exact");

  const json::Value strings = json::Parse(R"(["a\nb", "é", "\uD83D\uDE00"])");
  Expect(json::JsonText(strings.array[0]) == "a\nb", "escape sequences decode");
  Expect(json::JsonText(strings.array[1]) == "é", "utf-8 passthrough");
  Expect(json::JsonText(strings.array[2]) == "\xF0\x9F\x98\x80", "surrogate pair combines");

  // Stringify escapes control characters and non-ASCII as UTF-8.
  const std::string out = json::Stringify(strings.array[0]);
  Expect(out == "\"a\\nb\"", "stringify re-escapes control chars");
}

void TestParseErrors() {
  ExpectThrows<json::ParseError>([] { json::Parse("{"); }, "truncated input rejected");
  ExpectThrows<json::ParseError>([] { json::Parse("[1,]"); }, "trailing comma rejected");
  ExpectThrows<json::ParseError>([] { json::Parse("nul"); }, "bad literal rejected");
  ExpectThrows<json::ParseError>([] { json::Parse(""); }, "empty input rejected");
}

void TestCleanEmpty() {
  const json::Value doc = json::Parse(
      R"({"keep":0,"keepBool":false,"dropStr":"","dropArr":[],"dropObj":{},)"
      R"("nested":{"drop":"","keep":"x"}})");
  auto cleaned = json::CleanEmpty(doc);
  Expect(cleaned.has_value(), "document survives cleaning");
  const json::Value& out = *cleaned;
  Expect(out.Find(json::JsonKey("keep")) != nullptr, "zero is not empty");
  Expect(out.Find(json::JsonKey("keepBool")) != nullptr, "false is not empty");
  Expect(out.Find(json::JsonKey("dropStr")) == nullptr, "empty string dropped");
  Expect(out.Find(json::JsonKey("dropArr")) == nullptr, "empty array dropped");
  Expect(out.Find(json::JsonKey("dropObj")) == nullptr, "empty object dropped");
  const json::Value* nested = out.Find(json::JsonKey("nested"));
  Expect(nested && nested->Find(json::JsonKey("keep")) != nullptr &&
             nested->Find(json::JsonKey("drop")) == nullptr,
         "cleaning recurses");

  // A top-level empty object cleans away entirely.
  Expect(!json::CleanEmpty(json::Parse("{}")).has_value(), "empty doc removed");
  Expect(!json::CleanEmpty(json::Parse("\"\"")).has_value(), "empty string removed");
}

}  // namespace

void TestJson() {
  TestParseStringify();
  TestValueOps();
  TestNumbersAndStrings();
  TestParseErrors();
  TestCleanEmpty();
}
