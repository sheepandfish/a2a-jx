#include "http_server.hpp"

#include "compat.hpp"
#include "json.hpp"
#include "util.hpp"

#include "a2a/constants.hpp"

#define CPPHTTPLIB_OPENSSL_SUPPORT
#include <httplib.h>

#include <algorithm>
#include <cstdint>
#include <functional>
#include <sstream>
#include <thread>

#include "windows_cleanup.hpp"

namespace a2a {
namespace {

std::string ETag(const std::string& body) {
  std::uint64_t hash = 1469598103934665603ull;
  for (unsigned char ch : body) {
    hash ^= ch;
    hash *= 1099511628211ull;
  }
  std::ostringstream out;
  out << "\"" << std::hex << hash << "\"";
  return out.str();
}

std::string VersionHeader(const httplib::Request& request) {
  std::string version = request.get_header_value(kVersionHeader);
  if (version.empty()) version = request.get_header_value("a2a-version");
  return version.empty() ? kProtocolVersion03 : version;
}

ServerCallContext CallContext(const httplib::Request& request, const std::string& tenant) {
  ServerCallContext context;
  context.tenant = tenant;
  context.headers[kVersionHeader] = VersionHeader(request);
  if (request.has_header("Authorization")) {
    context.headers["Authorization"] = request.get_header_value("Authorization");
  }
  return context;
}

void RequireVersion(const std::string& version, const std::string& expected) {
  if (!VersionCompatible(version, expected)) {
    throw VersionNotSupportedError("A2A-Version " + version + " is not supported for this method");
  }
}

std::string IdJson(const json::Value& id) {
  if (id.type == json::Value::Type::Null) return "null";
  return json::Stringify(id);
}

// httplib's set_header emplaces a duplicate; replace any previous stamp.
void StampVersion(httplib::Response& response, const std::string& version) {
  response.headers.erase(kVersionHeader);
  response.set_header(kVersionHeader, version);
}

void WriteHttpError(httplib::Response& response, const A2AError& error, bool jsonrpc,
                    const std::string& id_json, const std::string& version) {
  StampVersion(response, MajorMinor(version) == kProtocolVersion03 ? kProtocolVersion03
                                                                   : kProtocolVersion10);
  if (jsonrpc) {
    response.status = 200;
    response.set_content(JsonRpcError(id_json, error), "application/json");
  } else {
    response.status = error.http_status();
    response.set_content(RestErrorJson(error), "application/json");
  }
}

void Invoke(Runtime& runtime, const std::string& method, const std::string& request_json,
            const ServerCallContext& context,
            const std::function<bool(const std::string&)>& on_event, std::string* unary) {
  if (method == "SendMessage") {
    lf::a2a::v1::SendMessageRequest request;
    FromJson(request_json, &request);
    if (!context.tenant.empty() && request.tenant().empty()) request.set_tenant(context.tenant);
    *unary = ToJson(runtime.SendMessage(request, context));
  } else if (method == "SendStreamingMessage") {
    lf::a2a::v1::SendMessageRequest request;
    FromJson(request_json, &request);
    if (!context.tenant.empty() && request.tenant().empty()) request.set_tenant(context.tenant);
    runtime.SendMessageStream(request, context, [&](const lf::a2a::v1::StreamResponse& event) {
      return on_event(ToJson(event));
    });
  } else if (method == "GetTask") {
    lf::a2a::v1::GetTaskRequest request;
    FromJson(request_json, &request);
    *unary = ToJson(runtime.GetTask(request, context));
  } else if (method == "ListTasks") {
    lf::a2a::v1::ListTasksRequest request;
    if (!request_json.empty()) FromJson(request_json, &request);
    *unary = ToJson(runtime.ListTasks(request, context));
  } else if (method == "CancelTask") {
    lf::a2a::v1::CancelTaskRequest request;
    FromJson(request_json, &request);
    *unary = ToJson(runtime.CancelTask(request, context));
  } else if (method == "SubscribeToTask") {
    lf::a2a::v1::SubscribeToTaskRequest request;
    FromJson(request_json, &request);
    runtime.Subscribe(request, context, [&](const lf::a2a::v1::StreamResponse& event) {
      return on_event(ToJson(event));
    });
  } else if (method == "CreateTaskPushNotificationConfig") {
    lf::a2a::v1::TaskPushNotificationConfig request;
    FromJson(request_json, &request);
    *unary = ToJson(runtime.CreatePush(request, context));
  } else if (method == "GetTaskPushNotificationConfig") {
    lf::a2a::v1::GetTaskPushNotificationConfigRequest request;
    FromJson(request_json, &request);
    *unary = ToJson(runtime.GetPush(request, context));
  } else if (method == "ListTaskPushNotificationConfigs") {
    lf::a2a::v1::ListTaskPushNotificationConfigsRequest request;
    FromJson(request_json, &request);
    *unary = ToJson(runtime.ListPush(request, context));
  } else if (method == "DeleteTaskPushNotificationConfig") {
    lf::a2a::v1::DeleteTaskPushNotificationConfigRequest request;
    FromJson(request_json, &request);
    runtime.DeletePush(request, context);
    *unary = "{}";
  } else if (method == "GetExtendedAgentCard") {
    *unary = ToJson(runtime.extended_card(context));
  } else {
    throw MethodNotFoundError(method);
  }
}

lf::a2a::v1::ListTasksRequest ListFromQuery(const httplib::Request& request) {
  lf::a2a::v1::ListTasksRequest out;
  if (request.has_param("contextId")) out.set_context_id(request.get_param_value("contextId"));
  if (request.has_param("pageSize")) out.set_page_size(std::stoi(request.get_param_value("pageSize")));
  if (request.has_param("pageToken")) out.set_page_token(request.get_param_value("pageToken"));
  if (request.has_param("historyLength")) {
    out.set_history_length(std::stoi(request.get_param_value("historyLength")));
  }
  if (request.has_param("includeArtifacts")) {
    out.set_include_artifacts(request.get_param_value("includeArtifacts") == "true");
  }
  if (request.has_param("status")) {
    lf::a2a::v1::TaskState state = lf::a2a::v1::TASK_STATE_UNSPECIFIED;
    if (lf::a2a::v1::TaskState_Parse(request.get_param_value("status"), &state)) out.set_status(state);
  }
  return out;
}

struct PathParts {
  std::string path;
  std::string tenant;
  std::string task_id;
  std::string push_id;
};

PathParts SplitPath(std::string path, const std::string& jsonrpc_path) {
  PathParts parts;
  const auto known = [&](const std::string& candidate) {
    return candidate == jsonrpc_path || candidate == "/" ||
           candidate.rfind("/message:", 0) == 0 || candidate.rfind("/tasks", 0) == 0 ||
           candidate.rfind("/.well-known/", 0) == 0 ||
           candidate.rfind("/extendedAgentCard", 0) == 0 || candidate.rfind("/v1/", 0) == 0;
  };
  if (!known(path)) {
    const auto slash = path.find('/', 1);
    if (slash != std::string::npos) {
      parts.tenant = path.substr(1, slash - 1);
      path = path.substr(slash);
    }
  }
  if (path.rfind("/tasks/", 0) == 0 || path.rfind("/v1/tasks/", 0) == 0) {
    const bool legacy = path.rfind("/v1/", 0) == 0;
    const std::string prefix = legacy ? "/v1/tasks/" : "/tasks/";
    std::string rest = path.substr(prefix.size());
    const auto slash = rest.find('/');
    const auto colon = rest.find(':');
    const auto cut = std::min(slash, colon);
    if (cut == std::string::npos) {
      parts.task_id = rest;
      path = legacy ? "/v1/tasks/item" : "/tasks/item";
    } else {
      parts.task_id = rest.substr(0, cut);
      const std::string tail = rest.substr(cut);
      if (tail.rfind("/pushNotificationConfigs/", 0) == 0) {
        parts.push_id = tail.substr(std::string("/pushNotificationConfigs/").size());
        path = legacy ? "/v1/tasks/item/pushNotificationConfigs/item" : "/tasks/item/pushNotificationConfigs/item";
      } else if (tail == "/pushNotificationConfigs") {
        path = legacy ? "/v1/tasks/item/pushNotificationConfigs" : "/tasks/item/pushNotificationConfigs";
      } else {
        path = (legacy ? "/v1/tasks/item" : "/tasks/item") + tail;
      }
    }
  }
  parts.path = path;
  return parts;
}

void Stream(httplib::Response& response, const std::function<void(httplib::DataSink&)>& produce) {
  auto started = std::make_shared<bool>(false);
  response.set_chunked_content_provider(
      "text/event-stream",
      [started, produce](size_t, httplib::DataSink& sink) {
        if (*started) {
          sink.done();
          return true;
        }
        *started = true;
        try {
          produce(sink);
        } catch (const A2AError& error) {
          const std::string frame = "event: error\ndata: " + RestErrorJson(error) + "\n\n";
          sink.write(frame.data(), frame.size());
        } catch (const std::exception& error) {
          const std::string frame =
              "event: error\ndata: " + RestErrorJson(InternalError(error.what())) + "\n\n";
          sink.write(frame.data(), frame.size());
        }
        sink.done();
        return true;
      });
}

bool WriteFrame(httplib::DataSink& sink, const std::string& data, bool error) {
  std::string frame;
  if (error) frame += "event: error\n";
  frame += "data: ";
  frame += data;
  frame += "\n\n";
  return sink.write(frame.data(), frame.size());
}

}  // namespace

struct HttpFront::Impl {
  Runtime* runtime = nullptr;
  ServerConfig config;
  httplib::Server server;
  std::thread thread;
  int bound_port = 0;

  void ServeCard(const httplib::Request& request, httplib::Response& response, bool extended) {
    ServerCallContext context = CallContext(request, "");
    const std::string body =
        extended ? ToJson(runtime->extended_card(context)) : ToJson(runtime->card());
    const std::string tag = ETag(body);
    response.set_header("ETag", tag);
    StampVersion(response, kProtocolVersion10);
    if (request.get_header_value("If-None-Match") == tag) {
      response.status = 304;
      return;
    }
    response.set_content(body, "application/json");
  }

  void Handle(const httplib::Request& request, httplib::Response& response) {
    std::string id_json = "null";
    bool jsonrpc = false;
    std::string version = kProtocolVersion03;
    try {
      const PathParts parts = SplitPath(request.path, config.jsonrpc_path.empty() ? "/" : config.jsonrpc_path);
      ServerCallContext context = CallContext(request, parts.tenant);
      version = context.headers[kVersionHeader];
      StampVersion(response, MajorMinor(version) == kProtocolVersion03 ? kProtocolVersion03
                                                                       : kProtocolVersion10);
      if (request.method == "GET" && parts.path == kAgentCardWellKnownPath) {
        ServeCard(request, response, false);
        return;
      }
      if (request.method == "GET" && (parts.path == "/extendedAgentCard" || parts.path == "/v1/card")) {
        if (parts.path == "/extendedAgentCard") RequireVersion(version, kProtocolVersion10);
        ServeCard(request, response, parts.path != "/v1/card");
        return;
      }
      if (request.method == "POST" && parts.path == (config.jsonrpc_path.empty() ? "/" : config.jsonrpc_path)) {
        jsonrpc = true;
        json::Value body;
        try {
          body = json::Parse(request.body);
        } catch (const json::ParseError& error) {
          throw JsonParseError(error.what());
        }
        if (json::JsonText(body.Find(json::JsonKey("jsonrpc")) ? *body.Find(json::JsonKey("jsonrpc"))
                                                              : json::Value{}) != "2.0") {
          throw InvalidRequestError("jsonrpc must be exactly 2.0");
        }
        if (auto* id = body.Find(json::JsonKey("id"))) id_json = IdJson(*id);
        const std::string method = json::JsonText(
            body.Find(json::JsonKey("method")) ? *body.Find(json::JsonKey("method")) : json::Value{});
        std::string params = "{}";
        if (auto* params_value = body.Find(json::JsonKey("params"))) params = json::Stringify(*params_value);
        const bool legacy = IsV03Method(method);
        if (legacy) {
          if (!config.enable_v03) throw MethodNotFoundError(method);
          RequireVersion(version, kProtocolVersion03);
        } else {
          RequireVersion(version, kProtocolVersion10);
        }
        const std::string v1_method = legacy ? V03MethodToV1(method) : method;
        const std::string v1_params = legacy ? V03ParamsToV1Json(v1_method, params) : params;
        const bool stream = v1_method == "SendStreamingMessage" || v1_method == "SubscribeToTask";
        if (stream) {
          StampVersion(response, legacy ? kProtocolVersion03 : kProtocolVersion10);
          Runtime* runtime = this->runtime;
          Stream(response, [=](httplib::DataSink& sink) {
            Invoke(*runtime, v1_method, v1_params, context, [&](const std::string& event_json) {
              const std::string payload =
                  legacy ? V1ResultToV03JsonRpc(method, event_json) : event_json;
              const std::string frame_body =
                  std::string("{\"jsonrpc\":\"2.0\",\"id\":") + id_json + ",\"result\":" + payload + "}";
              return WriteFrame(sink, frame_body, false);
            }, nullptr);
          });
          return;
        }
        std::string result;
        Invoke(*runtime, v1_method, v1_params, context, {}, &result);
        if (v1_method == "DeleteTaskPushNotificationConfig") result = "null";
        else if (legacy) result = V1ResultToV03JsonRpc(method, result);
        response.status = 200;
        response.set_content(std::string("{\"jsonrpc\":\"2.0\",\"id\":") + id_json + ",\"result\":" + result + "}",
                             "application/json");
        return;
      }

      const bool legacy_rest = parts.path.rfind("/v1/", 0) == 0;
      if (legacy_rest && !config.enable_v03) throw MethodNotFoundError(parts.path);
      RequireVersion(version, legacy_rest ? kProtocolVersion03 : kProtocolVersion10);
      std::string v1_method;
      std::string request_json = request.body.empty() ? "{}" : request.body;
      bool stream = false;
      if (!legacy_rest && request.method == "POST" && parts.path == "/message:send") v1_method = "SendMessage";
      else if (!legacy_rest && request.method == "POST" && parts.path == "/message:stream") {
        v1_method = "SendStreamingMessage";
        stream = true;
      } else if (!legacy_rest && request.method == "GET" && parts.path == "/tasks/item") {
        v1_method = "GetTask";
        lf::a2a::v1::GetTaskRequest get;
        get.set_id(parts.task_id);
        if (request.has_param("historyLength")) {
          get.set_history_length(std::stoi(request.get_param_value("historyLength")));
        }
        request_json = ToJson(get);
      } else if (!legacy_rest && request.method == "GET" && parts.path == "/tasks") {
        v1_method = "ListTasks";
        request_json = ToJson(ListFromQuery(request));
      } else if (!legacy_rest && request.method == "POST" && parts.path == "/tasks/item:cancel") {
        v1_method = "CancelTask";
        if (request.body.empty()) request_json = "{\"id\":\"" + parts.task_id + "\"}";
      } else if (!legacy_rest && (request.method == "GET" || request.method == "POST") &&
                 parts.path == "/tasks/item:subscribe") {
        v1_method = "SubscribeToTask";
        request_json = "{\"id\":\"" + parts.task_id + "\"}";
        stream = true;
      } else if (!legacy_rest && request.method == "POST" && parts.path == "/tasks/item/pushNotificationConfigs") {
        v1_method = "CreateTaskPushNotificationConfig";
      } else if (!legacy_rest && request.method == "GET" && parts.path == "/tasks/item/pushNotificationConfigs") {
        v1_method = "ListTaskPushNotificationConfigs";
        request_json = "{\"taskId\":\"" + parts.task_id + "\"}";
      } else if (!legacy_rest && request.method == "GET" && parts.path == "/tasks/item/pushNotificationConfigs/item") {
        v1_method = "GetTaskPushNotificationConfig";
        request_json = "{\"taskId\":\"" + parts.task_id + "\",\"id\":\"" + parts.push_id + "\"}";
      } else if (!legacy_rest && request.method == "DELETE" &&
                 parts.path == "/tasks/item/pushNotificationConfigs/item") {
        v1_method = "DeleteTaskPushNotificationConfig";
        request_json = "{\"taskId\":\"" + parts.task_id + "\",\"id\":\"" + parts.push_id + "\"}";
      } else if (legacy_rest && request.method == "POST" && parts.path == "/v1/message:send") {
        v1_method = "SendMessage";
        request_json = V03ParamsToV1Json(v1_method, request.body);
      } else if (legacy_rest && request.method == "POST" && parts.path == "/v1/message:stream") {
        v1_method = "SendStreamingMessage";
        request_json = V03ParamsToV1Json(v1_method, request.body);
        stream = true;
      } else if (legacy_rest && request.method == "GET" && parts.path == "/v1/tasks/item") {
        v1_method = "GetTask";
        request_json = V03ParamsToV1Json(v1_method, "{\"name\":\"tasks/" + parts.task_id + "\"}");
      } else if (legacy_rest && request.method == "POST" && parts.path == "/v1/tasks/item:cancel") {
        v1_method = "CancelTask";
        request_json = V03ParamsToV1Json(v1_method, "{\"name\":\"tasks/" + parts.task_id + "\"}");
      } else if (legacy_rest && request.method == "GET" && parts.path == "/v1/tasks/item:subscribe") {
        v1_method = "SubscribeToTask";
        request_json = V03ParamsToV1Json(v1_method, "{\"name\":\"tasks/" + parts.task_id + "\"}");
        stream = true;
      } else {
        throw MethodNotFoundError(request.method + " " + parts.path);
      }
      if (!parts.task_id.empty() && !legacy_rest &&
          (v1_method == "CancelTask" || v1_method == "CreateTaskPushNotificationConfig")) {
        json::Value body = json::Parse(request_json.empty() ? "{}" : request_json);
        if (v1_method == "CancelTask" && !body.Find(json::JsonKey("id"))) {
          body.Set(json::JsonKey("id"), json::JsonString(parts.task_id));
        }
        if (v1_method == "CreateTaskPushNotificationConfig" && !body.Find(json::JsonKey("taskId"))) {
          body.Set(json::JsonKey("taskId"), json::JsonString(parts.task_id));
        }
        request_json = json::Stringify(body);
      }
      if (stream) {
        Runtime* runtime = this->runtime;
        Stream(response, [=](httplib::DataSink& sink) {
          Invoke(*runtime, v1_method, request_json, context, [&](const std::string& event_json) {
            const std::string payload = legacy_rest ? V1ResultToV03ProtoJson(event_json) : event_json;
            return WriteFrame(sink, payload, false);
          }, nullptr);
        });
        return;
      }
      std::string result;
      Invoke(*runtime, v1_method, request_json, context, {}, &result);
      if (legacy_rest && v1_method != "DeleteTaskPushNotificationConfig") {
        result = V1ResultToV03ProtoJson(result);
      }
      response.status = 200;
      response.set_content(result, "application/json");
    } catch (const A2AError& error) {
      WriteHttpError(response, error, jsonrpc, id_json, version);
    } catch (const json::ParseError& error) {
      WriteHttpError(response, InvalidParamsError(error.what()), jsonrpc, id_json, version);
    } catch (const std::exception& error) {
      WriteHttpError(response, InternalError(error.what()), jsonrpc, id_json, version);
    }
  }
};

HttpFront::HttpFront(Runtime& runtime, ServerConfig config) : impl_(std::make_unique<Impl>()) {
  impl_->runtime = &runtime;
  impl_->config = std::move(config);
  auto handler = [this](const httplib::Request& request, httplib::Response& response) {
    impl_->Handle(request, response);
  };
  impl_->server.Get(R"(.*)", handler);
  impl_->server.Post(R"(.*)", handler);
  impl_->server.Delete(R"(.*)", handler);
}

HttpFront::~HttpFront() { Stop(); }

void HttpFront::Start() {
  const int requested = impl_->config.http_port;
  if (requested == 0) {
    const int bound = impl_->server.bind_to_any_port(impl_->config.http_host);
    if (bound < 0) {
      throw InternalError("failed to bind HTTP " + impl_->config.http_host);
    }
    impl_->bound_port = bound;
  } else if (!impl_->server.bind_to_port(impl_->config.http_host, requested)) {
    throw InternalError("failed to bind HTTP " + impl_->config.http_host + ":" +
                        std::to_string(requested));
  } else {
    impl_->bound_port = requested;
  }
  impl_->thread = std::thread([this] { impl_->server.listen_after_bind(); });
}

void HttpFront::Stop() {
  if (!impl_) return;
  impl_->server.stop();
  if (impl_->thread.joinable()) impl_->thread.join();
}

int HttpFront::port() const { return impl_ ? impl_->bound_port : 0; }

}  // namespace a2a
