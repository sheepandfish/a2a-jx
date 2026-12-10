#include "compat.hpp"

#include "json.hpp"

#include <utility>

namespace a2a {
namespace {

json::Value StringValue(std::string text) { return json::JsonString(std::move(text)); }

std::string StateToV1(const std::string& state) {
  if (state == "submitted" || state == "TASK_STATE_SUBMITTED") return "TASK_STATE_SUBMITTED";
  if (state == "working" || state == "TASK_STATE_WORKING") return "TASK_STATE_WORKING";
  if (state == "completed" || state == "TASK_STATE_COMPLETED") return "TASK_STATE_COMPLETED";
  if (state == "canceled" || state == "cancelled" || state == "TASK_STATE_CANCELED" ||
      state == "TASK_STATE_CANCELLED") {
    return "TASK_STATE_CANCELED";
  }
  if (state == "failed" || state == "TASK_STATE_FAILED") return "TASK_STATE_FAILED";
  if (state == "input-required" || state == "TASK_STATE_INPUT_REQUIRED") {
    return "TASK_STATE_INPUT_REQUIRED";
  }
  if (state == "rejected" || state == "TASK_STATE_REJECTED") return "TASK_STATE_REJECTED";
  if (state == "auth-required" || state == "TASK_STATE_AUTH_REQUIRED") {
    return "TASK_STATE_AUTH_REQUIRED";
  }
  if (state == "unknown" || state == "TASK_STATE_UNSPECIFIED") return "TASK_STATE_UNSPECIFIED";
  return state;
}

std::string StateToPydantic(const std::string& state) {
  if (state == "TASK_STATE_SUBMITTED") return "submitted";
  if (state == "TASK_STATE_WORKING") return "working";
  if (state == "TASK_STATE_COMPLETED") return "completed";
  if (state == "TASK_STATE_CANCELED" || state == "TASK_STATE_CANCELLED") return "canceled";
  if (state == "TASK_STATE_FAILED") return "failed";
  if (state == "TASK_STATE_INPUT_REQUIRED") return "input-required";
  if (state == "TASK_STATE_REJECTED") return "rejected";
  if (state == "TASK_STATE_AUTH_REQUIRED") return "auth-required";
  if (state == "TASK_STATE_UNSPECIFIED") return "unknown";
  return state;
}

std::string RoleToV1(const std::string& role) {
  if (role == "user" || role == "ROLE_USER") return "ROLE_USER";
  if (role == "agent" || role == "ROLE_AGENT") return "ROLE_AGENT";
  return role;
}

std::string RoleToPydantic(const std::string& role) {
  if (role == "ROLE_USER" || role == "user") return "user";
  if (role == "ROLE_AGENT" || role == "agent") return "agent";
  return role;
}

json::Value PartToV1(json::Value part) {
  if (part.type != json::Value::Type::Object) return part;
  const std::string kind = json::JsonText(
      part.Find(json::JsonKey("kind")) ? *part.Find(json::JsonKey("kind")) : json::Value{});
  json::Value out;
  out.type = json::Value::Type::Object;
  if (kind == "text" || (kind.empty() && part.Find(json::JsonKey("text")))) {
    if (auto* text = part.Find(json::JsonKey("text"))) out.Set(json::JsonKey("text"), *text);
  } else if (kind == "file" || part.Find(json::JsonKey("file"))) {
    const json::Value* file = part.Find(json::JsonKey("file"));
    if (file && file->type == json::Value::Type::Object) {
      if (auto* bytes = file->Find(json::JsonKey("bytes"))) out.Set(json::JsonKey("raw"), *bytes);
      if (auto* raw = file->Find(json::JsonKey("fileWithBytes"))) out.Set(json::JsonKey("raw"), *raw);
      if (auto* uri = file->Find(json::JsonKey("uri"))) out.Set(json::JsonKey("url"), *uri);
      if (auto* uri = file->Find(json::JsonKey("fileWithUri"))) out.Set(json::JsonKey("url"), *uri);
      if (auto* mime = file->Find(json::JsonKey("mimeType"))) out.Set(json::JsonKey("mediaType"), *mime);
      if (auto* name = file->Find(json::JsonKey("name"))) out.Set(json::JsonKey("filename"), *name);
    }
  } else if (kind == "data" || part.Find(json::JsonKey("data"))) {
    if (auto* data = part.Find(json::JsonKey("data"))) {
      if (data->type == json::Value::Type::Object && data->Find(json::JsonKey("data")) &&
          data->object.size() == 1) {
        out.Set(json::JsonKey("data"), *data->Find(json::JsonKey("data")));
      } else {
        out.Set(json::JsonKey("data"), *data);
      }
    }
  } else {
    return part;
  }
  if (auto* metadata = part.Find(json::JsonKey("metadata"))) {
    out.Set(json::JsonKey("metadata"), *metadata);
  }
  if (auto* media = part.Find(json::JsonKey("mediaType"))) {
    out.Set(json::JsonKey("mediaType"), *media);
  }
  return out;
}

json::Value PartToPydantic(const json::Value& part) {
  if (part.type != json::Value::Type::Object) return part;
  if (part.Find(json::JsonKey("kind"))) return part;
  json::Value out;
  out.type = json::Value::Type::Object;
  if (auto* text = part.Find(json::JsonKey("text"))) {
    out.Set(json::JsonKey("kind"), StringValue("text"));
    out.Set(json::JsonKey("text"), *text);
  } else if (auto* raw = part.Find(json::JsonKey("raw"))) {
    json::Value file;
    file.type = json::Value::Type::Object;
    file.Set(json::JsonKey("bytes"), *raw);
    if (auto* media = part.Find(json::JsonKey("mediaType"))) file.Set(json::JsonKey("mimeType"), *media);
    if (auto* name = part.Find(json::JsonKey("filename"))) file.Set(json::JsonKey("name"), *name);
    out.Set(json::JsonKey("kind"), StringValue("file"));
    out.Set(json::JsonKey("file"), file);
  } else if (auto* url = part.Find(json::JsonKey("url"))) {
    json::Value file;
    file.type = json::Value::Type::Object;
    file.Set(json::JsonKey("uri"), *url);
    if (auto* media = part.Find(json::JsonKey("mediaType"))) file.Set(json::JsonKey("mimeType"), *media);
    if (auto* name = part.Find(json::JsonKey("filename"))) file.Set(json::JsonKey("name"), *name);
    out.Set(json::JsonKey("kind"), StringValue("file"));
    out.Set(json::JsonKey("file"), file);
  } else if (auto* data = part.Find(json::JsonKey("data"))) {
    out.Set(json::JsonKey("kind"), StringValue("data"));
    out.Set(json::JsonKey("data"), *data);
  } else {
    return part;
  }
  if (auto* metadata = part.Find(json::JsonKey("metadata"))) out.Set(json::JsonKey("metadata"), *metadata);
  return out;
}

void ConvertParts(json::Value& parts, bool to_v1) {
  if (parts.type != json::Value::Type::Array) return;
  for (auto& part : parts.array) part = to_v1 ? PartToV1(part) : PartToPydantic(part);
}

void Walk(json::Value& value, bool to_v1, bool pydantic) {
  if (value.type == json::Value::Type::Array) {
    for (auto& child : value.array) Walk(child, to_v1, pydantic);
    return;
  }
  if (value.type != json::Value::Type::Object) return;

  if (auto* role = value.Find(json::JsonKey("role"))) {
    // The v0.3 proto keeps enum names ("ROLE_USER"); only the pydantic
    // JSON-RPC flavor uses lowercase ("user").
    std::string mapped;
    if (to_v1 || !pydantic) mapped = RoleToV1(json::JsonText(*role));
    else mapped = RoleToPydantic(json::JsonText(*role));
    *role = StringValue(mapped);
  }
  if (auto* state = value.Find(json::JsonKey("state"))) {
    std::string mapped = to_v1 ? StateToV1(json::JsonText(*state)) : StateToPydantic(json::JsonText(*state));
    if (!to_v1 && !pydantic && mapped == "canceled") mapped = "TASK_STATE_CANCELLED";
    if (!to_v1 && !pydantic && json::JsonText(*state).rfind("TASK_STATE_", 0) == 0 &&
        json::JsonText(*state) != "TASK_STATE_CANCELED") {
      mapped = json::JsonText(*state);
    }
    if (!to_v1 && !pydantic && json::JsonText(*state) == "TASK_STATE_CANCELED") {
      mapped = "TASK_STATE_CANCELLED";
    }
    *state = StringValue(mapped);
  }
  if (to_v1) {
    if (!value.Find(json::JsonKey("parts"))) {
      if (auto* content = value.Find(json::JsonKey("content"))) {
        if (content->type == json::Value::Type::Array) {
          value.Set(json::JsonKey("parts"), *content);
          value.Erase(json::JsonKey("content"));
        }
      }
    }
    if (auto* parts = value.Find(json::JsonKey("parts"))) ConvertParts(*parts, true);
    if (auto* blocking = value.Find(json::JsonKey("blocking"))) {
      json::Value immediate;
      immediate.type = json::Value::Type::Bool;
      immediate.b = !(blocking->type == json::Value::Type::Bool && blocking->b);
      value.Set(json::JsonKey("returnImmediately"), immediate);
      value.Erase(json::JsonKey("blocking"));
    }
    if (auto* push = value.Find(json::JsonKey("pushNotification"))) {
      value.Set(json::JsonKey("taskPushNotificationConfig"), *push);
      value.Erase(json::JsonKey("pushNotification"));
    } else if (auto* push = value.Find(json::JsonKey("pushNotificationConfig"))) {
      // Only the set-params shape ({taskId, pushNotificationConfig})
      // flattens into the v1 TaskPushNotificationConfig; elsewhere (e.g. the
      // SendMessage configuration) the key is simply renamed.
      if (value.Find(json::JsonKey("taskId")) && !value.Find(json::JsonKey("url"))) {
        json::Value flat = *push;
        flat.Set(json::JsonKey("taskId"), *value.Find(json::JsonKey("taskId")));
        if (auto* id = value.Find(json::JsonKey("configId"))) flat.Set(json::JsonKey("id"), *id);
        value = flat;
      } else {
        value.Set(json::JsonKey("taskPushNotificationConfig"), *push);
        value.Erase(json::JsonKey("pushNotificationConfig"));
      }
    }
  } else {
    if (pydantic) {
      if (auto* parts = value.Find(json::JsonKey("parts"))) ConvertParts(*parts, false);
    }
    if (auto* immediate = value.Find(json::JsonKey("returnImmediately"))) {
      json::Value blocking;
      blocking.type = json::Value::Type::Bool;
      blocking.b = !(immediate->type == json::Value::Type::Bool && immediate->b);
      value.Set(json::JsonKey("blocking"), blocking);
      value.Erase(json::JsonKey("returnImmediately"));
    }
    if (auto* push = value.Find(json::JsonKey("taskPushNotificationConfig"))) {
      value.Set(json::JsonKey(pydantic ? "pushNotificationConfig" : "pushNotification"), *push);
      value.Erase(json::JsonKey("taskPushNotificationConfig"));
    }
    if (!pydantic && !value.Find(json::JsonKey("artifactId")) &&
        (value.Find(json::JsonKey("messageId")) || value.Find(json::JsonKey("role")))) {
      if (auto* parts = value.Find(json::JsonKey("parts"))) {
        value.Set(json::JsonKey("content"), *parts);
        value.Erase(json::JsonKey("parts"));
      }
    }
  }
  for (auto& entry : value.object) Walk(entry.second, to_v1, pydantic);
}

void ApplyResourceNames(json::Value& value) {
  if (value.type != json::Value::Type::Object) return;
  if (auto* name = value.Find(json::JsonKey("name"))) {
    const std::string text = json::JsonText(*name);
    const std::string marker = "/pushNotificationConfigs/";
    const auto pos = text.find(marker);
    if (text.rfind("tasks/", 0) == 0 && pos != std::string::npos) {
      value.Set(json::JsonKey("taskId"), StringValue(text.substr(6, pos - 6)));
      value.Set(json::JsonKey("id"), StringValue(text.substr(pos + marker.size())));
    } else if (text.rfind("tasks/", 0) == 0) {
      value.Set(json::JsonKey("id"), StringValue(text.substr(6)));
    }
  }
  if (auto* parent = value.Find(json::JsonKey("parent"))) {
    const std::string text = json::JsonText(*parent);
    if (text.rfind("tasks/", 0) == 0) {
      value.Set(json::JsonKey("taskId"), StringValue(text.substr(6)));
    }
  }
  if (auto* config = value.Find(json::JsonKey("config"))) {
    if (config->type == json::Value::Type::Object && !value.Find(json::JsonKey("url"))) {
      json::Value flat = *config;
      if (auto* task_id = value.Find(json::JsonKey("taskId"))) flat.Set(json::JsonKey("taskId"), *task_id);
      if (auto* id = value.Find(json::JsonKey("configId"))) flat.Set(json::JsonKey("id"), *id);
      value = std::move(flat);
    }
  }
}

json::Value UnwrapPayload(json::Value value) {
  if (value.type != json::Value::Type::Object) return value;
  if (auto* task = value.Find(json::JsonKey("task"))) return *task;
  if (auto* message = value.Find(json::JsonKey("message"))) return *message;
  if (auto* status = value.Find(json::JsonKey("statusUpdate"))) return *status;
  if (auto* artifact = value.Find(json::JsonKey("artifactUpdate"))) return *artifact;
  return value;
}

json::Value WrapPayload(const std::string& v1_method, json::Value value) {
  if (v1_method != "SendMessage" && v1_method != "SendStreamingMessage") return value;
  if (value.type != json::Value::Type::Object) return value;
  if (value.Find(json::JsonKey("task")) || value.Find(json::JsonKey("message")) ||
      value.Find(json::JsonKey("statusUpdate")) || value.Find(json::JsonKey("artifactUpdate"))) {
    return value;
  }
  json::Value wrapped;
  wrapped.type = json::Value::Type::Object;
  if (value.Find(json::JsonKey("role")) || value.Find(json::JsonKey("parts")) ||
      value.Find(json::JsonKey("kind"))) {
    wrapped.Set(json::JsonKey("message"), std::move(value));
  } else {
    wrapped.Set(json::JsonKey("task"), std::move(value));
  }
  return wrapped;
}

}  // namespace

bool IsV03Method(const std::string& method) { return !V03MethodToV1(method).empty(); }

std::string V03MethodToV1(const std::string& method) {
  if (method == "message/send") return "SendMessage";
  if (method == "message/stream") return "SendStreamingMessage";
  if (method == "tasks/get") return "GetTask";
  if (method == "tasks/cancel") return "CancelTask";
  if (method == "tasks/pushNotificationConfig/set") return "CreateTaskPushNotificationConfig";
  if (method == "tasks/pushNotificationConfig/get") return "GetTaskPushNotificationConfig";
  if (method == "tasks/pushNotificationConfig/list") return "ListTaskPushNotificationConfigs";
  if (method == "tasks/pushNotificationConfig/delete") return "DeleteTaskPushNotificationConfig";
  if (method == "tasks/resubscribe") return "SubscribeToTask";
  if (method == "agent/getAuthenticatedExtendedCard") return "GetExtendedAgentCard";
  return {};
}

std::string V1MethodToV03(const std::string& method) {
  if (method == "SendMessage") return "message/send";
  if (method == "SendStreamingMessage") return "message/stream";
  if (method == "GetTask") return "tasks/get";
  if (method == "CancelTask") return "tasks/cancel";
  if (method == "CreateTaskPushNotificationConfig") return "tasks/pushNotificationConfig/set";
  if (method == "GetTaskPushNotificationConfig") return "tasks/pushNotificationConfig/get";
  if (method == "ListTaskPushNotificationConfigs") return "tasks/pushNotificationConfig/list";
  if (method == "DeleteTaskPushNotificationConfig") return "tasks/pushNotificationConfig/delete";
  if (method == "SubscribeToTask") return "tasks/resubscribe";
  if (method == "GetExtendedAgentCard") return "agent/getAuthenticatedExtendedCard";
  return method;
}

bool V03MethodStreams(const std::string& method) {
  return method == "message/stream" || method == "tasks/resubscribe";
}

std::string V03ParamsToV1Json(const std::string& v1_method, const std::string& params_json) {
  json::Value value = params_json.empty() ? json::Value{} : json::Parse(params_json);
  if (value.type == json::Value::Type::Null) value.type = json::Value::Type::Object;
  Walk(value, true, false);
  ApplyResourceNames(value);
  if (v1_method == "GetExtendedAgentCard" && value.type != json::Value::Type::Object) {
    value.type = json::Value::Type::Object;
  }
  return json::Stringify(value);
}

std::string V1RequestToV03Params(const std::string&, const std::string& request_json) {
  json::Value value = json::Parse(request_json);
  Walk(value, false, true);
  return json::Stringify(value);
}

std::string V1RequestToV03ProtoJson(const std::string& request_json) {
  json::Value value = json::Parse(request_json);
  Walk(value, false, false);
  return json::Stringify(value);
}

std::string V1ResultToV03JsonRpc(const std::string& v03_method, const std::string& v1_json) {
  if (v1_json.empty()) return "null";
  json::Value value = json::Parse(v1_json);
  if (v03_method == "message/send" || v03_method == "message/stream" ||
      v03_method == "tasks/resubscribe") {
    value = UnwrapPayload(std::move(value));
  }
  Walk(value, false, true);
  return json::Stringify(value);
}

std::string V03JsonRpcResultToV1(const std::string& v1_method, const std::string& result_json) {
  json::Value value = json::Parse(result_json);
  Walk(value, true, false);
  value = WrapPayload(v1_method, std::move(value));
  return json::Stringify(value);
}

std::string V1ResultToV03ProtoJson(const std::string& v1_json) {
  json::Value value = json::Parse(v1_json);
  Walk(value, false, false);
  return json::Stringify(value);
}

}  // namespace a2a
