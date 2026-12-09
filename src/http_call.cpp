#include "http_call.hpp"

#include "util.hpp"

#define CPPHTTPLIB_OPENSSL_SUPPORT
#include <httplib.h>

#include "windows_cleanup.hpp"

namespace a2a {

HttpResult HttpCall(const std::string& method,
                    const std::string& url,
                    const std::map<std::string, std::string>& headers,
                    const std::string& body,
                    const std::string& content_type) {
  const HttpUrl parsed = ParseHttpUrl(url);
  httplib::Headers hdrs;
  for (const auto& header : headers) hdrs.emplace(header.first, header.second);
  auto run = [&](auto& client) {
    client.set_connection_timeout(5, 0);
    client.set_read_timeout(120, 0);
    httplib::Result result;
    if (method == "GET") {
      result = client.Get(parsed.path, hdrs);
    } else if (method == "DELETE") {
      result = client.Delete(parsed.path, hdrs);
    } else {
      result = client.Post(parsed.path, hdrs, body, content_type);
    }
    HttpResult out;
    if (!result) {
      out.error = httplib::to_string(result.error());
      return out;
    }
    out.status = result->status;
    out.body = result->body;
    out.content_type = result->get_header_value("Content-Type");
    return out;
  };
  if (parsed.scheme == "https") {
    httplib::SSLClient client(parsed.host, parsed.port);
    client.enable_server_certificate_verification(true);
    return run(client);
  }
  httplib::Client client(parsed.host, parsed.port);
  return run(client);
}

}  // namespace a2a
