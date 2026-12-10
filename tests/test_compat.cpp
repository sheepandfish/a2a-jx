// v0.3 <-> v1.0 translation layer tests (src/compat.cpp), mirroring
// a2a-python tests/utils/test_proto_utils.py and the 0.3 conversion tests.
#include "compat.hpp"

#include "json.hpp"
#include "test_framework.hpp"

namespace json = a2a::json;
using a2atest::Expect;

namespace {

std::string Str(const json::Value& doc, const std::string& key) {
  const json::Value* value = doc.Find(json::JsonKey(key));
  return value ? json::JsonText(*value) : std::string();
}

bool Truthy(const json::Value& doc, const std::string& key) {
  const json::Value* value = doc.Find(json::JsonKey(key));
  return value && value->type == json::Value::Type::Bool && value->b;
}

void TestMethodMaps() {
  const std::pair<const char*, const char*> methods[] = {
      {"message/send", "SendMessage"},
      {"message/stream", "SendStreamingMessage"},
      {"tasks/get", "GetTask"},
      {"tasks/cancel", "CancelTask"},
      {"tasks/pushNotificationConfig/set", "CreateTaskPushNotificationConfig"},
      {"tasks/pushNotificationConfig/get", "GetTaskPushNotificationConfig"},
      {"tasks/pushNotificationConfig/list", "ListTaskPushNotificationConfigs"},
      {"tasks/pushNotificationConfig/delete", "DeleteTaskPushNotificationConfig"},
      {"tasks/resubscribe", "SubscribeToTask"},
      {"agent/getAuthenticatedExtendedCard", "GetExtendedAgentCard"},
  };
  for (const auto& [v03, v1] : methods) {
    Expect(a2a::V03MethodToV1(v03) == v1, std::string("v0.3->v1 ") + v03);
    Expect(a2a::V1MethodToV03(v1) == v03, std::string("v1->v0.3 ") + v1);
    Expect(a2a::IsV03Method(v03), std::string("IsV03Method ") + v03);
  }
  Expect(!a2a::IsV03Method("SendMessage"), "v1 name is not a v0.3 method");
  Expect(!a2a::IsV03Method("unknown/method"), "unknown method rejected");
  Expect(a2a::V03MethodToV1("unknown/method").empty(), "unknown v0.3 maps to empty");
  Expect(a2a::V1MethodToV03("Unknown") == "Unknown", "unknown v1 passes through");

  Expect(a2a::V03MethodStreams("message/stream"), "message/stream streams");
  Expect(a2a::V03MethodStreams("tasks/resubscribe"), "tasks/resubscribe streams");
  Expect(!a2a::V03MethodStreams("message/send"), "message/send does not stream");
  Expect(!a2a::V03MethodStreams("tasks/get"), "tasks/get does not stream");
}

void TestParamsToV1() {
  // Roles and parts: pydantic flavor becomes v1 proto JSON.
  const json::Value send = json::Parse(a2a::V03ParamsToV1Json(
      "SendMessage",
      R"({"message":{"role":"user","messageId":"m1","parts":[)"
      R"({"kind":"text","text":"hi"},)"
      R"({"kind":"file","file":{"bytes":"QUJD","mimeType":"text/plain","name":"a.txt"}},)"
      R"({"kind":"file","file":{"uri":"https://f","mimeType":"image/png"}},)"
      R"({"kind":"data","data":{"k":1}}]},)"
      R"("configuration":{"blocking":false,"acceptedOutputModes":["text/plain"],)"
      R"("pushNotificationConfig":{"url":"https://push","token":"t"}}})"));
  const json::Value& message = *send.Find(json::JsonKey("message"));
  Expect(Str(message, "role") == "ROLE_USER", "role user -> ROLE_USER");
  const auto& parts = message.Find(json::JsonKey("parts"))->array;
  Expect(json::JsonText(*parts[0].Find(json::JsonKey("text"))) == "hi", "text part kept");
  Expect(json::JsonText(*parts[1].Find(json::JsonKey("raw"))) == "QUJD", "file bytes -> raw");
  Expect(json::JsonText(*parts[1].Find(json::JsonKey("mediaType"))) == "text/plain",
         "mimeType -> mediaType");
  Expect(json::JsonText(*parts[1].Find(json::JsonKey("filename"))) == "a.txt", "name -> filename");
  Expect(json::JsonText(*parts[2].Find(json::JsonKey("url"))) == "https://f", "uri -> url");
  Expect(parts[2].Find(json::JsonKey("mediaType")) != nullptr, "uri part keeps mediaType");
  Expect(parts[3].Find(json::JsonKey("data"))->Find(json::JsonKey("k"))->i == 1,
         "data part unwrapped");

  // The send configuration is renamed, not flattened: other fields survive.
  const json::Value& config = *send.Find(json::JsonKey("configuration"));
  Expect(Truthy(config, "returnImmediately"), "blocking:false -> returnImmediately:true");
  Expect(config.Find(json::JsonKey("acceptedOutputModes"))->array.size() == 1,
         "acceptedOutputModes survives the rename");
  Expect(config.Find(json::JsonKey("taskPushNotificationConfig")) != nullptr,
         "pushNotificationConfig -> taskPushNotificationConfig");
  Expect(Str(*config.Find(json::JsonKey("taskPushNotificationConfig")), "token") == "t",
         "push token kept");

  // blocking:true -> returnImmediately:false.
  const json::Value blocking = json::Parse(a2a::V03ParamsToV1Json(
      "SendMessage", R"({"message":{"role":"user","parts":[]},"configuration":{"blocking":true}})"));
  const json::Value* immediate = blocking.Find(json::JsonKey("configuration"))
                                     ->Find(json::JsonKey("returnImmediately"));
  Expect(immediate && immediate->type == json::Value::Type::Bool && !immediate->b,
         "blocking:true -> returnImmediately:false");

  // v0.3 proto message flavor uses "content" instead of "parts".
  const json::Value content = json::Parse(a2a::V03ParamsToV1Json(
      "SendMessage", R"({"message":{"role":"user","content":[{"text":"yo"}]}})"));
  Expect(json::JsonText(*content.Find(json::JsonKey("message"))
                            ->Find(json::JsonKey("parts"))
                            ->array.at(0)
                            .Find(json::JsonKey("text"))) == "yo",
         "content -> parts");

  // Resource names flatten into ids.
  const json::Value get = json::Parse(a2a::V03ParamsToV1Json("GetTask", R"({"name":"tasks/t-1"})"));
  Expect(Str(get, "id") == "t-1", "tasks/{id} -> id");
  const json::Value resub = json::Parse(a2a::V03ParamsToV1Json("SubscribeToTask", R"({"name":"tasks/t-2"})"));
  Expect(Str(resub, "id") == "t-2", "resubscribe name -> id");

  // Push config set flattens the nested config into the v1 request.
  const json::Value set = json::Parse(a2a::V03ParamsToV1Json(
      "CreateTaskPushNotificationConfig",
      R"({"taskId":"t-3","pushNotificationConfig":{"url":"https://p","token":"tok",)"
      R"("authentication":{"scheme":"Bearer","credentials":"c"}}})"));
  Expect(Str(set, "taskId") == "t-3" && Str(set, "url") == "https://p" && Str(set, "token") == "tok",
         "set params flatten");
  Expect(Str(*set.Find(json::JsonKey("authentication")), "scheme") == "Bearer", "auth kept");

  // Push config get/delete use resource names.
  const json::Value get_push = json::Parse(a2a::V03ParamsToV1Json(
      "GetTaskPushNotificationConfig", R"({"name":"tasks/t-4/pushNotificationConfigs/c-9"})"));
  Expect(Str(get_push, "taskId") == "t-4" && Str(get_push, "id") == "c-9",
         "push config resource name split");

  // Task state names map to v1 enums (cancel results are bare tasks in v1).
  const json::Value cancel =
      json::Parse(a2a::V03JsonRpcResultToV1("CancelTask", R"({"id":"t","status":{"state":"cancelled"}})"));
  Expect(Str(*cancel.Find(json::JsonKey("status")), "state") == "TASK_STATE_CANCELED",
         "cancelled -> TASK_STATE_CANCELED");

  // Empty params stay an object.
  Expect(a2a::V03ParamsToV1Json("GetExtendedAgentCard", "") == "{}", "empty params become object");
}

void TestRequestsToV03() {
  // Pydantic (JSON-RPC) flavor.
  const json::Value back = json::Parse(a2a::V1RequestToV03Params(
      "SendMessage",
      R"({"message":{"role":"ROLE_USER","parts":[{"text":"hi"},{"raw":"QUJD","mediaType":"text/plain"},)"
      R"({"url":"https://f"},{"data":{"k":1}}]},)"
      R"("configuration":{"returnImmediately":true,)"
      R"("taskPushNotificationConfig":{"url":"https://p"}}})"));
  const json::Value& message = *back.Find(json::JsonKey("message"));
  Expect(Str(message, "role") == "user", "ROLE_USER -> user");
  const auto& parts = message.Find(json::JsonKey("parts"))->array;
  Expect(Str(parts[0], "kind") == "text", "text part gains kind");
  Expect(Str(parts[1], "kind") == "file" &&
             json::JsonText(*parts[1].Find(json::JsonKey("file"))->Find(json::JsonKey("bytes"))) ==
                 "QUJD",
         "raw -> file.bytes");
  Expect(json::JsonText(*parts[2].Find(json::JsonKey("file"))->Find(json::JsonKey("uri"))) ==
             "https://f",
         "url -> file.uri");
  Expect(Str(parts[3], "kind") == "data", "data part gains kind");
  Expect(Truthy(*back.Find(json::JsonKey("configuration")), "blocking") == false,
         "returnImmediately:true -> blocking:false");
  Expect(back.Find(json::JsonKey("configuration"))
                 ->Find(json::JsonKey("pushNotificationConfig")) != nullptr,
         "taskPushNotificationConfig -> pushNotificationConfig");

  // Proto (gRPC) flavor: enum names and content are preserved.
  const json::Value proto = json::Parse(a2a::V1RequestToV03ProtoJson(
      R"({"message":{"role":"ROLE_USER","parts":[{"text":"hi"}]},)"
      R"("configuration":{"returnImmediately":false}})"));
  const json::Value& proto_message = *proto.Find(json::JsonKey("message"));
  Expect(Str(proto_message, "role") == "ROLE_USER", "proto flavor keeps ROLE_USER");
  Expect(proto_message.Find(json::JsonKey("content")) != nullptr, "proto flavor parts -> content");
  Expect(proto_message.Find(json::JsonKey("parts")) == nullptr, "parts removed");
  Expect(Truthy(*proto.Find(json::JsonKey("configuration")), "blocking"),
         "returnImmediately:false -> blocking:true");

  // Proto flavor task states keep enum names, with the CANCELLED spelling.
  const json::Value task = json::Parse(a2a::V1ResultToV03ProtoJson(
      R"({"id":"t","status":{"state":"TASK_STATE_CANCELED"}})"));
  Expect(Str(*task.Find(json::JsonKey("status")), "state") == "TASK_STATE_CANCELLED",
         "CANCELED -> CANCELLED for v0.3 proto");
  const json::Value working = json::Parse(a2a::V1ResultToV03ProtoJson(
      R"({"id":"t","status":{"state":"TASK_STATE_WORKING"}})"));
  Expect(Str(*working.Find(json::JsonKey("status")), "state") == "TASK_STATE_WORKING",
         "other states keep enum names");
}

void TestResultWrapping() {
  // v1 SendMessage results wrap the payload in task/message.
  const json::Value wrapped_message = json::Parse(
      a2a::V03JsonRpcResultToV1("SendMessage", R"({"role":"agent","parts":[{"kind":"text","text":"ok"}]})"));
  Expect(wrapped_message.Find(json::JsonKey("message")) != nullptr, "bare message wrapped");
  Expect(Str(*wrapped_message.Find(json::JsonKey("message")), "role") == "ROLE_AGENT",
         "wrapped message role mapped");
  const json::Value wrapped_task = json::Parse(
      a2a::V03JsonRpcResultToV1("SendMessage", R"({"id":"t","status":{"state":"working"}})"));
  Expect(wrapped_task.Find(json::JsonKey("task")) != nullptr, "bare task wrapped");
  Expect(Str(*wrapped_task.Find(json::JsonKey("task"))->Find(json::JsonKey("status")), "state") ==
             "TASK_STATE_WORKING",
         "wrapped task state mapped");
  // Non-send methods are not wrapped.
  const json::Value bare = json::Parse(
      a2a::V03JsonRpcResultToV1("GetTask", R"({"id":"t","status":{"state":"completed"}})"));
  Expect(bare.Find(json::JsonKey("task")) == nullptr && Str(bare, "id") == "t",
         "tasks/get result not wrapped");

  // Streaming payloads that are already wrapped pass through untouched.
  const json::Value already = json::Parse(a2a::V03JsonRpcResultToV1(
      "SendStreamingMessage", R"({"statusUpdate":{"taskId":"t","status":{"state":"working"}}})"));
  Expect(already.Find(json::JsonKey("statusUpdate")) != nullptr, "statusUpdate passes through");

  // v1 -> v0.3 unwraps send payloads.
  const json::Value unwrapped = json::Parse(a2a::V1ResultToV03JsonRpc(
      "message/send", R"({"message":{"role":"ROLE_AGENT","parts":[{"text":"ok"}]}})"));
  Expect(Str(unwrapped, "role") == "agent", "message unwrapped with pydantic role");
  Expect(json::JsonText(*unwrapped.Find(json::JsonKey("parts"))->array.at(0).Find(
             json::JsonKey("kind"))) == "text",
         "unwrapped part regains kind");
  const json::Value unwrapped_task = json::Parse(a2a::V1ResultToV03JsonRpc(
      "message/send", R"({"task":{"id":"t","status":{"state":"TASK_STATE_COMPLETED"}}})"));
  Expect(Str(*unwrapped_task.Find(json::JsonKey("status")), "state") == "completed",
         "task unwrapped with pydantic state");
  Expect(a2a::V1ResultToV03JsonRpc("message/send", "") == "null", "empty result -> null");
}

}  // namespace

void TestCompat() {
  TestMethodMaps();
  TestParamsToV1();
  TestRequestsToV03();
  TestResultWrapping();
}
