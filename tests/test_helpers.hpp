// Shared fixtures for the test suite: a fully-populated v1 agent card and a
// capture-everything HTTP server used to observe what the client sends.
#pragma once

// Must come first: httplib pulls in <wincrypt.h>, which pulls in <windows.h>,
// which defines SendMessage as a macro that renames the A2A RPC.
#include "windows_cleanup.hpp"

#if !defined(_WIN32)
#  include <arpa/inet.h>
#  include <netinet/in.h>
#  include <sys/socket.h>
#  include <unistd.h>
#endif

#include <map>
#include <mutex>
#include <string>
#include <thread>
#include <utility>
#include <vector>

#include "a2a/a2a.hpp"
#include "httplib.h"

namespace a2atest {

// A v1 agent card advertising JSONRPC, HTTP+JSON and GRPC interfaces at
// placeholder addresses; tests rewrite the URLs after the server is bound.
inline lf::a2a::v1::AgentCard MakeTestCard() {
  lf::a2a::v1::AgentCard card;
  card.set_name("Test");
  card.set_description("Test agent");
  card.set_version("1.0.0");
  card.mutable_capabilities()->set_streaming(true);
  card.mutable_capabilities()->set_push_notifications(true);
  card.add_default_input_modes("text/plain");
  card.add_default_output_modes("text/plain");
  auto* skill = card.add_skills();
  skill->set_id("test");
  skill->set_name("test");
  skill->set_description("test");
  skill->add_tags("test");
  auto* jsonrpc = card.add_supported_interfaces();
  jsonrpc->set_url("http://127.0.0.1:0/");
  jsonrpc->set_protocol_binding("JSONRPC");
  jsonrpc->set_protocol_version("1.0");
  auto* rest = card.add_supported_interfaces();
  rest->set_url("http://127.0.0.1:0");
  rest->set_protocol_binding("HTTP+JSON");
  rest->set_protocol_version("1.0");
  auto* grpc = card.add_supported_interfaces();
  grpc->set_url("127.0.0.1:0");
  grpc->set_protocol_binding("GRPC");
  grpc->set_protocol_version("1.0");
  return card;
}

struct CapturedRequest {
  std::string method;
  std::string path;
  std::string body;
  httplib::Headers headers;

  std::string Header(const std::string& name) const {
    const auto it = headers.find(name);
    return it == headers.end() ? std::string() : it->second;
  }
};

// Minimal HTTP server on 127.0.0.1 with an ephemeral port. Register routes
// with Respond(); every request is recorded in Requests().
class CaptureServer {
 public:
  CaptureServer() = default;
  CaptureServer(const CaptureServer&) = delete;
  CaptureServer& operator=(const CaptureServer&) = delete;
  ~CaptureServer() { Stop(); }

  // Registers a canned JSON response; the request is captured before the
  // handler runs so tests can inspect headers/paths afterwards.
  void Respond(const std::string& method, const std::string& path_regex, int status,
               std::string body, const std::string& content_type = "application/json") {
    auto handler = [this, status, body = std::move(body), content_type](
                       const httplib::Request& request, httplib::Response& response) {
      Capture(request);
      response.status = status;
      response.set_content(body, content_type);
    };
    if (method == "GET") {
      server_.Get(path_regex, handler);
    } else if (method == "POST") {
      server_.Post(path_regex, handler);
    } else if (method == "PUT") {
      server_.Put(path_regex, handler);
    } else if (method == "DELETE") {
      server_.Delete(path_regex, handler);
    }
  }

  // Registers a raw handler (for SSE streams etc.); still captures.
  void Raw(const std::string& method, const std::string& path_regex,
           httplib::Server::Handler handler) {
    auto wrapped = [this, handler = std::move(handler)](const httplib::Request& request,
                                                        httplib::Response& response) {
      Capture(request);
      handler(request, response);
    };
    if (method == "GET") {
      server_.Get(path_regex, wrapped);
    } else if (method == "POST") {
      server_.Post(path_regex, wrapped);
    } else if (method == "PUT") {
      server_.Put(path_regex, wrapped);
    } else if (method == "DELETE") {
      server_.Delete(path_regex, wrapped);
    }
  }

  void Start() {
    // bind_to_any_port returns the bound port (bind_to_port returns bool).
    port_ = server_.bind_to_any_port("127.0.0.1");
    thread_ = std::thread([this] { server_.listen_after_bind(); });
  }

  void Stop() {
    server_.stop();
    if (thread_.joinable()) thread_.join();
  }

  int port() const { return port_; }
  std::string BaseUrl() const { return "http://127.0.0.1:" + std::to_string(port_); }

  std::vector<CapturedRequest> Requests() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return requests_;
  }

  // Bind an ephemeral loopback port, then close the socket so the port is
  // genuinely refused. httplib::Server::bind_to_any_port cannot be used:
  // ~Server only closes the listen socket when the server was started, so
  // callers would hang in read instead of getting a fast connection refusal.
  static int DeadPort() {
#if defined(_WIN32)
    const SOCKET sock = ::socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    if (sock == INVALID_SOCKET) return 1;
#else
    const int sock = ::socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    if (sock < 0) return 1;
#endif
    sockaddr_in addr{};
    addr.sin_family = AF_INET;
    addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    addr.sin_port = 0;
    int port = 1;
    if (::bind(sock, reinterpret_cast<sockaddr*>(&addr), sizeof(addr)) == 0) {
      sockaddr_in bound{};
#if defined(_WIN32)
      int length = static_cast<int>(sizeof(bound));
#else
      socklen_t length = sizeof(bound);
#endif
      if (::getsockname(sock, reinterpret_cast<sockaddr*>(&bound), &length) == 0) {
        port = ntohs(bound.sin_port);
      }
    }
#if defined(_WIN32)
    ::closesocket(sock);
#else
    ::close(sock);
#endif
    return port;
  }

 private:
  void Capture(const httplib::Request& request) {
    CapturedRequest captured;
    captured.method = request.method;
    captured.path = request.path;
    captured.body = request.body;
    captured.headers = request.headers;
    std::lock_guard<std::mutex> lock(mutex_);
    requests_.push_back(std::move(captured));
  }

  httplib::Server server_;
  std::thread thread_;
  int port_ = 0;
  mutable std::mutex mutex_;
  std::vector<CapturedRequest> requests_;
};

}  // namespace a2atest
