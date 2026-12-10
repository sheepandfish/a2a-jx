// Client tests: transport selection from the agent card (mirrors a2a-python
// tests/client/test_client_factory.py) and the JSON-RPC / HTTP+JSON wire
// behavior observed by a capture server (version header, legacy method names,
// error mapping, SSE frames).
#include "a2a/client.hpp"

#include <string>
#include <vector>

#include "test_framework.hpp"
#include "test_helpers.hpp"

namespace {

using a2atest::CaptureServer;
using a2atest::Expect;
using a2atest::ExpectThrows;
using a2atest::ExpectThrowsWith;

struct Iface {
  std::string url;
  std::string binding;
  std::string version;
};

lf::a2a::v1::AgentCard CardWith(std::initializer_list<Iface> ifaces) {
  lf::a2a::v1::AgentCard card = a2atest::MakeTestCard();
  card.clear_supported_interfaces();
  for (const auto& iface : ifaces) {
    auto* item = card.add_supported_interfaces();
    item->set_url(iface.url);
    item->set_protocol_binding(iface.binding);
    item->set_protocol_version(iface.version);
  }
  return card;
}

void TestSelectionMatrix() {
  const std::string dead = "http://127.0.0.1:1";
  // Server preference: the card order decides, regardless of binding order in
  // the client config. Proven by which capture server receives the call.
  {
    CaptureServer first;
    first.Respond("POST", R"(/rpc)", 404,
                  R"({"code":5,"message":"nope","details":[{"reason":"TASK_NOT_FOUND"}]})");
    first.Start();
    a2a::ClientConfig config;
    config.supported_protocol_bindings = {"GRPC", "JSONRPC", "HTTP+JSON"};
    auto client = a2a::Client::Create(
        CardWith({{first.BaseUrl() + "/rpc", "JSONRPC", "1.0"}, {dead, "GRPC", "1.0"}}), config);
    lf::a2a::v1::GetTaskRequest request;
    request.set_id("x");
    ExpectThrows<a2a::TaskNotFoundError>([&] { client->GetTask(request); },
                                       "first card interface used");
    Expect(first.Requests().size() == 1, "server preference picks the first card interface");
  }
  // Client preference: the config order decides.
  {
    a2a::ClientConfig config;
    config.supported_protocol_bindings = {"HTTP+JSON", "JSONRPC"};
    config.use_client_preference = true;
    CaptureServer server;
    server.Respond("GET", R"(/tasks/x)", 404,
                   R"({"code":5,"message":"nope","details":[{"reason":"TASK_NOT_FOUND"}]})");
    server.Start();
    auto client = a2a::Client::Create(
        CardWith({{dead + "/rpc", "JSONRPC", "1.0"}, {server.BaseUrl(), "HTTP+JSON", "1.0"}}),
        config);
    lf::a2a::v1::GetTaskRequest request;
    request.set_id("x");
    ExpectThrows<a2a::TaskNotFoundError>([&] { client->GetTask(request); },
                                       "client preference picks HTTP+JSON first");
    Expect(server.Requests().size() == 1, "HTTP+JSON interface was used");
  }
  // Version priority within one binding: exact 1.0 > newer > 0.3 > unversioned.
  {
    CaptureServer exact, newer, legacy, plain;
    exact.Respond("GET", R"(.*)", 500, "{}");
    newer.Respond("GET", R"(.*)", 500, "{}");
    legacy.Respond("GET", R"(.*)", 500, "{}");
    plain.Respond("GET", R"(.*)", 500, "{}");
    exact.Start();
    newer.Start();
    legacy.Start();
    plain.Start();
    a2a::ClientConfig rest_only;
    rest_only.supported_protocol_bindings = {"HTTP+JSON"};

    auto picks = [&](std::initializer_list<Iface> ifaces) {
      auto client = a2a::Client::Create(CardWith(ifaces), rest_only);
      lf::a2a::v1::GetTaskRequest request;
      request.set_id("x");
      try {
        client->GetTask(request);
      } catch (const std::exception&) {
      }
    };
    // Exact 1.0 beats 0.3 and unversioned; "1.0.0" counts as 1.0.
    picks({{legacy.BaseUrl(), "HTTP+JSON", "0.3"},
           {exact.BaseUrl(), "HTTP+JSON", "1.0.0"},
           {plain.BaseUrl(), "HTTP+JSON", ""}});
    Expect(exact.Requests().size() == 1 && legacy.Requests().empty() &&
               plain.Requests().empty(),
           "exact 1.0 (incl. patch) wins");
    // Newer (1.1.0) beats 0.3 and unversioned when no 1.0 exists.
    picks({{legacy.BaseUrl(), "HTTP+JSON", "0.3"},
           {newer.BaseUrl(), "HTTP+JSON", "1.1.0"},
           {plain.BaseUrl(), "HTTP+JSON", ""}});
    Expect(newer.Requests().size() == 1, "newer beats legacy and unversioned");
    // Legacy 0.3 beats unversioned.
    picks({{plain.BaseUrl(), "HTTP+JSON", ""}, {legacy.BaseUrl(), "HTTP+JSON", "0.3"}});
    Expect(legacy.Requests().size() == 1, "legacy beats unversioned");
    // Unversioned is the last resort but still usable.
    picks({{plain.BaseUrl(), "HTTP+JSON", ""}});
    Expect(plain.Requests().size() == 1, "unversioned is the fallback");
  }
  // Empty bindings mean JSONRPC only: a card without JSONRPC has no match.
  {
    a2a::ClientConfig config;
    ExpectThrowsWith<a2a::InvalidParamsError>(
        [&] { a2a::Client::Create(CardWith({{dead, "GRPC", "1.0"}}), config); },
        "no compatible transports", "empty bindings default to JSONRPC-only");
    // A gRPC-only card is selected when GRPC is allowed (no call needed).
    config.supported_protocol_bindings = {"GRPC"};
    auto client = a2a::Client::Create(CardWith({{dead, "GRPC", "1.0"}}), config);
    Expect(client != nullptr, "gRPC interface selectable");
  }
  // A legacy-only card still works.
  {
    a2a::ClientConfig config;
    config.supported_protocol_bindings = {"JSONRPC"};
    auto client = a2a::Client::Create(CardWith({{dead, "JSONRPC", "0.3"}}), config);
    Expect(client != nullptr, "legacy-only card accepted");
  }
}

lf::a2a::v1::AgentCard RpcCard(const std::string& url, const std::string& version) {
  return CardWith({{url, "JSONRPC", version}});
}

lf::a2a::v1::GetTaskRequest GetX() {
  lf::a2a::v1::GetTaskRequest request;
  request.set_id("x");
  return request;
}

void TestVersionHeaderAndMethodNames() {
  CaptureServer server;
  server.Respond("POST", R"(/rpc)", 200,
                 R"({"jsonrpc":"2.0","id":"1","result":{"id":"x","status":{"state":"TASK_STATE_COMPLETED"}}})");
  server.Respond("POST", R"(/legacy)", 200,
                 R"({"jsonrpc":"2.0","id":"1","result":{"id":"x","status":{"state":"completed"}}})");
  server.Start();

  // v1.0 client: header 1.0, method name GetTask.
  auto modern = a2a::Client::Create(RpcCard(server.BaseUrl() + "/rpc", "1.0"), {});
  const auto task = modern->GetTask(GetX());
  Expect(task.status().state() == lf::a2a::v1::TASK_STATE_COMPLETED, "v1 result parsed");

  // v0.3 client: header 0.3, wire method tasks/get, pydantic result mapped.
  a2a::ClientConfig legacy_config;
  legacy_config.supported_protocol_bindings = {"JSONRPC"};
  auto legacy = a2a::Client::Create(RpcCard(server.BaseUrl() + "/legacy", "0.3"), legacy_config);
  const auto old = legacy->GetTask(GetX());
  Expect(old.status().state() == lf::a2a::v1::TASK_STATE_COMPLETED,
         "v0.3 result mapped to v1 enum");

  const auto requests = server.Requests();
  Expect(requests.size() == 2, "both calls captured");
  Expect(requests[0].Header("A2A-Version") == "1.0", "v1 client sends A2A-Version 1.0");
  Expect(requests[0].body.find("\"method\":\"GetTask\"") != std::string::npos,
         "v1 wire method name");
  Expect(requests[1].Header("A2A-Version") == "0.3", "legacy client sends A2A-Version 0.3");
  Expect(requests[1].body.find("\"method\":\"tasks/get\"") != std::string::npos,
         "legacy wire method name");
  Expect(requests[0].Header("Content-Type").find("application/json") != std::string::npos,
         "json content type");
}

void TestLegacySendConversion() {
  CaptureServer server;
  server.Respond("POST", R"(/legacy)", 200,
                 R"({"jsonrpc":"2.0","id":"1","result":{"role":"agent","parts":[{"kind":"text","text":"ok"}]}})");
  server.Start();
  a2a::ClientConfig config;
  config.streaming = false;
  config.supported_protocol_bindings = {"JSONRPC"};
  auto client = a2a::Client::Create(RpcCard(server.BaseUrl() + "/legacy", "0.3"), config);
  lf::a2a::v1::SendMessageRequest request;
  request.mutable_message()->set_role(lf::a2a::v1::ROLE_USER);
  request.mutable_message()->add_parts()->set_text("ping");
  std::string text;
  int events = 0;
  client->SendMessage(request, [&](const lf::a2a::v1::StreamResponse& event) {
    ++events;
    if (event.has_message()) text = event.message().parts(0).text();
    return true;
  });
  Expect(events == 1, "unary send delivers one event");
  Expect(text == "ok", "legacy message converted");
  const auto captured = server.Requests().at(0);
  Expect(captured.body.find("\"method\":\"message/send\"") != std::string::npos,
         "legacy send method");
  Expect(captured.body.find("\"role\":\"user\"") != std::string::npos,
         "role converted to pydantic form");
  Expect(captured.body.find("\"kind\":\"text\"") != std::string::npos, "part converted");
}

void TestErrorMapping() {
  CaptureServer server;
  // JSON-RPC errors: reason from data, falling back to the code.
  server.Respond("POST", R"(/not-found)", 200,
                 R"({"jsonrpc":"2.0","id":"1","error":{"code":-32001,"message":"Task x not found","data":{"reason":"TASK_NOT_FOUND"}}})");
  server.Respond("POST", R"(/code-only)", 200,
                 R"({"jsonrpc":"2.0","id":"1","error":{"code":-32602,"message":"bad params"}})");
  server.Respond("POST", R"(/parse)", 200,
                 R"({"jsonrpc":"2.0","id":"1","error":{"code":-32700,"message":"parse error"}})");
  server.Respond("POST", R"(/no-method)", 200,
                 R"({"jsonrpc":"2.0","id":"1","error":{"code":-32601,"message":"no method"}})");
  server.Respond("POST", R"(/bad-request)", 200,
                 R"({"jsonrpc":"2.0","id":"1","error":{"code":-32600,"message":"bad request"}})");
  server.Respond("POST", R"(/bad-version)", 200,
                 R"({"jsonrpc":"2.0","id":"1","error":{"code":-32009,"message":"version"}})");
  server.Respond("POST", R"(/unsupported)", 200,
                 R"({"jsonrpc":"2.0","id":"1","error":{"code":-32004,"message":"nope"}})");
  server.Respond("POST", R"(/unknown-code)", 200,
                 R"({"jsonrpc":"2.0","id":"1","error":{"code":-32099,"message":"weird"}})");
  // REST errors: HTTP status + google.rpc.Status body.
  server.Respond("GET", R"(/tasks/missing)", 404,
                 R"({"code":5,"message":"Task missing not found","details":[{"@type":"type.googleapis.com/google.rpc.ErrorInfo","reason":"TASK_NOT_FOUND","domain":"a2a-protocol.org"}]})");
  server.Respond("GET", R"(/tasks/broken)", 500, "proxy exploded");
  server.Start();

  auto expect_error = [&](const std::string& path, auto fn) {
    fn(a2a::Client::Create(RpcCard(server.BaseUrl() + path, "1.0"), {}));
  };
  expect_error("/not-found", [](auto client) {
    ExpectThrows<a2a::TaskNotFoundError>([&] { client->GetTask(GetX()); }, "reason from error.data");
  });
  expect_error("/code-only", [](auto client) {
    ExpectThrows<a2a::InvalidParamsError>([&] { client->GetTask(GetX()); },
                                          "code fallback without data");
  });
  expect_error("/parse", [](auto client) {
    ExpectThrows<a2a::JsonParseError>([&] { client->GetTask(GetX()); }, "-32700");
  });
  expect_error("/no-method", [](auto client) {
    ExpectThrows<a2a::MethodNotFoundError>([&] { client->GetTask(GetX()); }, "-32601");
  });
  expect_error("/bad-request", [](auto client) {
    ExpectThrows<a2a::InvalidRequestError>([&] { client->GetTask(GetX()); }, "-32600");
  });
  expect_error("/bad-version", [](auto client) {
    ExpectThrows<a2a::VersionNotSupportedError>([&] { client->GetTask(GetX()); }, "-32009");
  });
  expect_error("/unsupported", [](auto client) {
    ExpectThrows<a2a::UnsupportedOperationError>([&] { client->GetTask(GetX()); }, "-32004");
  });
  expect_error("/unknown-code", [](auto client) {
    ExpectThrows<a2a::InternalError>([&] { client->GetTask(GetX()); },
                                     "unknown code maps to internal");
  });

  // REST binding: status body reason wins; junk bodies become InternalError.
  a2a::ClientConfig rest;
  rest.supported_protocol_bindings = {"HTTP+JSON"};
  auto rest_client = a2a::Client::Create(CardWith({{server.BaseUrl(), "HTTP+JSON", "1.0"}}), rest);
  lf::a2a::v1::GetTaskRequest missing;
  missing.set_id("missing");
  ExpectThrows<a2a::TaskNotFoundError>([&] { rest_client->GetTask(missing); },
                                     "REST error body reason mapped");
  lf::a2a::v1::GetTaskRequest broken;
  broken.set_id("broken");
  ExpectThrows<a2a::InternalError>([&] { rest_client->GetTask(broken); },
                                   "REST non-JSON error maps to internal");

  // Connection refused maps to InternalError too.
  auto unreachable =
      a2a::Client::Create(RpcCard("http://127.0.0.1:" + std::to_string(CaptureServer::DeadPort()),
                                  "1.0"),
                          {});
  ExpectThrows<a2a::InternalError>([&] { unreachable->GetTask(GetX()); },
                                   "transport failure maps to internal");
}

void TestSse() {
  CaptureServer server;
  const std::string frames =
      "data: {\"jsonrpc\":\"2.0\",\"id\":\"1\",\"result\":{\"task\":{\"id\":\"t\",\"status\":{\"state\":\"TASK_STATE_WORKING\"}}}}\n"
      "\n"
      "data: {\"jsonrpc\":\"2.0\",\"id\":\"1\",\"result\":{\"task\":{\"id\":\"t\",\"status\":{\"state\":\"TASK_STATE_COMPLETED\"}}}}\n"
      "\n";
  server.Respond("POST", R"(/stream)", 200, frames, "text/event-stream");
  const std::string rest_frames =
      "data: {\"task\":{\"id\":\"t\",\"status\":{\"state\":\"TASK_STATE_WORKING\"}}}\n"
      "\n"
      "data: {\"task\":{\"id\":\"t\",\"status\":{\"state\":\"TASK_STATE_COMPLETED\"}}}\n"
      "\n";
  server.Respond("POST", R"(/message:stream)", 200, rest_frames, "text/event-stream");
  server.Start();

  // JSON-RPC streaming: frames are full JSON-RPC envelopes.
  auto client = a2a::Client::Create(RpcCard(server.BaseUrl() + "/stream", "1.0"), {});
  lf::a2a::v1::SendMessageRequest request;
  request.mutable_message()->set_role(lf::a2a::v1::ROLE_USER);
  request.mutable_message()->add_parts()->set_text("s");
  std::vector<lf::a2a::v1::TaskState> states;
  client->SendMessage(request, [&](const lf::a2a::v1::StreamResponse& event) {
    states.push_back(event.task().status().state());
    return true;
  });
  Expect(states.size() == 2 && states[0] == lf::a2a::v1::TASK_STATE_WORKING &&
             states[1] == lf::a2a::v1::TASK_STATE_COMPLETED,
         "SSE frames delivered in order");
  Expect(server.Requests().at(0).body.find("SendStreamingMessage") != std::string::npos,
         "streaming send uses SendStreamingMessage");

  // Early stop: returning false ends the loop after the first frame.
  int delivered = 0;
  client->SendMessage(request, [&](const lf::a2a::v1::StreamResponse&) {
    ++delivered;
    return false;
  });
  Expect(delivered == 1, "false stops the SSE loop");

  // HTTP+JSON streaming: frames are bare StreamResponse documents.
  a2a::ClientConfig rest;
  rest.supported_protocol_bindings = {"HTTP+JSON"};
  auto rest_client = a2a::Client::Create(CardWith({{server.BaseUrl(), "HTTP+JSON", "1.0"}}), rest);
  states.clear();
  rest_client->SendMessage(request, [&](const lf::a2a::v1::StreamResponse& event) {
    states.push_back(event.task().status().state());
    return true;
  });
  Expect(states.size() == 2 && states[1] == lf::a2a::v1::TASK_STATE_COMPLETED,
         "REST SSE frames delivered");
}

void TestRestPaths() {
  CaptureServer server;
  server.Respond("GET", R"(/tasks/t-9)", 200,
                 R"({"id":"t-9","status":{"state":"TASK_STATE_COMPLETED"}})");
  server.Respond("POST", R"(/tasks/t-9:cancel)", 200,
                 R"({"id":"t-9","status":{"state":"TASK_STATE_CANCELED"}})");
  server.Respond("POST", R"(/tasks/t-9/pushNotificationConfigs)", 200,
                 R"({"taskId":"t-9","id":"c-1","url":"https://p"})");
  server.Respond("DELETE", R"(/tasks/t-9/pushNotificationConfigs/c-1)", 200, "{}");
  server.Start();
  a2a::ClientConfig rest;
  rest.supported_protocol_bindings = {"HTTP+JSON"};
  auto client = a2a::Client::Create(CardWith({{server.BaseUrl(), "HTTP+JSON", "1.0"}}), rest);

  lf::a2a::v1::GetTaskRequest get;
  get.set_id("t-9");
  Expect(client->GetTask(get).id() == "t-9", "REST get");
  lf::a2a::v1::CancelTaskRequest cancel;
  cancel.set_id("t-9");
  Expect(client->CancelTask(cancel).status().state() == lf::a2a::v1::TASK_STATE_CANCELED,
         "REST cancel");
  lf::a2a::v1::TaskPushNotificationConfig config;
  config.set_task_id("t-9");
  config.set_url("https://p");
  const auto created = client->CreateTaskPushNotificationConfig(config);
  Expect(created.id() == "c-1", "REST push create");
  lf::a2a::v1::DeleteTaskPushNotificationConfigRequest del;
  del.set_task_id("t-9");
  del.set_id("c-1");
  client->DeleteTaskPushNotificationConfig(del);

  const auto requests = server.Requests();
  Expect(requests.size() == 4, "all REST calls captured");
  Expect(requests[0].method == "GET" && requests[0].path == "/tasks/t-9", "get path");
  Expect(requests[1].method == "POST" && requests[1].path == "/tasks/t-9:cancel", "cancel path");
  Expect(requests[2].method == "POST" && requests[2].path == "/tasks/t-9/pushNotificationConfigs",
         "push create path");
  Expect(requests[3].method == "DELETE" &&
             requests[3].path == "/tasks/t-9/pushNotificationConfigs/c-1",
         "push delete path");
  for (const auto& captured : requests) {
    Expect(captured.Header("A2A-Version") == "1.0", "REST calls carry the version header");
  }
}

void TestCreateFromUrl() {
  CaptureServer server;
  server.Start();
  server.Respond("GET", R"(/.well-known/agent-card\.json)", 200,
                 std::string(R"({"name":"remote","description":"d","version":"1.0.0",)") +
                     R"("supportedInterfaces":[{"url":")" + server.BaseUrl() +
                     R"(/rpc","protocolBinding":"JSONRPC","protocolVersion":"1.0"}]})");
  auto client = a2a::Client::CreateFromUrl(server.BaseUrl());
  Expect(client->card().name() == "remote", "card resolved from the base url");
}

}  // namespace

void TestClientTransports() {
  TestSelectionMatrix();
  TestVersionHeaderAndMethodNames();
  TestLegacySendConversion();
  TestErrorMapping();
  TestSse();
  TestRestPaths();
  TestCreateFromUrl();
}
