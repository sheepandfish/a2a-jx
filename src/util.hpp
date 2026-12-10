#pragma once

#include "a2a/errors.hpp"

#include "a2a.pb.h"

#include <google/protobuf/util/json_util.h>

#include <cstdint>
#include <string>
#include <string_view>

namespace a2a {

inline bool IsTerminal(lf::a2a::v1::TaskState state) {
  return state == lf::a2a::v1::TASK_STATE_COMPLETED ||
         state == lf::a2a::v1::TASK_STATE_CANCELED ||
         state == lf::a2a::v1::TASK_STATE_FAILED ||
         state == lf::a2a::v1::TASK_STATE_REJECTED;
}

inline bool IsInterrupted(lf::a2a::v1::TaskState state) {
  return state == lf::a2a::v1::TASK_STATE_INPUT_REQUIRED ||
         state == lf::a2a::v1::TASK_STATE_AUTH_REQUIRED;
}

std::string NewUuid();

std::string ToJson(const google::protobuf::Message& message);
void FromJson(std::string_view json, google::protobuf::Message* message);

struct HttpUrl {
  std::string scheme;
  std::string host;
  int port = 0;
  std::string path;
};

HttpUrl ParseHttpUrl(const std::string& url);
std::string JoinUrl(const std::string& base, const std::string& path);

int GrpcCode(const A2AError& error);
std::string RestErrorJson(const A2AError& error);
std::string JsonRpcError(const std::string& id_json, const A2AError& error);

void ApplyHistoryLength(lf::a2a::v1::Task* task, int history_length, bool set);
std::string MajorMinor(const std::string& version);

// Mirrors a2a-python utils/version_validator.py: an actual version is
// compatible when it matches exactly or shares the expected major version.
// Patch and minor differences are ignored ("1.1.0" matches "1.0").
bool VersionCompatible(const std::string& actual, const std::string& expected);

}  // namespace a2a
