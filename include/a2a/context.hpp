#pragma once

#include <map>
#include <string>

namespace a2a {

// Per-call information. An empty user_name matches the Python SDK's
// unauthenticated user and is the task-store owner key.
struct ServerCallContext {
  std::string user_name;
  std::string tenant;
  std::map<std::string, std::string> headers;
  std::map<std::string, std::string> state;
};

struct ClientCallContext {
  std::map<std::string, std::string> state;
  double timeout_seconds = 0;
};

}  // namespace a2a
