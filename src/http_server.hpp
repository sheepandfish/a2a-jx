#pragma once

#include "a2a/server.hpp"
#include "runtime.hpp"

#include <memory>

namespace a2a {

class HttpFront {
 public:
  HttpFront(Runtime& runtime, ServerConfig config);
  ~HttpFront();
  void Start();
  void Stop();
  int port() const;

 private:
  struct Impl;
  std::unique_ptr<Impl> impl_;
};

}  // namespace a2a
