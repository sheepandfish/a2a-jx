#pragma once

#include "a2a/agent_executor.hpp"
#include "a2a/export.hpp"
#include "a2a/task_store.hpp"

#include "a2a.pb.h"

#include <memory>
#include <string>

namespace a2a {

class Plugin;

struct ServerConfig {
  std::string http_host = "0.0.0.0";
  int http_port = 41241;
  std::string grpc_host = "0.0.0.0";
  int grpc_port = 50051;
  bool enable_http = true;
  bool enable_grpc = true;
  // Accept v0.3 JSON-RPC method names and /v1 REST paths on the HTTP server.
  bool enable_v03 = true;
  std::string jsonrpc_path = "/";
  std::string rest_prefix;
  lf::a2a::v1::AgentCard agent_card;
  lf::a2a::v1::AgentCard extended_agent_card;
  bool has_extended_agent_card = false;
  std::shared_ptr<AgentExecutor> executor;
  // Null selects an in-memory store.
  std::shared_ptr<TaskStore> task_store;
  std::shared_ptr<Plugin> plugin;
};

class A2A_API Server {
 public:
  explicit Server(ServerConfig config);
  ~Server();

  Server(const Server&) = delete;
  Server& operator=(const Server&) = delete;

  void Start();
  void Stop();
  int http_port() const;
  int grpc_port() const;

 private:
  struct Impl;
  std::unique_ptr<Impl> impl_;
};

}  // namespace a2a
