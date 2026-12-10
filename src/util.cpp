#include "util.hpp"

#include <google/protobuf/timestamp.pb.h>

#include <random>
#include <sstream>

namespace a2a {
namespace {

std::string HexByte(unsigned value) {
  static const char* kDigits = "0123456789abcdef";
  std::string out(2, '0');
  out[0] = kDigits[(value >> 4) & 0xF];
  out[1] = kDigits[value & 0xF];
  return out;
}

}  // namespace

std::string NewUuid() {
  thread_local std::mt19937_64 rng{std::random_device{}()};
  std::uniform_int_distribution<int> dist(0, 255);
  unsigned bytes[16];
  for (unsigned& byte : bytes) byte = static_cast<unsigned>(dist(rng));
  bytes[6] = (bytes[6] & 0x0F) | 0x40;
  bytes[8] = (bytes[8] & 0x3F) | 0x80;
  std::string out;
  for (int i = 0; i < 16; ++i) {
    if (i == 4 || i == 6 || i == 8 || i == 10) out.push_back('-');
    out += HexByte(bytes[i]);
  }
  return out;
}

std::string ToJson(const google::protobuf::Message& message) {
  std::string out;
  google::protobuf::util::JsonPrintOptions options;
  options.preserve_proto_field_names = false;
  options.always_print_fields_with_no_presence = false;
  auto status = google::protobuf::util::MessageToJsonString(message, &out, options);
  if (!status.ok()) {
    throw InternalError(std::string("failed to encode protobuf JSON: ") +
                        std::string(status.message()));
  }
  return out;
}

void FromJson(std::string_view json, google::protobuf::Message* message) {
  google::protobuf::util::JsonParseOptions options;
  options.ignore_unknown_fields = true;
  auto status = google::protobuf::util::JsonStringToMessage(std::string(json), message, options);
  if (!status.ok()) {
    throw InvalidParamsError(std::string("failed to parse protobuf JSON: ") +
                             std::string(status.message()));
  }
}

HttpUrl ParseHttpUrl(const std::string& url) {
  HttpUrl parsed;
  std::string rest = url;
  const auto scheme = rest.find("://");
  if (scheme != std::string::npos) {
    parsed.scheme = rest.substr(0, scheme);
    rest = rest.substr(scheme + 3);
  }
  const auto slash = rest.find('/');
  std::string hostport = slash == std::string::npos ? rest : rest.substr(0, slash);
  parsed.path = slash == std::string::npos ? "/" : rest.substr(slash);
  if (parsed.path.empty()) parsed.path = "/";
  const auto colon = hostport.rfind(':');
  if (colon != std::string::npos && hostport.find(']') == std::string::npos) {
    parsed.host = hostport.substr(0, colon);
    parsed.port = std::stoi(hostport.substr(colon + 1));
  } else {
    parsed.host = hostport;
    parsed.port = parsed.scheme == "https" ? 443 : 80;
  }
  if (parsed.scheme.empty()) parsed.scheme = "http";
  return parsed;
}

std::string JoinUrl(const std::string& base, const std::string& path) {
  if (path.empty()) return base;
  if (base.empty()) return path;
  if (base.back() == '/' && path.front() == '/') return base + path.substr(1);
  if (base.back() != '/' && path.front() != '/') return base + "/" + path;
  return base + path;
}

int GrpcCode(const A2AError& error) {
  const std::string& name = error.grpc_status();
  if (name == "NOT_FOUND") return 5;
  if (name == "INVALID_ARGUMENT") return 3;
  if (name == "FAILED_PRECONDITION") return 9;
  if (name == "INTERNAL") return 13;
  return 13;
}

std::string RestErrorJson(const A2AError& error) {
  std::ostringstream out;
  out << "{\"code\":" << GrpcCode(error) << ",\"message\":";
  out << "\"";
  for (char c : std::string(error.what())) {
    if (c == '"' || c == '\\') out << '\\';
    out << c;
  }
  out << "\",\"details\":[{\"@type\":\"type.googleapis.com/google.rpc.ErrorInfo\","
      << "\"reason\":\"" << error.reason()
      << "\",\"domain\":\"a2a-protocol.org\",\"metadata\":{}}]}";
  return out.str();
}

std::string JsonRpcError(const std::string& id_json, const A2AError& error) {
  std::ostringstream out;
  out << "{\"jsonrpc\":\"2.0\",\"id\":" << (id_json.empty() ? "null" : id_json)
      << ",\"error\":{\"code\":" << error.jsonrpc_code() << ",\"message\":\"";
  for (char c : std::string(error.what())) {
    if (c == '"' || c == '\\') out << '\\';
    out << c;
  }
  out << "\",\"data\":{\"reason\":\"" << error.reason() << "\"}}}";
  return out.str();
}

void ApplyHistoryLength(lf::a2a::v1::Task* task, int history_length, bool set) {
  if (!set || task == nullptr) return;
  if (history_length <= 0) {
    task->clear_history();
    return;
  }
  const int size = task->history_size();
  if (size <= history_length) return;
  google::protobuf::RepeatedPtrField<lf::a2a::v1::Message> kept;
  for (int i = size - history_length; i < size; ++i) {
    *kept.Add() = task->history(i);
  }
  task->mutable_history()->Swap(&kept);
}

std::string MajorMinor(const std::string& version) {
  if (version.empty()) return {};
  const auto first = version.find('.');
  if (first == std::string::npos) return version;
  const auto second = version.find('.', first + 1);
  if (second == std::string::npos) return version;
  return version.substr(0, second);
}

namespace {

// Leading integer of a dotted version string; -1 when not parseable.
int MajorOf(const std::string& version) {
  const std::string head = version.substr(0, version.find('.'));
  if (head.empty()) return -1;
  for (char ch : head) {
    if (ch < '0' || ch > '9') return -1;
  }
  try {
    return std::stoi(head);
  } catch (const std::exception&) {
    return -1;
  }
}

}  // namespace

bool VersionCompatible(const std::string& actual, const std::string& expected) {
  if (actual == expected) return true;
  const int actual_major = MajorOf(actual);
  const int expected_major = MajorOf(expected);
  return actual_major >= 0 && actual_major == expected_major;
}

}  // namespace a2a
