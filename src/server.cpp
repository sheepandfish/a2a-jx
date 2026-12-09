#include "a2a/server.hpp"

#include "a2a/errors.hpp"
#include "grpc_server.hpp"
#include "http_server.hpp"
#include "runtime.hpp"

#define CPPHTTPLIB_OPENSSL_SUPPORT
#include <httplib.h>

#if defined(_WIN32)
#  include <winsock2.h>
#  include <ws2tcpip.h>
#else
#  include <netdb.h>
#  include <sys/socket.h>
#  include <unistd.h>
#endif

#include "windows_cleanup.hpp"

namespace a2a {
namespace {

int ReservePort(const std::string& host) {
  addrinfo hints{};
  hints.ai_family = AF_INET;
  hints.ai_socktype = SOCK_STREAM;
  hints.ai_flags = AI_PASSIVE;
  addrinfo* info = nullptr;
  if (getaddrinfo(host.c_str(), "0", &hints, &info) != 0 || !info) return 0;
#if defined(_WIN32)
  SOCKET sock = socket(info->ai_family, info->ai_socktype, info->ai_protocol);
  const bool opened = sock != INVALID_SOCKET;
#else
  int sock = socket(info->ai_family, info->ai_socktype, info->ai_protocol);
  const bool opened = sock >= 0;
#endif
  if (!opened) {
    freeaddrinfo(info);
    return 0;
  }
  int yes = 1;
  setsockopt(sock, SOL_SOCKET, SO_REUSEADDR, reinterpret_cast<char*>(&yes), sizeof(yes));
  if (bind(sock, info->ai_addr, static_cast<int>(info->ai_addrlen)) != 0) {
#if defined(_WIN32)
    closesocket(sock);
#else
    close(sock);
#endif
    freeaddrinfo(info);
    return 0;
  }
  sockaddr_in address{};
  int length = sizeof(address);
  int port = 0;
  if (getsockname(sock, reinterpret_cast<sockaddr*>(&address), &length) == 0) {
    port = ntohs(address.sin_port);
  }
#if defined(_WIN32)
  closesocket(sock);
#else
  close(sock);
#endif
  freeaddrinfo(info);
  return port;
}

void ReplaceZeroPort(std::string* url, int port) {
  const auto pos = url->rfind(":0");
  if (pos == std::string::npos) return;
  if (pos + 2 == url->size() || (*url)[pos + 2] == '/') {
    url->replace(pos, 2, ":" + std::to_string(port));
  }
}

}  // namespace

struct Server::Impl {
  ServerConfig config;
  std::unique_ptr<Runtime> runtime;
  std::unique_ptr<HttpFront> http;
  std::unique_ptr<GrpcFront> grpc;
  int http_port = 0;
  int grpc_port = 0;
  bool started = false;
};

Server::Server(ServerConfig config) : impl_(std::make_unique<Impl>()) {
  impl_->config = std::move(config);
}

Server::~Server() { Stop(); }

void Server::Start() {
  if (impl_->started) return;
  if (impl_->config.enable_http && impl_->config.http_port == 0) {
    impl_->config.http_port = ReservePort(impl_->config.http_host);
    if (impl_->config.http_port == 0) throw InternalError("failed to reserve an HTTP port");
  }
  if (impl_->config.enable_grpc && impl_->config.grpc_port == 0) {
    impl_->config.grpc_port = ReservePort(impl_->config.grpc_host);
    if (impl_->config.grpc_port == 0) throw InternalError("failed to reserve a gRPC port");
  }
  for (auto& iface : *impl_->config.agent_card.mutable_supported_interfaces()) {
    const bool grpc = iface.protocol_binding() == "GRPC";
    ReplaceZeroPort(iface.mutable_url(), grpc ? impl_->config.grpc_port : impl_->config.http_port);
  }
  for (auto& iface : *impl_->config.extended_agent_card.mutable_supported_interfaces()) {
    const bool grpc = iface.protocol_binding() == "GRPC";
    ReplaceZeroPort(iface.mutable_url(), grpc ? impl_->config.grpc_port : impl_->config.http_port);
  }
  impl_->runtime = std::make_unique<Runtime>(
      impl_->config.executor, impl_->config.task_store, impl_->config.agent_card,
      impl_->config.extended_agent_card, impl_->config.has_extended_agent_card, impl_->config.plugin);
  if (impl_->config.enable_grpc) {
    impl_->grpc = std::make_unique<GrpcFront>(*impl_->runtime, impl_->config);
    impl_->grpc->Start();
    impl_->grpc_port = impl_->grpc->port();
  }
  if (impl_->config.enable_http) {
    impl_->http = std::make_unique<HttpFront>(*impl_->runtime, impl_->config);
    impl_->http->Start();
    impl_->http_port = impl_->http->port();
  }
  impl_->started = true;
}

void Server::Stop() {
  if (!impl_) return;
  if (impl_->http) impl_->http->Stop();
  if (impl_->grpc) impl_->grpc->Stop();
  impl_->http.reset();
  impl_->grpc.reset();
  impl_->runtime.reset();
  impl_->started = false;
}

int Server::http_port() const { return impl_->http_port; }
int Server::grpc_port() const { return impl_->grpc_port; }

}  // namespace a2a
