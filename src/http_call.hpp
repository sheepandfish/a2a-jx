#pragma once

#include <map>
#include <string>

namespace a2a {

struct HttpResult {
  int status = 0;
  std::string body;
  std::string content_type;
  std::string error;
};

HttpResult HttpCall(const std::string& method,
                    const std::string& url,
                    const std::map<std::string, std::string>& headers,
                    const std::string& body,
                    const std::string& content_type);

}  // namespace a2a
