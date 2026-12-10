// Wire-level tests against the real a2a::Server using raw HTTP (httplib) and
// raw gRPC stubs: version negotiation, envelope validation, error shapes,
// agent-card ETag/304, SSE framing, legacy /v1 paths, and both gRPC flavors
// (mirrors a2a-python tests/server/transports and tests/client/transports).
#include "windows_cleanup.hpp"

#include "a2a/a2a.hpp"

#include "a2a.grpc.pb.h"
#include "a2a_v0_3.grpc.pb.h"

#include <grpcpp/grpcpp.h>

#include <memory>
#include <string>

#include "httplib.h"
#include "json.hpp"
#include "test_framework.hpp"
#include "test_helpers.hpp"

namespace {

namespace json = a2a::json;
using a2atest::Expect;
using a2atest::ExpectThrows;

// WORKING then COMPLETED, with the agent note in the final status message.
class WireExecutor final : public a2a::AgentExecutor {
 public:
  void Execute(const a2a::RequestContext& context, a2a::EventQueue& queue) override {
    lf::a2a::v1::StreamResponse working;
    working.mutable_task()->mutable_status()->set_state(lf::a2a::v1::TASK_STATE_WORKING);
    queue.Enqueue(working);
    lf::a2a::v1::StreamResponse done;
    done.mutable_task()->mutable_status()->set_state(lf::a2a::v1::TASK_STATE_COMPLETED);
    auto* note = done.mutable_task()->mutable_status()->mutable_message();
    note->set_role(lf::a2a::v1::ROLE_AGENT);
    note->set_message_id("note-1");
    for (const auto& part : context.message().parts()) {
      if (part.has_text()) note->add_parts()->set_text("echo:" + part.text());
    }
    *done.mutable_task()->add_history() = context.message();
    queue.Enqueue(done);
  }
  void Cancel(const a2a::RequestContext&, a2a::EventQueue&) override {}
};

struct WireServer {
  explicit WireServer(bool enable_v03 = true, bool with_extended = true) {
    a2a::ServerConfig config;
    config.http_host = "127.0.0.1";
    config.http_port = 0;
    config.grpc_host = "127.0.0.1";
    config.grpc_port = 0;
    config.enable_v03 = enable_v03;
    config.agent_card = a2atest::MakeTestCard();
    if (with_extended) {
      config.agent_card.mutable_capabilities()->set_extended_agent_card(true);
      config.extended_agent_card = a2atest::MakeTestCard();
      config.extended_agent_card.set_name("Extended");
      config.has_extended_agent_card = true;
    }
    config.executor = std::make_shared<WireExecutor>();
    server = std::make_unique<a2a::Server>(std::move(config));
    server->Start();
    http = std::make_unique<httplib::Client>("127.0.0.1", server->http_port());
  }
  ~WireServer() { server->Stop(); }

  std::string Base() const { return "http://127.0.0.1:" + std::to_string(server->http_port()); }

  std::unique_ptr<a2a::Server> server;
  std::unique_ptr<httplib::Client> http;
};

const httplib::Headers kV10{{"A2A-Version", "1.0"}};
const httplib::Headers kV03{{"A2A-Version", "0.3"}};
const httplib::Headers kNone{};

std::string RpcBody(const std::string& method, const std::string& params, const std::string& id = "42") {
  return std::string(R"({"jsonrpc":"2.0","id":")" + id + R"(","method":")" + method +
                     R"(","params":)" + params + "}");
}

std::string Header(const httplib::Result& result, const std::string& name) {
  return result ? result->get_header_value(name) : std::string();
}

void TestHttpVersionNegotiation() {
  WireServer wire;
  const std::string get_task = RpcBody("GetTask", R"({"id":"nope"})");
  const std::string legacy_get = RpcBody("tasks/get", R"({"id":"nope"})");

  // v1 method + 1.0 header: reaches the handler (task missing -> -32001).
  auto ok = wire.http->Post("/", kV10, get_task, "application/json");
  Expect(ok && ok->status == 200, "v1 call answers HTTP 200");
  Expect(ok->body.find("\"code\":-32001") != std::string::npos, "v1 call reaches the handler");
  Expect(ok->body.find("\"reason\":\"TASK_NOT_FOUND\"") != std::string::npos, "reason attached");
  Expect(ok->body.find("\"id\":\"42\"") != std::string::npos, "id echoed");
  Expect(Header(ok, "A2A-Version") == "1.0", "response carries A2A-Version 1.0");

  // Missing header defaults to 0.3: v1 methods are rejected.
  auto no_header = wire.http->Post("/", kNone, get_task, "application/json");
  Expect(no_header->body.find("\"code\":-32009") != std::string::npos &&
             no_header->body.find("VERSION_NOT_SUPPORTED") != std::string::npos,
         "missing version header rejects v1 methods");

  // 0.3 header on a v1 method: rejected.
  auto downgraded = wire.http->Post("/", kV03, get_task, "application/json");
  Expect(downgraded->body.find("\"code\":-32009") != std::string::npos, "0.3 header rejects v1");

  // Legacy method + 0.3 (or missing) header: accepted; + 1.0 header: rejected.
  auto legacy_ok = wire.http->Post("/", kV03, legacy_get, "application/json");
  Expect(legacy_ok->body.find("\"code\":-32001") != std::string::npos, "legacy method with 0.3 works");
  Expect(Header(legacy_ok, "A2A-Version") == "0.3", "legacy response carries 0.3");
  auto legacy_default = wire.http->Post("/", kNone, legacy_get, "application/json");
  Expect(legacy_default->body.find("\"code\":-32001") != std::string::npos,
         "legacy method with missing header works");
  auto legacy_upgraded = wire.http->Post("/", kV10, legacy_get, "application/json");
  Expect(legacy_upgraded->body.find("\"code\":-32009") != std::string::npos,
         "1.0 header rejects legacy methods");

  // Same-major versions are accepted; a different major is not.
  auto minor = wire.http->Post("/", httplib::Headers{{"A2A-Version", "1.1.0"}}, get_task,
                               "application/json");
  Expect(minor->body.find("\"code\":-32001") != std::string::npos, "1.1.0 accepted for v1");
  auto major = wire.http->Post("/", httplib::Headers{{"A2A-Version", "2.0.0"}}, get_task,
                               "application/json");
  Expect(major->body.find("\"code\":-32009") != std::string::npos, "2.0.0 rejected");
}

void TestJsonRpcEnvelope() {
  WireServer wire;
  auto malformed = wire.http->Post("/", kV10, "{not json", "application/json");
  Expect(malformed->body.find("\"code\":-32700") != std::string::npos &&
             malformed->body.find("\"id\":null") != std::string::npos,
         "malformed JSON -> -32700 with null id");
  auto wrong_version = wire.http->Post(
      "/", kV10, R"({"jsonrpc":"1.0","id":"7","method":"GetTask","params":{}})", "application/json");
  Expect(wrong_version->body.find("\"code\":-32600") != std::string::npos,
         "wrong jsonrpc version -> -32600");
  // The envelope is untrusted at that point, so the id is not echoed.
  Expect(wrong_version->body.find("\"id\":null") != std::string::npos,
         "invalid envelope answers with a null id");
  auto unknown = wire.http->Post("/", kV10, RpcBody("BogusMethod", "{}"), "application/json");
  Expect(unknown->body.find("\"code\":-32601") != std::string::npos, "unknown method -> -32601");
  // All JSON-RPC errors keep HTTP 200.
  Expect(malformed->status == 200 && wrong_version->status == 200 && unknown->status == 200,
         "JSON-RPC errors stay HTTP 200");
}

void TestRestShapes() {
  WireServer wire;
  // REST errors use the google.rpc.Status envelope with ErrorInfo details.
  auto missing = wire.http->Get("/tasks/nope", kV10);
  Expect(missing && missing->status == 404, "REST 404 for unknown task");
  Expect(missing->body.find("\"code\":5") != std::string::npos, "REST body carries grpc code 5");
  Expect(missing->body.find("\"reason\":\"TASK_NOT_FOUND\"") != std::string::npos,
         "REST body carries the reason");
  Expect(missing->body.find("type.googleapis.com/google.rpc.ErrorInfo") != std::string::npos,
         "REST body carries the ErrorInfo type");
  Expect(Header(missing, "A2A-Version") == "1.0", "REST error carries the version header");

  // REST without a version header is rejected like the JSON-RPC binding.
  auto no_header = wire.http->Get("/tasks/nope", kNone);
  Expect(no_header->status == 400 &&
             no_header->body.find("VERSION_NOT_SUPPORTED") != std::string::npos,
         "REST requires the version header");

  // v1 REST round trip.
  auto sent = wire.http->Post("/message:send", kV10,
                              R"({"message":{"role":"ROLE_USER","parts":[{"text":"hi"}]}})",
                              "application/json");
  Expect(sent && sent->status == 200, "REST send works");
  Expect(sent->body.find("\"task\"") != std::string::npos &&
             sent->body.find("TASK_STATE_COMPLETED") != std::string::npos,
         "REST send returns the completed task");
  Expect(sent->body.find("echo:hi") != std::string::npos, "agent note present");

  // List via query parameters.
  auto list = wire.http->Get("/tasks?contextId=unused", kV10);
  Expect(list && list->status == 200, "REST list works");

  // Unknown REST path -> 404 with METHOD_NOT_FOUND.
  auto bogus = wire.http->Get("/bogus-path", kV10);
  Expect(bogus->status == 404 && bogus->body.find("METHOD_NOT_FOUND") != std::string::npos,
         "unknown REST path -> METHOD_NOT_FOUND");
}

void TestAgentCardHttp() {
  WireServer wire;
  auto card = wire.http->Get("/.well-known/agent-card.json", kNone);
  Expect(card && card->status == 200, "agent card served");
  Expect(card->body.find("\"name\":\"Test\"") != std::string::npos, "card payload");
  Expect(Header(card, "A2A-Version") == "1.0", "card carries version header");
  const std::string etag = Header(card, "ETag");
  Expect(!etag.empty(), "ETag present");

  httplib::Headers conditional{{"If-None-Match", etag}};
  auto cached = wire.http->Get("/.well-known/agent-card.json", conditional);
  Expect(cached && cached->status == 304 && cached->body.empty(), "If-None-Match yields 304");
  auto stale = wire.http->Get("/.well-known/agent-card.json",
                              httplib::Headers{{"If-None-Match", "\"bogus\""}});
  Expect(stale && stale->status == 200, "stale ETag gets the full card");

  // Extended card: configured here, requires the 1.0 header.
  auto ext = wire.http->Get("/extendedAgentCard", kV10);
  Expect(ext && ext->status == 200 && ext->body.find("\"name\":\"Extended\"") != std::string::npos,
         "extended card served with 1.0");
  auto ext_legacy = wire.http->Get("/extendedAgentCard", kNone);
  Expect(ext_legacy->status == 400 &&
             ext_legacy->body.find("VERSION_NOT_SUPPORTED") != std::string::npos,
         "extended card requires 1.0");

  WireServer no_ext(true, false);
  auto missing = no_ext.http->Get("/extendedAgentCard", kV10);
  Expect(missing->status == 400 &&
             missing->body.find("EXTENDED_AGENT_CARD_NOT_CONFIGURED") != std::string::npos,
         "unconfigured extended card reports the right reason");
}

void TestLegacyRestAndToggle() {
  WireServer wire;
  // Legacy REST: v0.3 proto JSON in, v0.3 proto JSON out (enum names kept).
  auto sent = wire.http->Post("/v1/message:send", kV03,
                              R"({"message":{"role":"user","content":[{"text":"hi"}]}})",
                              "application/json");
  Expect(sent && sent->status == 200, "legacy REST send works");
  Expect(sent->body.find("TASK_STATE_COMPLETED") != std::string::npos,
         "legacy REST keeps enum names");
  Expect(sent->body.find("echo:hi") != std::string::npos, "legacy payload converted");
  Expect(Header(sent, "A2A-Version") == "0.3", "legacy REST response carries 0.3");

  // Legacy REST with a 1.0 header is rejected.
  auto wrong = wire.http->Post("/v1/message:send", kV10, "{}", "application/json");
  Expect(wrong->status == 400 && wrong->body.find("VERSION_NOT_SUPPORTED") != std::string::npos,
         "legacy REST requires 0.3");

  // With enable_v03=false the legacy surface disappears.
  WireServer restricted(false, false);
  auto rpc = restricted.http->Post("/", kV03, RpcBody("tasks/get", R"({"id":"x"})"),
                                   "application/json");
  Expect(rpc->body.find("\"code\":-32601") != std::string::npos,
         "legacy JSON-RPC disabled -> -32601");
  auto rest = restricted.http->Get("/v1/tasks/x", kV03);
  Expect(rest->status == 404 && rest->body.find("METHOD_NOT_FOUND") != std::string::npos,
         "legacy REST disabled -> 404 METHOD_NOT_FOUND");
  auto modern = restricted.http->Post("/", kV10, RpcBody("GetTask", R"({"id":"x"})"),
                                      "application/json");
  Expect(modern->body.find("\"code\":-32001") != std::string::npos, "v1 still served");
}

void TestSseFraming() {
  WireServer wire;
  auto streamed = wire.http->Post("/message:stream", kV10,
                                  R"({"message":{"role":"ROLE_USER","parts":[{"text":"hi"}]}})",
                                  "application/json");
  Expect(streamed && streamed->status == 200, "stream accepted");
  Expect(Header(streamed, "Content-Type").find("text/event-stream") != std::string::npos,
         "SSE content type");
  Expect(streamed->body.find("data: ") != std::string::npos, "SSE frames present");
  Expect(streamed->body.find("TASK_STATE_WORKING") != std::string::npos &&
             streamed->body.find("TASK_STATE_COMPLETED") != std::string::npos,
         "both states streamed");
  // JSON-RPC streaming wraps frames in envelopes.
  auto rpc_stream = wire.http->Post("/", kV10, RpcBody("SendStreamingMessage",
                                                       R"({"message":{"role":"ROLE_USER","parts":[{"text":"hi"}]}})"),
                                    "application/json");
  Expect(rpc_stream->body.find("\"jsonrpc\":\"2.0\"") != std::string::npos &&
             rpc_stream->body.find("\"result\":{") != std::string::npos,
         "JSON-RPC stream frames are envelopes");
  // Legacy stream frames use v0.3 proto JSON.
  auto legacy_stream = wire.http->Post("/v1/message:stream", kV03,
                                       R"({"message":{"role":"user","content":[{"text":"hi"}]}})",
                                       "application/json");
  Expect(legacy_stream->body.find("TASK_STATE_COMPLETED") != std::string::npos,
         "legacy stream keeps enum names");
  Expect(Header(legacy_stream, "A2A-Version") == "0.3", "legacy stream carries 0.3");
}

struct GrpcClients {
  explicit GrpcClients(int port) {
    channel = grpc::CreateChannel("127.0.0.1:" + std::to_string(port),
                                  grpc::InsecureChannelCredentials());
    v1 = lf::a2a::v1::A2AService::NewStub(channel);
    v03 = ::a2a::v1::A2AService::NewStub(channel);
  }
  std::shared_ptr<grpc::Channel> channel;
  std::unique_ptr<lf::a2a::v1::A2AService::Stub> v1;
  std::unique_ptr<::a2a::v1::A2AService::Stub> v03;
};

void TestGrpcV1() {
  WireServer wire;
  GrpcClients grpc_clients(wire.server->grpc_port());
  auto& stub = grpc_clients.v1;

  // Missing metadata defaults to 0.3 and is rejected on the v1 service.
  {
    grpc::ClientContext context;
    lf::a2a::v1::GetTaskRequest request;
    request.set_id("nope");
    lf::a2a::v1::Task response;
    const auto status = stub->GetTask(&context, request, &response);
    Expect(status.error_code() == grpc::StatusCode::FAILED_PRECONDITION,
           "v1 without a2a-version rejected");
  }
  // Explicit 0.3 is likewise rejected; 2.0.0 too.
  for (const char* bad : {"0.3", "2.0.0"}) {
    grpc::ClientContext context;
    context.AddMetadata("a2a-version", bad);
    lf::a2a::v1::GetTaskRequest request;
    request.set_id("nope");
    lf::a2a::v1::Task response;
    const auto status = stub->GetTask(&context, request, &response);
    Expect(status.error_code() == grpc::StatusCode::FAILED_PRECONDITION,
           std::string("version ") + bad + " rejected on v1");
  }
  // 1.0 and 1.1.0 reach the handler: unknown task -> NOT_FOUND.
  for (const char* good : {"1.0", "1.1.0"}) {
    grpc::ClientContext context;
    context.AddMetadata("a2a-version", good);
    lf::a2a::v1::GetTaskRequest request;
    request.set_id("nope");
    lf::a2a::v1::Task response;
    const auto status = stub->GetTask(&context, request, &response);
    Expect(status.error_code() == grpc::StatusCode::NOT_FOUND,
           std::string("version ") + good + " accepted on v1");
    Expect(status.error_message().find("nope") != std::string::npos, "error message carried");
  }

  // Full round trip with the response version metadata.
  grpc::ClientContext context;
  context.AddMetadata("a2a-version", "1.0");
  lf::a2a::v1::SendMessageRequest send;
  send.mutable_message()->set_role(lf::a2a::v1::ROLE_USER);
  send.mutable_message()->add_parts()->set_text("grpc");
  lf::a2a::v1::SendMessageResponse response;
  const auto status = stub->SendMessage(&context, send, &response);
  Expect(status.ok(), "v1 gRPC send works");
  Expect(response.task().status().state() == lf::a2a::v1::TASK_STATE_COMPLETED,
         "v1 gRPC task completed");
  const auto& initial = context.GetServerInitialMetadata();
  Expect(initial.find("a2a-version") != initial.end(), "server sends a2a-version metadata");

  // Streaming variant delivers both events.
  grpc::ClientContext stream_context;
  stream_context.AddMetadata("a2a-version", "1.0");
  auto reader = stub->SendStreamingMessage(&stream_context, send);
  int events = 0;
  lf::a2a::v1::StreamResponse event;
  while (reader->Read(&event)) ++events;
  Expect(reader->Finish().ok() && events == 2, "v1 gRPC streaming delivers both events");

  // Cancelling a terminal task maps to FAILED_PRECONDITION.
  grpc::ClientContext cancel_context;
  cancel_context.AddMetadata("a2a-version", "1.0");
  lf::a2a::v1::CancelTaskRequest cancel;
  cancel.set_id(response.task().id());
  lf::a2a::v1::Task cancelled;
  const auto cancel_status = stub->CancelTask(&cancel_context, cancel, &cancelled);
  Expect(cancel_status.error_code() == grpc::StatusCode::FAILED_PRECONDITION,
         "terminal cancel maps to FAILED_PRECONDITION");

  // Subscribing to a terminal task also maps to FAILED_PRECONDITION.
  grpc::ClientContext sub_context;
  sub_context.AddMetadata("a2a-version", "1.0");
  lf::a2a::v1::SubscribeToTaskRequest subscribe;
  subscribe.set_id(response.task().id());
  auto sub_reader = stub->SubscribeToTask(&sub_context, subscribe);
  lf::a2a::v1::StreamResponse ignored;
  while (sub_reader->Read(&ignored)) {
  }
  Expect(sub_reader->Finish().error_code() == grpc::StatusCode::FAILED_PRECONDITION,
         "terminal subscribe maps to FAILED_PRECONDITION");

  // Invalid arguments map to INVALID_ARGUMENT (malformed page token).
  grpc::ClientContext list_context;
  list_context.AddMetadata("a2a-version", "1.0");
  lf::a2a::v1::ListTasksRequest list;
  list.set_page_token("garbage");
  lf::a2a::v1::ListTasksResponse listed;
  const auto list_status = stub->ListTasks(&list_context, list, &listed);
  Expect(list_status.error_code() == grpc::StatusCode::INVALID_ARGUMENT,
         "bad page token maps to INVALID_ARGUMENT");
}

void TestGrpcV03() {
  WireServer wire;
  GrpcClients grpc_clients(wire.server->grpc_port());
  auto& stub = grpc_clients.v03;

  // v1 metadata on the v0.3 service is rejected.
  {
    grpc::ClientContext context;
    context.AddMetadata("a2a-version", "1.0");
    ::a2a::v1::GetTaskRequest request;
    request.set_name("tasks/nope");
    ::a2a::v1::Task response;
    const auto status = stub->GetTask(&context, request, &response);
    Expect(status.error_code() == grpc::StatusCode::FAILED_PRECONDITION,
           "1.0 metadata rejected on v0.3");
  }

  // Full round trip with the v0.3 stub (no metadata needed): this exercises
  // the v1 <-> v0.3 proto conversion including ROLE_* enum names.
  grpc::ClientContext context;
  ::a2a::v1::SendMessageRequest send;
  send.mutable_request()->set_role(::a2a::v1::ROLE_USER);
  send.mutable_request()->add_content()->set_text("grpc03");
  ::a2a::v1::SendMessageResponse response;
  const auto status = stub->SendMessage(&context, send, &response);
  Expect(status.ok(), "v0.3 gRPC send works");
  Expect(response.has_task() &&
             response.task().status().state() == ::a2a::v1::TASK_STATE_COMPLETED,
         "v0.3 task completed with proto enum");
  Expect(response.task().status().update().content_size() == 1 &&
             response.task().status().update().content(0).text() == "echo:grpc03",
         "v0.3 message content converted");
  Expect(response.task().status().update().role() == ::a2a::v1::ROLE_AGENT,
         "v0.3 role enum preserved");

  // Resource-name GetTask.
  grpc::ClientContext get_context;
  ::a2a::v1::GetTaskRequest get;
  get.set_name("tasks/" + response.task().id());
  ::a2a::v1::Task fetched;
  Expect(stub->GetTask(&get_context, get, &fetched).ok() && fetched.id() == response.task().id(),
         "v0.3 GetTask by resource name");

  // v0.3 streaming.
  grpc::ClientContext stream_context;
  auto reader = stub->SendStreamingMessage(&stream_context, send);
  int events = 0;
  ::a2a::v1::StreamResponse event;
  while (reader->Read(&event)) ++events;
  Expect(reader->Finish().ok() && events == 2, "v0.3 gRPC streaming works");

  // v0.3 agent card lookup.
  grpc::ClientContext card_context;
  ::a2a::v1::GetAgentCardRequest card_request;
  ::a2a::v1::AgentCard card;
  Expect(stub->GetAgentCard(&card_context, card_request, &card).ok() && card.name() == "Test",
         "v0.3 GetAgentCard works");

  // Terminal subscribe over the v0.3 stub (TaskSubscription).
  grpc::ClientContext sub_context;
  ::a2a::v1::TaskSubscriptionRequest subscription;
  subscription.set_name("tasks/" + response.task().id());
  auto sub_reader = stub->TaskSubscription(&sub_context, subscription);
  ::a2a::v1::StreamResponse ignored;
  while (sub_reader->Read(&ignored)) {
  }
  Expect(sub_reader->Finish().error_code() == grpc::StatusCode::FAILED_PRECONDITION,
         "v0.3 terminal subscription rejected");
}

void TestGrpcClientInterop() {
  WireServer wire;
  // The SDK client over gRPC, v1 and legacy flavors, against the real server.
  const std::string target = "127.0.0.1:" + std::to_string(wire.server->grpc_port());
  for (const char* version : {"1.0", "0.3"}) {
    a2a::ClientConfig config;
    config.streaming = false;
    config.supported_protocol_bindings = {"GRPC"};
    auto card = a2atest::MakeTestCard();
    card.clear_supported_interfaces();
    auto* iface = card.add_supported_interfaces();
    iface->set_url(target);
    iface->set_protocol_binding("GRPC");
    iface->set_protocol_version(version);
    auto client = a2a::Client::Create(card, config);
    lf::a2a::v1::SendMessageRequest request;
    request.mutable_message()->set_role(lf::a2a::v1::ROLE_USER);
    request.mutable_message()->add_parts()->set_text("interop");
    std::string note;
    client->SendMessage(request, [&](const lf::a2a::v1::StreamResponse& event) {
      if (event.has_task() && event.task().status().has_message() &&
          event.task().status().message().parts_size() > 0) {
        note = event.task().status().message().parts(0).text();
      }
      return true;
    });
    Expect(note == "echo:interop", std::string("gRPC client interop (") + version + ")");
  }
}

}  // namespace

void TestWire() {
  TestHttpVersionNegotiation();
  TestJsonRpcEnvelope();
  TestRestShapes();
  TestAgentCardHttp();
  TestLegacyRestAndToggle();
  TestSseFraming();
  TestGrpcV1();
  TestGrpcV03();
  TestGrpcClientInterop();
}
