#include "a2a/client.hpp"

#include "a2a/card_resolver.hpp"
#include "a2a/constants.hpp"
#include "a2a/errors.hpp"
#include "compat.hpp"
#include "http_call.hpp"
#include "json.hpp"
#include "util.hpp"

#include "a2a.grpc.pb.h"
#include "a2a_v0_3.grpc.pb.h"

#include <grpcpp/grpcpp.h>

#include <algorithm>
#include <chrono>
#include <functional>
#include <map>
#include <sstream>
#include <utility>

#include "windows_cleanup.hpp"

namespace a2a {
namespace {

[[noreturn]] void ThrowReason(const std::string& reason, const std::string& message) {
  if (reason == "TASK_NOT_FOUND") throw TaskNotFoundError(message);
  if (reason == "TASK_NOT_CANCELABLE") throw TaskNotCancelableError(message);
  if (reason == "PUSH_NOTIFICATION_NOT_SUPPORTED") throw PushNotificationNotSupportedError(message);
  if (reason == "UNSUPPORTED_OPERATION") throw UnsupportedOperationError(message);
  if (reason == "CONTENT_TYPE_NOT_SUPPORTED") throw ContentTypeNotSupportedError(message);
  if (reason == "INVALID_AGENT_RESPONSE") throw InvalidAgentResponseError(message);
  if (reason == "EXTENDED_AGENT_CARD_NOT_CONFIGURED") throw ExtendedAgentCardNotConfiguredError(message);
  if (reason == "EXTENSION_SUPPORT_REQUIRED") throw ExtensionSupportRequiredError(message);
  if (reason == "VERSION_NOT_SUPPORTED") throw VersionNotSupportedError(message);
  if (reason == "INVALID_PARAMS") throw InvalidParamsError(message);
  if (reason == "INVALID_REQUEST") throw InvalidRequestError(message);
  if (reason == "METHOD_NOT_FOUND") throw MethodNotFoundError(message);
  if (reason == "JSON_PARSE_ERROR") throw JsonParseError(message);
  throw InternalError(message.empty() ? "request failed" : message);
}

void ThrowHttp(const HttpResult& result) {
  if (result.status == 0) throw InternalError(result.error.empty() ? "HTTP request failed" : result.error);
  if (result.status < 400) return;
  std::string reason;
  std::string message = result.body;
  try {
    json::Value body = json::Parse(result.body);
    if (auto* text = body.Find(json::JsonKey("message"))) message = json::JsonText(*text);
    if (auto* details = body.Find(json::JsonKey("details"))) {
      if (details->type == json::Value::Type::Array && !details->array.empty()) {
        if (auto* item_reason = details->array[0].Find(json::JsonKey("reason"))) {
          reason = json::JsonText(*item_reason);
        }
      }
    }
  } catch (const std::exception&) {
  }
  ThrowReason(reason, message);
}

void ThrowRpc(const json::Value& body) {
  const json::Value* error = body.Find(json::JsonKey("error"));
  if (!error) return;
  int code = -32603;
  if (auto* value = error->Find(json::JsonKey("code"))) {
    if (value->is_int) code = static_cast<int>(value->i);
  }
  std::string message = json::JsonText(error->Find(json::JsonKey("message")) ? *error->Find(json::JsonKey("message"))
                                                                            : json::Value{});
  std::string reason;
  if (auto* data = error->Find(json::JsonKey("data"))) {
    if (auto* value = data->Find(json::JsonKey("reason"))) reason = json::JsonText(*value);
  }
  if (reason.empty()) {
    if (code == -32001) reason = "TASK_NOT_FOUND";
    else if (code == -32002) reason = "TASK_NOT_CANCELABLE";
    else if (code == -32003) reason = "PUSH_NOTIFICATION_NOT_SUPPORTED";
    else if (code == -32004) reason = "UNSUPPORTED_OPERATION";
    else if (code == -32005) reason = "CONTENT_TYPE_NOT_SUPPORTED";
    else if (code == -32006) reason = "INVALID_AGENT_RESPONSE";
    else if (code == -32007) reason = "EXTENDED_AGENT_CARD_NOT_CONFIGURED";
    else if (code == -32008) reason = "EXTENSION_SUPPORT_REQUIRED";
    else if (code == -32009) reason = "VERSION_NOT_SUPPORTED";
    else if (code == -32602) reason = "INVALID_PARAMS";
    else if (code == -32600) reason = "INVALID_REQUEST";
    else if (code == -32601) reason = "METHOD_NOT_FOUND";
    else if (code == -32700) reason = "JSON_PARSE_ERROR";
  }
  ThrowReason(reason, message);
}

void ThrowStatus(const grpc::Status& status) {
  if (status.ok() || status.error_code() == grpc::StatusCode::CANCELLED) return;
  std::string reason;
  if (status.error_code() == grpc::StatusCode::NOT_FOUND) reason = "TASK_NOT_FOUND";
  else if (status.error_code() == grpc::StatusCode::INVALID_ARGUMENT) reason = "INVALID_PARAMS";
  else if (status.error_code() == grpc::StatusCode::FAILED_PRECONDITION) reason = "UNSUPPORTED_OPERATION";
  ThrowReason(reason, status.error_message());
}

bool ForEachSse(const std::string& body, const std::function<bool(const std::string&)>& on_data) {
  std::string data;
  std::istringstream input(body);
  std::string line;
  auto flush = [&] {
    if (data.empty()) return true;
    if (!data.empty() && data.back() == '\n') data.pop_back();
    const bool keep = on_data(data);
    data.clear();
    return keep;
  };
  while (std::getline(input, line)) {
    if (!line.empty() && line.back() == '\r') line.pop_back();
    if (line.rfind("data:", 0) == 0) {
      std::string value = line.substr(5);
      if (!value.empty() && value.front() == ' ') value.erase(value.begin());
      if (!data.empty()) data.push_back('\n');
      data += value;
    } else if (line.empty()) {
      if (!flush()) return false;
    }
  }
  return flush();
}

std::pair<int, int> VersionPair(const std::string& version) {
  const std::string major_minor = MajorMinor(version);
  const auto dot = major_minor.find('.');
  if (dot == std::string::npos) return {std::stoi(major_minor), 0};
  return {std::stoi(major_minor.substr(0, dot)), std::stoi(major_minor.substr(dot + 1))};
}

const lf::a2a::v1::AgentInterface* FindBest(const lf::a2a::v1::AgentCard& card,
                                            const std::string& binding) {
  const auto v10 = std::make_pair(1, 0);
  const auto v03 = std::make_pair(0, 3);
  const lf::a2a::v1::AgentInterface* newer = nullptr;
  const lf::a2a::v1::AgentInterface* legacy = nullptr;
  const lf::a2a::v1::AgentInterface* unversioned = nullptr;
  for (const auto& iface : card.supported_interfaces()) {
    if (iface.protocol_binding() != binding) continue;
    if (iface.protocol_version().empty()) {
      if (!unversioned) unversioned = &iface;
      continue;
    }
    std::pair<int, int> version;
    try {
      version = VersionPair(iface.protocol_version());
    } catch (const std::exception&) {
      continue;
    }
    if (version == v10) return &iface;
    if (!newer && version > v10) newer = &iface;
    if (!legacy && version >= v03) legacy = &iface;
  }
  if (newer) return newer;
  if (legacy) return legacy;
  return unversioned;
}

std::string JsonField(const std::string& json_text, const char* key) {
  json::Value value = json::Parse(json_text);
  if (auto* field = value.Find(json::JsonKey(key))) return json::JsonText(*field);
  return {};
}

void EmitSend(const std::string& json_text, const StreamCallback& on_event) {
  lf::a2a::v1::SendMessageResponse response;
  FromJson(json_text, &response);
  lf::a2a::v1::StreamResponse event;
  if (response.has_task()) *event.mutable_task() = response.task();
  else if (response.has_message()) *event.mutable_message() = response.message();
  if (on_event) on_event(event);
}

}  // namespace

struct Client::Impl {
  lf::a2a::v1::AgentCard card;
  ClientConfig config;
  std::string binding;
  std::string url;
  std::string version = kProtocolVersion10;
  std::string tenant;
  std::shared_ptr<grpc::Channel> channel;
  std::unique_ptr<lf::a2a::v1::A2AService::Stub> stub;
  std::unique_ptr<::a2a::v1::A2AService::Stub> legacy_stub;

  bool legacy() const { return MajorMinor(version) == kProtocolVersion03; }

  std::map<std::string, std::string> Headers() const {
    return {{kVersionHeader, legacy() ? kProtocolVersion03 : kProtocolVersion10}};
  }

  std::string Rpc(const std::string& method, const std::string& params, bool stream,
                  const std::function<bool(const std::string&)>& on_event) {
    const std::string wire_method = legacy() ? V1MethodToV03(method) : method;
    const std::string wire_params = legacy() ? V1RequestToV03Params(method, params) : params;
    const std::string body = std::string("{\"jsonrpc\":\"2.0\",\"id\":\"1\",\"method\":\"") + wire_method +
                             "\",\"params\":" + wire_params + "}";
    const HttpResult result = HttpCall("POST", url, Headers(), body, "application/json");
    ThrowHttp(result);
    if (stream || result.content_type.find("text/event-stream") != std::string::npos) {
      ForEachSse(result.body, [&](const std::string& data) {
        json::Value event = json::Parse(data);
        ThrowRpc(event);
        if (!event.Find(json::JsonKey("result"))) return true;
        std::string payload = json::Stringify(*event.Find(json::JsonKey("result")));
        if (legacy()) payload = V03JsonRpcResultToV1(method, payload);
        return on_event(payload);
      });
      return {};
    }
    json::Value response = json::Parse(result.body);
    ThrowRpc(response);
    if (!response.Find(json::JsonKey("result"))) return "null";
    std::string payload = json::Stringify(*response.Find(json::JsonKey("result")));
    if (legacy()) payload = V03JsonRpcResultToV1(method, payload);
    return payload;
  }

  std::string Rest(const std::string& method, const std::string& params, bool stream,
                   const std::function<bool(const std::string&)>& on_event) {
    std::string path;
    std::string http = "POST";
    std::string body = legacy() ? V1RequestToV03ProtoJson(params) : params;
    if (method == "SendMessage") path = legacy() ? "/v1/message:send" : "/message:send";
    else if (method == "SendStreamingMessage") path = legacy() ? "/v1/message:stream" : "/message:stream";
    else if (method == "GetTask") {
      http = "GET";
      body.clear();
      const std::string id = JsonField(params, "id");
      path = legacy() ? "/v1/tasks/" + id : "/tasks/" + id;
    } else if (method == "ListTasks") {
      http = "GET";
      body.clear();
      path = "/tasks";
    } else if (method == "CancelTask") {
      path = (legacy() ? "/v1/tasks/" : "/tasks/") + JsonField(params, "id") + ":cancel";
    } else if (method == "SubscribeToTask") {
      http = "GET";
      body.clear();
      path = (legacy() ? "/v1/tasks/" : "/tasks/") + JsonField(params, "id") + ":subscribe";
    } else if (method == "CreateTaskPushNotificationConfig") {
      path = "/tasks/" + JsonField(params, "taskId") + "/pushNotificationConfigs";
    } else if (method == "GetTaskPushNotificationConfig") {
      http = "GET";
      body.clear();
      path = "/tasks/" + JsonField(params, "taskId") + "/pushNotificationConfigs/" + JsonField(params, "id");
    } else if (method == "ListTaskPushNotificationConfigs") {
      http = "GET";
      body.clear();
      path = "/tasks/" + JsonField(params, "taskId") + "/pushNotificationConfigs";
    } else if (method == "DeleteTaskPushNotificationConfig") {
      http = "DELETE";
      body.clear();
      path = "/tasks/" + JsonField(params, "taskId") + "/pushNotificationConfigs/" + JsonField(params, "id");
    } else if (method == "GetExtendedAgentCard") {
      http = "GET";
      body.clear();
      path = "/extendedAgentCard";
    } else {
      throw MethodNotFoundError(method);
    }
    const HttpResult result = HttpCall(http, JoinUrl(url, path), Headers(), body, "application/json");
    ThrowHttp(result);
    if (stream || result.content_type.find("text/event-stream") != std::string::npos) {
      ForEachSse(result.body, [&](const std::string& data) {
        std::string payload = data;
        if (legacy()) payload = V03JsonRpcResultToV1(method, payload);
        return on_event(payload);
      });
      return {};
    }
    if (legacy() && !result.body.empty()) return V03JsonRpcResultToV1(method, result.body);
    return result.body.empty() ? "{}" : result.body;
  }

  void Fill(grpc::ClientContext* context) const {
    context->AddMetadata("a2a-version", legacy() ? kProtocolVersion03 : kProtocolVersion10);
    context->set_deadline(std::chrono::system_clock::now() + std::chrono::seconds(60));
  }

  std::string Grpc(const std::string& method, const std::string& params, bool stream,
                   const std::function<bool(const std::string&)>& on_event) {
    if (legacy()) return LegacyGrpc(method, params, stream, on_event);
    if (method == "SendMessage") {
      lf::a2a::v1::SendMessageRequest request;
      FromJson(params, &request);
      lf::a2a::v1::SendMessageResponse response;
      grpc::ClientContext context;
      Fill(&context);
      ThrowStatus(stub->SendMessage(&context, request, &response));
      return ToJson(response);
    }
    if (method == "SendStreamingMessage") {
      lf::a2a::v1::SendMessageRequest request;
      FromJson(params, &request);
      grpc::ClientContext context;
      Fill(&context);
      auto reader = stub->SendStreamingMessage(&context, request);
      lf::a2a::v1::StreamResponse event;
      while (reader->Read(&event)) {
        if (on_event && !on_event(ToJson(event))) {
          context.TryCancel();
          break;
        }
      }
      ThrowStatus(reader->Finish());
      return {};
    }
    if (method == "GetTask") {
      lf::a2a::v1::GetTaskRequest request;
      lf::a2a::v1::Task response;
      FromJson(params, &request);
      grpc::ClientContext context;
      Fill(&context);
      ThrowStatus(stub->GetTask(&context, request, &response));
      return ToJson(response);
    }
    if (method == "ListTasks") {
      lf::a2a::v1::ListTasksRequest request;
      lf::a2a::v1::ListTasksResponse response;
      FromJson(params, &request);
      grpc::ClientContext context;
      Fill(&context);
      ThrowStatus(stub->ListTasks(&context, request, &response));
      return ToJson(response);
    }
    if (method == "CancelTask") {
      lf::a2a::v1::CancelTaskRequest request;
      lf::a2a::v1::Task response;
      FromJson(params, &request);
      grpc::ClientContext context;
      Fill(&context);
      ThrowStatus(stub->CancelTask(&context, request, &response));
      return ToJson(response);
    }
    if (method == "SubscribeToTask") {
      lf::a2a::v1::SubscribeToTaskRequest request;
      FromJson(params, &request);
      grpc::ClientContext context;
      Fill(&context);
      auto reader = stub->SubscribeToTask(&context, request);
      lf::a2a::v1::StreamResponse event;
      while (reader->Read(&event)) {
        if (on_event && !on_event(ToJson(event))) break;
      }
      ThrowStatus(reader->Finish());
      return {};
    }
    if (method == "CreateTaskPushNotificationConfig") {
      lf::a2a::v1::TaskPushNotificationConfig request;
      lf::a2a::v1::TaskPushNotificationConfig response;
      FromJson(params, &request);
      grpc::ClientContext context;
      Fill(&context);
      ThrowStatus(stub->CreateTaskPushNotificationConfig(&context, request, &response));
      return ToJson(response);
    }
    if (method == "GetTaskPushNotificationConfig") {
      lf::a2a::v1::GetTaskPushNotificationConfigRequest request;
      lf::a2a::v1::TaskPushNotificationConfig response;
      FromJson(params, &request);
      grpc::ClientContext context;
      Fill(&context);
      ThrowStatus(stub->GetTaskPushNotificationConfig(&context, request, &response));
      return ToJson(response);
    }
    if (method == "ListTaskPushNotificationConfigs") {
      lf::a2a::v1::ListTaskPushNotificationConfigsRequest request;
      lf::a2a::v1::ListTaskPushNotificationConfigsResponse response;
      FromJson(params, &request);
      grpc::ClientContext context;
      Fill(&context);
      ThrowStatus(stub->ListTaskPushNotificationConfigs(&context, request, &response));
      return ToJson(response);
    }
    if (method == "DeleteTaskPushNotificationConfig") {
      lf::a2a::v1::DeleteTaskPushNotificationConfigRequest request;
      google::protobuf::Empty response;
      FromJson(params, &request);
      grpc::ClientContext context;
      Fill(&context);
      ThrowStatus(stub->DeleteTaskPushNotificationConfig(&context, request, &response));
      return "{}";
    }
    if (method == "GetExtendedAgentCard") {
      lf::a2a::v1::GetExtendedAgentCardRequest request;
      lf::a2a::v1::AgentCard response;
      grpc::ClientContext context;
      Fill(&context);
      ThrowStatus(stub->GetExtendedAgentCard(&context, request, &response));
      return ToJson(response);
    }
    throw MethodNotFoundError(method);
  }

  std::string LegacyGrpc(const std::string& method, const std::string& params, bool stream,
                         const std::function<bool(const std::string&)>& on_event) {
    json::Value request_doc = json::Parse(V1RequestToV03ProtoJson(params));
    if ((method == "GetTask" || method == "CancelTask" || method == "SubscribeToTask") &&
        !request_doc.Find(json::JsonKey("name"))) {
      if (auto* id = request_doc.Find(json::JsonKey("id"))) {
        request_doc.Set(json::JsonKey("name"), json::JsonString("tasks/" + json::JsonText(*id)));
      }
    }
    const std::string proto_json = json::Stringify(request_doc);
    if (method == "SendMessage") {
      ::a2a::v1::SendMessageRequest request;
      ::a2a::v1::SendMessageResponse response;
      FromJson(proto_json, &request);
      grpc::ClientContext context;
      Fill(&context);
      ThrowStatus(legacy_stub->SendMessage(&context, request, &response));
      return V03JsonRpcResultToV1(method, ToJson(response));
    }
    if (method == "SendStreamingMessage") {
      ::a2a::v1::SendMessageRequest request;
      FromJson(proto_json, &request);
      grpc::ClientContext context;
      Fill(&context);
      auto reader = legacy_stub->SendStreamingMessage(&context, request);
      ::a2a::v1::StreamResponse event;
      while (reader->Read(&event)) {
        if (on_event && !on_event(V03JsonRpcResultToV1(method, ToJson(event)))) break;
      }
      ThrowStatus(reader->Finish());
      return {};
    }
    if (method == "GetTask") {
      ::a2a::v1::GetTaskRequest request;
      ::a2a::v1::Task response;
      FromJson(proto_json, &request);
      grpc::ClientContext context;
      Fill(&context);
      ThrowStatus(legacy_stub->GetTask(&context, request, &response));
      return V03JsonRpcResultToV1(method, ToJson(response));
    }
    if (method == "CancelTask") {
      ::a2a::v1::CancelTaskRequest request;
      ::a2a::v1::Task response;
      FromJson(proto_json, &request);
      grpc::ClientContext context;
      Fill(&context);
      ThrowStatus(legacy_stub->CancelTask(&context, request, &response));
      return V03JsonRpcResultToV1(method, ToJson(response));
    }
    if (method == "SubscribeToTask") {
      ::a2a::v1::TaskSubscriptionRequest request;
      FromJson(proto_json, &request);
      grpc::ClientContext context;
      Fill(&context);
      auto reader = legacy_stub->TaskSubscription(&context, request);
      ::a2a::v1::StreamResponse event;
      while (reader->Read(&event)) {
        if (on_event && !on_event(V03JsonRpcResultToV1(method, ToJson(event)))) break;
      }
      ThrowStatus(reader->Finish());
      return {};
    }
    throw UnsupportedOperationError("v0.3 gRPC method is not available: " + method);
  }

  std::string Transact(const std::string& method, const std::string& params, bool stream,
                       const std::function<bool(const std::string&)>& on_event) {
    if (binding == "GRPC") return Grpc(method, params, stream, on_event);
    if (binding == "HTTP+JSON") return Rest(method, params, stream, on_event);
    return Rpc(method, params, stream, on_event);
  }
};

Client::Client(std::unique_ptr<Impl> impl) : impl_(std::move(impl)) {}
Client::~Client() { Close(); }

std::unique_ptr<Client> Client::CreateFromUrl(const std::string& url, const ClientConfig& config) {
  CardResolver resolver(url);
  return Create(resolver.Get(), config);
}

std::unique_ptr<Client> Client::Create(const lf::a2a::v1::AgentCard& card, const ClientConfig& config) {
  std::vector<std::string> bindings = config.supported_protocol_bindings;
  if (bindings.empty()) bindings.push_back("JSONRPC");
  const lf::a2a::v1::AgentInterface* selected = nullptr;
  std::string binding;
  if (config.use_client_preference) {
    for (const auto& candidate : bindings) {
      selected = FindBest(card, candidate);
      if (selected) {
        binding = candidate;
        break;
      }
    }
  } else {
    for (const auto& iface : card.supported_interfaces()) {
      if (std::find(bindings.begin(), bindings.end(), iface.protocol_binding()) == bindings.end()) continue;
      selected = FindBest(card, iface.protocol_binding());
      if (selected) {
        binding = iface.protocol_binding();
        break;
      }
    }
  }
  if (!selected) throw InvalidParamsError("no compatible transports found");
  auto impl = std::make_unique<Impl>();
  impl->card = card;
  impl->config = config;
  impl->binding = binding;
  impl->url = selected->url();
  impl->version = selected->protocol_version().empty() ? kProtocolVersion10 : selected->protocol_version();
  impl->tenant = selected->tenant();
  if (binding == "GRPC") {
    const HttpUrl parsed = ParseHttpUrl(impl->url);
    auto creds = (parsed.scheme == "https" || parsed.scheme == "grpcs")
                     ? grpc::SslCredentials(grpc::SslCredentialsOptions())
                     : grpc::InsecureChannelCredentials();
    impl->channel = grpc::CreateChannel(parsed.host + ":" + std::to_string(parsed.port), creds);
    impl->stub = lf::a2a::v1::A2AService::NewStub(impl->channel);
    impl->legacy_stub = ::a2a::v1::A2AService::NewStub(impl->channel);
  }
  return std::unique_ptr<Client>(new Client(std::move(impl)));
}

void Client::SendMessage(const lf::a2a::v1::SendMessageRequest& request, const StreamCallback& on_event) {
  const bool stream = impl_->config.streaming && impl_->card.capabilities().streaming();
  const std::string method = stream ? "SendStreamingMessage" : "SendMessage";
  if (!stream) {
    EmitSend(impl_->Transact(method, ToJson(request), false, {}), on_event);
    return;
  }
  impl_->Transact(method, ToJson(request), true, [&](const std::string& json_text) {
    lf::a2a::v1::StreamResponse event;
    FromJson(json_text, &event);
    return on_event ? on_event(event) : true;
  });
}

lf::a2a::v1::Task Client::GetTask(const lf::a2a::v1::GetTaskRequest& request) {
  lf::a2a::v1::Task task;
  FromJson(impl_->Transact("GetTask", ToJson(request), false, {}), &task);
  return task;
}

lf::a2a::v1::ListTasksResponse Client::ListTasks(const lf::a2a::v1::ListTasksRequest& request) {
  lf::a2a::v1::ListTasksResponse response;
  FromJson(impl_->Transact("ListTasks", ToJson(request), false, {}), &response);
  return response;
}

lf::a2a::v1::Task Client::CancelTask(const lf::a2a::v1::CancelTaskRequest& request) {
  lf::a2a::v1::Task task;
  FromJson(impl_->Transact("CancelTask", ToJson(request), false, {}), &task);
  return task;
}

void Client::Subscribe(const lf::a2a::v1::SubscribeToTaskRequest& request, const StreamCallback& on_event) {
  impl_->Transact("SubscribeToTask", ToJson(request), true, [&](const std::string& json_text) {
    lf::a2a::v1::StreamResponse event;
    FromJson(json_text, &event);
    return on_event ? on_event(event) : true;
  });
}

lf::a2a::v1::TaskPushNotificationConfig Client::CreateTaskPushNotificationConfig(
    const lf::a2a::v1::TaskPushNotificationConfig& request) {
  lf::a2a::v1::TaskPushNotificationConfig config;
  FromJson(impl_->Transact("CreateTaskPushNotificationConfig", ToJson(request), false, {}), &config);
  return config;
}

lf::a2a::v1::TaskPushNotificationConfig Client::GetTaskPushNotificationConfig(
    const lf::a2a::v1::GetTaskPushNotificationConfigRequest& request) {
  lf::a2a::v1::TaskPushNotificationConfig config;
  FromJson(impl_->Transact("GetTaskPushNotificationConfig", ToJson(request), false, {}), &config);
  return config;
}

lf::a2a::v1::ListTaskPushNotificationConfigsResponse Client::ListTaskPushNotificationConfigs(
    const lf::a2a::v1::ListTaskPushNotificationConfigsRequest& request) {
  lf::a2a::v1::ListTaskPushNotificationConfigsResponse response;
  FromJson(impl_->Transact("ListTaskPushNotificationConfigs", ToJson(request), false, {}), &response);
  return response;
}

void Client::DeleteTaskPushNotificationConfig(
    const lf::a2a::v1::DeleteTaskPushNotificationConfigRequest& request) {
  impl_->Transact("DeleteTaskPushNotificationConfig", ToJson(request), false, {});
}

lf::a2a::v1::AgentCard Client::GetExtendedAgentCard(const lf::a2a::v1::GetExtendedAgentCardRequest& request) {
  lf::a2a::v1::AgentCard card;
  FromJson(impl_->Transact("GetExtendedAgentCard", ToJson(request), false, {}), &card);
  return card;
}

const lf::a2a::v1::AgentCard& Client::card() const { return impl_->card; }

void Client::Close() {
  if (!impl_) return;
  impl_->stub.reset();
  impl_->legacy_stub.reset();
  impl_->channel.reset();
}

}  // namespace a2a
