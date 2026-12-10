// Unit tests for the internal helpers in src/util.{hpp,cpp}, mirroring
// a2a-python tests/utils (version validation, history length, error shapes).
#include "util.hpp"

#include "test_framework.hpp"

namespace {

using a2atest::Expect;
using a2atest::ExpectThrows;

void TestMajorMinor() {
  Expect(a2a::MajorMinor("1.0.1") == "1.0", "MajorMinor cuts the patch");
  Expect(a2a::MajorMinor("1.0.0") == "1.0", "MajorMinor 1.0.0");
  Expect(a2a::MajorMinor("1.0") == "1.0", "MajorMinor keeps major.minor");
  Expect(a2a::MajorMinor("1") == "1", "MajorMinor of bare major");
  Expect(a2a::MajorMinor("0.3") == "0.3", "MajorMinor 0.3");
  Expect(a2a::MajorMinor("").empty(), "MajorMinor of empty");
}

// Mirrors tests/utils/test_version_validation.py: compatibility is exact
// match or same major; patch and minor never matter.
void TestVersionCompatible() {
  Expect(a2a::VersionCompatible("1.0", "1.0"), "1.0 matches 1.0");
  Expect(a2a::VersionCompatible("1.0.1", "1.0"), "1.0.1 matches 1.0");
  Expect(a2a::VersionCompatible("1.0.0", "1.0"), "1.0.0 matches 1.0");
  Expect(a2a::VersionCompatible("1.1.0", "1.0"), "1.1.0 matches 1.0 (major only)");
  Expect(!a2a::VersionCompatible("2.0.0", "1.0"), "2.0.0 does not match 1.0");
  Expect(a2a::VersionCompatible("1.0", "1.0.2"), "1.0 matches handler expecting 1.0.2");
  Expect(a2a::VersionCompatible("1.0.5", "1.0.2"), "1.0.5 matches handler expecting 1.0.2");
  Expect(a2a::VersionCompatible("0.3", "0.3"), "0.3 matches 0.3");
  Expect(!a2a::VersionCompatible("1.0", "0.3"), "1.0 does not match 0.3");
  Expect(!a2a::VersionCompatible("0.3", "1.0"), "0.3 does not match 1.0");
  Expect(!a2a::VersionCompatible("garbage", "1.0"), "unparseable version rejected");
  Expect(!a2a::VersionCompatible("", "1.0"), "empty version rejected");
}

void TestJoinUrl() {
  Expect(a2a::JoinUrl("http://a/", "/b") == "http://a/b", "join both slashes");
  Expect(a2a::JoinUrl("http://a", "b") == "http://a/b", "join no slashes");
  Expect(a2a::JoinUrl("http://a/", "b") == "http://a/b", "join base slash");
  Expect(a2a::JoinUrl("http://a", "/b") == "http://a/b", "join path slash");
  Expect(a2a::JoinUrl("", "/b") == "/b", "join empty base");
  Expect(a2a::JoinUrl("http://a", "") == "http://a", "join empty path");
}

void TestParseHttpUrl() {
  const auto full = a2a::ParseHttpUrl("https://example.com:8443/a2a/v1");
  Expect(full.scheme == "https" && full.host == "example.com" && full.port == 8443 &&
             full.path == "/a2a/v1",
         "parse full url");
  const auto plain = a2a::ParseHttpUrl("http://example.com");
  Expect(plain.scheme == "http" && plain.port == 80 && plain.path == "/", "default http port/path");
  const auto tls = a2a::ParseHttpUrl("https://example.com/x");
  Expect(tls.port == 443, "default https port");
  const auto bare = a2a::ParseHttpUrl("127.0.0.1:9001");
  Expect(bare.scheme == "http" && bare.host == "127.0.0.1" && bare.port == 9001 &&
             bare.path == "/",
         "scheme-less host:port");
  const auto grpc = a2a::ParseHttpUrl("127.0.0.1:0");
  Expect(grpc.host == "127.0.0.1" && grpc.port == 0, "port zero parses");
}

void TestNewUuid() {
  const std::string id = a2a::NewUuid();
  Expect(id.size() == 36, "uuid length");
  Expect(id[8] == '-' && id[13] == '-' && id[18] == '-' && id[23] == '-', "uuid dashes");
  Expect(id[14] == '4', "uuid version nibble");
  Expect(id[19] == '8' || id[19] == '9' || id[19] == 'a' || id[19] == 'b', "uuid variant");
  Expect(a2a::NewUuid() != a2a::NewUuid(), "uuids are unique");
}

void TestApplyHistoryLength() {
  lf::a2a::v1::Task task;
  for (int i = 0; i < 4; ++i) {
    task.add_history()->set_message_id("m" + std::to_string(i));
  }
  lf::a2a::v1::Task unset = task;
  a2a::ApplyHistoryLength(&unset, 1, false);
  Expect(unset.history_size() == 4, "unset flag leaves history alone");
  lf::a2a::v1::Task zero = task;
  a2a::ApplyHistoryLength(&zero, 0, true);
  Expect(zero.history_size() == 0, "history_length 0 clears history");
  lf::a2a::v1::Task two = task;
  a2a::ApplyHistoryLength(&two, 2, true);
  Expect(two.history_size() == 2, "history_length 2 keeps two");
  Expect(two.history(0).message_id() == "m2" && two.history(1).message_id() == "m3",
         "history_length keeps the most recent messages");
  lf::a2a::v1::Task plenty = task;
  a2a::ApplyHistoryLength(&plenty, 10, true);
  Expect(plenty.history_size() == 4, "history_length above size is a no-op");
  a2a::ApplyHistoryLength(nullptr, 1, true);
}

void TestErrorShapes() {
  const a2a::TaskNotFoundError not_found("Task t1 not found");
  Expect(a2a::GrpcCode(not_found) == 5, "grpc code NOT_FOUND is 5");
  Expect(a2a::GrpcCode(a2a::InvalidParamsError()) == 3, "grpc code INVALID_ARGUMENT is 3");
  Expect(a2a::GrpcCode(a2a::TaskNotCancelableError()) == 9, "grpc code FAILED_PRECONDITION is 9");
  Expect(a2a::GrpcCode(a2a::InternalError()) == 13, "grpc code INTERNAL is 13");

  // REST errors use the google.rpc.Status shape the spec defines.
  const std::string rest = a2a::RestErrorJson(not_found);
  Expect(rest.find("\"code\":5") != std::string::npos, "rest body carries grpc code");
  Expect(rest.find("\"reason\":\"TASK_NOT_FOUND\"") != std::string::npos, "rest body carries reason");
  Expect(rest.find("type.googleapis.com/google.rpc.ErrorInfo") != std::string::npos,
         "rest body carries ErrorInfo type");
  Expect(rest.find("\"domain\":\"a2a-protocol.org\"") != std::string::npos, "rest body carries domain");
  Expect(rest.find("Task t1 not found") != std::string::npos, "rest body carries message");

  // JSON-RPC errors use the jsonrpc 2.0 error object with an A2A data.reason.
  const std::string rpc = a2a::JsonRpcError("\"42\"", not_found);
  Expect(rpc.find("\"jsonrpc\":\"2.0\"") != std::string::npos, "jsonrpc marker");
  Expect(rpc.find("\"id\":\"42\"") != std::string::npos, "id echoed");
  Expect(rpc.find("\"code\":-32001") != std::string::npos, "jsonrpc code");
  Expect(rpc.find("\"data\":{\"reason\":\"TASK_NOT_FOUND\"}") != std::string::npos,
         "jsonrpc data.reason");
  const std::string null_id = a2a::JsonRpcError("", not_found);
  Expect(null_id.find("\"id\":null") != std::string::npos, "missing id becomes null");
}

}  // namespace

void TestUtil() {
  TestMajorMinor();
  TestVersionCompatible();
  TestJoinUrl();
  TestParseHttpUrl();
  TestNewUuid();
  TestApplyHistoryLength();
  TestErrorShapes();
}
