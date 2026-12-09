#include "a2a/a2a.hpp"

#include "json.hpp"

namespace json = a2a::json;

#include <atomic>
#include <cstdint>
#include <chrono>
#include <fstream>
#include <iostream>
#include <sstream>
#include <string>
#include <thread>

namespace {

int g_failed = 0;

void Expect(bool condition, const std::string& message) {
  if (condition) return;
  std::cerr << "FAIL " << message << "\n";
  ++g_failed;
}

std::string ReadFile(const std::string& path) {
  std::ifstream input(path, std::ios::binary);
  if (!input) throw std::runtime_error("cannot read " + path);
  std::ostringstream buffer;
  buffer << input.rdbuf();
  return buffer.str();
}

std::string Hex(const std::string& bytes) {
  static const char* digits = "0123456789abcdef";
  std::string out(bytes.size() * 2, '0');
  for (std::size_t i = 0; i < bytes.size(); ++i) {
    const auto value = static_cast<unsigned char>(bytes[i]);
    out[i * 2] = digits[value >> 4];
    out[i * 2 + 1] = digits[value & 0xF];
  }
  return out;
}

void TestErrorCodes() {
  Expect(a2a::TaskNotFoundError().jsonrpc_code() == -32001, "task not found jsonrpc");
  Expect(a2a::TaskNotFoundError().http_status() == 404, "task not found http");
  Expect(a2a::TaskNotFoundError().grpc_status() == "NOT_FOUND", "task not found grpc");
  Expect(a2a::TaskNotFoundError().reason() == "TASK_NOT_FOUND", "task not found reason");
  Expect(a2a::TaskNotCancelableError().jsonrpc_code() == -32002, "not cancelable");
  Expect(a2a::PushNotificationNotSupportedError().jsonrpc_code() == -32003, "push");
  Expect(a2a::UnsupportedOperationError().jsonrpc_code() == -32004, "unsupported");
  Expect(a2a::ContentTypeNotSupportedError().jsonrpc_code() == -32005, "content type");
  Expect(a2a::InvalidAgentResponseError().jsonrpc_code() == -32006, "agent response");
  Expect(a2a::ExtendedAgentCardNotConfiguredError().jsonrpc_code() == -32007, "extended");
  Expect(a2a::ExtensionSupportRequiredError().jsonrpc_code() == -32008, "extension");
  Expect(a2a::VersionNotSupportedError().jsonrpc_code() == -32009, "version");
  Expect(a2a::InvalidParamsError().jsonrpc_code() == -32602, "params");
  Expect(a2a::InvalidRequestError().jsonrpc_code() == -32600, "request");
  Expect(a2a::MethodNotFoundError().jsonrpc_code() == -32601, "method");
  Expect(a2a::InternalError().jsonrpc_code() == -32603, "internal");
  Expect(a2a::JsonParseError().jsonrpc_code() == -32700, "parse");
  Expect(a2a::TaskNotCancelableError().http_status() == 400, "cancel http");
  Expect(a2a::InternalError().http_status() == 500, "internal http");
  Expect(a2a::InternalError().grpc_status() == "INTERNAL", "internal grpc");
}

void TestLegacyCard() {
  const char* json = R"({
    "name": "Legacy",
    "description": "old card",
    "version": "1.0.0",
    "url": "http://127.0.0.1:9/",
    "preferredTransport": "JSONRPC",
    "protocolVersion": "0.3.0",
    "additionalInterfaces": [{"url": "http://127.0.0.1:9", "transport": "HTTP+JSON"}],
    "supportsAuthenticatedExtendedCard": true,
    "capabilities": {"streaming": true},
    "defaultInputModes": ["text/plain"],
    "defaultOutputModes": ["text/plain"],
    "security": [{"api": ["read"]}],
    "securitySchemes": {
      "api": {"type": "apiKey", "name": "X-Key", "in": "header"}
    },
    "skills": [{
      "id": "s", "name": "s", "description": "s", "tags": ["t"],
      "security": [{"api": []}]
    }]
  })";
  const auto card = a2a::ParseAgentCardJson(json);
  Expect(card.supported_interfaces_size() == 2, "legacy interfaces");
  Expect(card.supported_interfaces(0).protocol_binding() == "JSONRPC", "preferred binding");
  Expect(card.supported_interfaces(0).protocol_version() == "0.3.0", "legacy version");
  Expect(card.supported_interfaces(1).protocol_binding() == "HTTP+JSON", "additional binding");
  Expect(card.capabilities().extended_agent_card(), "extended card flag");
  Expect(card.security_requirements_size() == 1, "security requirements");
  Expect(card.security_schemes().count("api") == 1, "api key scheme");
  Expect(card.security_schemes().at("api").has_api_key_security_scheme(), "scheme wrapper");
  Expect(card.security_schemes().at("api").api_key_security_scheme().location() == "header", "api key location");
  Expect(card.skills(0).security_requirements_size() == 1, "skill security");
}

void TestTaskStore() {
  a2a::InMemoryTaskStore store;
  a2a::ServerCallContext alice;
  alice.user_name = "alice";
  a2a::ServerCallContext bob;
  bob.user_name = "bob";
  lf::a2a::v1::Task task;
  task.set_id("task-1");
  task.set_context_id("ctx");
  task.mutable_status()->set_state(lf::a2a::v1::TASK_STATE_WORKING);
  store.Save(task, alice);
  lf::a2a::v1::Task loaded;
  Expect(store.Get("task-1", alice, &loaded), "alice can read");
  Expect(!store.Get("task-1", bob, &loaded), "bob cannot read alice");
  std::int64_t version = 0;
  Expect(store.GetWithVersion("task-1", alice, &loaded, &version) && version == 1, "version starts at 1");
  loaded.mutable_status()->set_state(lf::a2a::v1::TASK_STATE_COMPLETED);
  std::int64_t next = 0;
  Expect(store.CompareAndSwap(loaded, 1, &next, alice) && next == 2, "cas succeeds");
  Expect(!store.CompareAndSwap(loaded, 1, &next, alice), "stale cas fails");

  a2a::SqliteTaskStore sqlite(":memory:");
  sqlite.Save(task, alice);
  Expect(sqlite.Get("task-1", alice, &loaded), "sqlite read");
  Expect(!sqlite.Get("task-1", bob, &loaded), "sqlite owner isolation");
}

class OverlapExecutor : public a2a::AgentExecutor {
 public:
  std::atomic<int> current{0};
  std::atomic<int> peak{0};

  void Execute(const a2a::RequestContext& context, a2a::EventQueue& queue) override {
    const int now = ++current;
    int seen = peak.load();
    while (seen < now && !peak.compare_exchange_weak(seen, now)) {
    }
    lf::a2a::v1::StreamResponse working;
    auto* task = working.mutable_task();
    task->set_id(context.task_id());
    task->set_context_id(context.context_id());
    task->mutable_status()->set_state(lf::a2a::v1::TASK_STATE_WORKING);
    queue.Enqueue(working);
    std::this_thread::sleep_for(std::chrono::milliseconds(200));
    lf::a2a::v1::StreamResponse done;
    auto* finished = done.mutable_task();
    finished->set_id(context.task_id());
    finished->set_context_id(context.context_id());
    finished->mutable_status()->set_state(lf::a2a::v1::TASK_STATE_COMPLETED);
    queue.Enqueue(done);
    --current;
  }

  void Cancel(const a2a::RequestContext&, a2a::EventQueue&) override {}
};

lf::a2a::v1::AgentCard TestCard() {
  lf::a2a::v1::AgentCard card;
  card.set_name("Test");
  card.set_description("Test agent");
  card.set_version("1.0.0");
  card.mutable_capabilities()->set_streaming(true);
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

void TestRoundTripAndSingleFlight() {
  auto executor = std::make_shared<OverlapExecutor>();
  a2a::ServerConfig config;
  config.http_host = "127.0.0.1";
  config.http_port = 0;
  config.grpc_host = "127.0.0.1";
  config.grpc_port = 0;
  config.agent_card = TestCard();
  config.executor = executor;
  a2a::Server server(std::move(config));
  server.Start();
  const std::string base = "http://127.0.0.1:" + std::to_string(server.http_port());
  auto client = a2a::Client::CreateFromUrl(base);
  Expect(client->card().supported_interfaces(0).url().find(std::to_string(server.http_port())) != std::string::npos,
         "card advertises the bound port");

  lf::a2a::v1::SendMessageRequest request;
  request.mutable_message()->set_role(lf::a2a::v1::ROLE_USER);
  request.mutable_message()->add_parts()->set_text("ping");
  std::string task_id;
  std::thread second;
  client->SendMessage(request, [&](const lf::a2a::v1::StreamResponse& event) {
    if (event.has_task() && task_id.empty()) {
      task_id = event.task().id();
      second = std::thread([&] {
        lf::a2a::v1::SendMessageRequest again;
        again.mutable_message()->set_role(lf::a2a::v1::ROLE_USER);
        again.mutable_message()->set_task_id(task_id);
        again.mutable_message()->add_parts()->set_text("again");
        a2a::ClientConfig unary;
        unary.streaming = false;
        unary.supported_protocol_bindings = {"HTTP+JSON"};
        auto other = a2a::Client::Create(client->card(), unary);
        other->SendMessage(again, [](const lf::a2a::v1::StreamResponse&) { return true; });
      });
    }
    return true;
  });
  if (second.joinable()) second.join();
  Expect(!task_id.empty(), "first send published a task");
  Expect(executor->peak.load() == 1, "execute does not overlap");

  a2a::ClientConfig rest;
  rest.streaming = false;
  rest.supported_protocol_bindings = {"HTTP+JSON"};
  auto rest_client = a2a::Client::Create(client->card(), rest);
  lf::a2a::v1::SendMessageRequest rest_request;
  rest_request.mutable_message()->set_role(lf::a2a::v1::ROLE_USER);
  rest_request.mutable_message()->add_parts()->set_text("rest");
  bool saw_message = false;
  rest_client->SendMessage(rest_request, [&](const lf::a2a::v1::StreamResponse& event) {
    saw_message = event.has_task() || event.has_message();
    return true;
  });
  Expect(saw_message, "HTTP+JSON round trip");

  a2a::ClientConfig grpc_config;
  grpc_config.streaming = false;
  grpc_config.supported_protocol_bindings = {"GRPC"};
  auto grpc_client = a2a::Client::Create(client->card(), grpc_config);
  bool saw_grpc = false;
  grpc_client->SendMessage(rest_request, [&](const lf::a2a::v1::StreamResponse& event) {
    saw_grpc = event.has_task() || event.has_message();
    return true;
  });
  Expect(saw_grpc, "gRPC round trip");
  server.Stop();
}

void TestV03JsonRpc() {
  class Echo : public a2a::AgentExecutor {
   public:
    void Execute(const a2a::RequestContext& context, a2a::EventQueue& queue) override {
      lf::a2a::v1::StreamResponse event;
      auto* message = event.mutable_message();
      message->set_message_id("reply");
      message->set_role(lf::a2a::v1::ROLE_AGENT);
      message->set_task_id(context.task_id());
      message->set_context_id(context.context_id());
      std::string text;
      for (const auto& part : context.message().parts()) {
        if (part.has_text()) text += part.text();
      }
      message->add_parts()->set_text(text);
      queue.Enqueue(event);
    }
    void Cancel(const a2a::RequestContext&, a2a::EventQueue&) override {}
  };
  a2a::ServerConfig config;
  config.http_host = "127.0.0.1";
  config.http_port = 0;
  config.enable_grpc = false;
  config.agent_card = TestCard();
  config.executor = std::make_shared<Echo>();
  a2a::Server server(std::move(config));
  server.Start();
  a2a::ClientConfig legacy;
  legacy.streaming = false;
  legacy.supported_protocol_bindings = {"JSONRPC"};
  lf::a2a::v1::AgentCard card = TestCard();
  card.mutable_supported_interfaces(0)->set_url("http://127.0.0.1:" + std::to_string(server.http_port()) + "/");
  card.mutable_supported_interfaces(0)->set_protocol_version("0.3");
  auto client = a2a::Client::Create(card, legacy);
  lf::a2a::v1::SendMessageRequest request;
  request.mutable_message()->set_role(lf::a2a::v1::ROLE_USER);
  request.mutable_message()->add_parts()->set_text("v03");
  std::string text;
  client->SendMessage(request, [&](const lf::a2a::v1::StreamResponse& event) {
    if (event.has_message()) {
      for (const auto& part : event.message().parts()) {
        if (part.has_text()) text += part.text();
      }
    }
    return true;
  });
  Expect(text == "v03", "v0.3 JSON-RPC round trip");
  server.Stop();
}

std::string Base64Url(const std::string& data) {
  static const char* digits = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789-_";
  std::string out;
  std::uint32_t buffer = 0;
  int bits = 0;
  for (unsigned char byte : data) {
    buffer = (buffer << 8) | byte;
    bits += 8;
    while (bits >= 6) {
      bits -= 6;
      out.push_back(digits[(buffer >> bits) & 0x3F]);
    }
  }
  if (bits > 0) out.push_back(digits[(buffer << (6 - bits)) & 0x3F]);
  return out;
}

void TestVectors() {
  const json::Value jcs = json::Parse(ReadFile(A2A_JCS_VECTORS));
  const json::Value* vectors = jcs.Find(json::JsonKey("vectors"));
  Expect(vectors && vectors->type == json::Value::Type::Array, "JCS corpus");
  int accept = 0;
  int reject = 0;
  for (const auto& vector : vectors->array) {
    const std::string id = json::JsonText(*vector.Find(json::JsonKey("id")));
    const std::string disposition = json::JsonText(*vector.Find(json::JsonKey("disposition")));
    const std::string group = json::JsonText(*vector.Find(json::JsonKey("group")));
    if (disposition == "MUST-ACCEPT") {
      json::Value input = *vector.Find(json::JsonKey("input"));
      if (group == "a2-signatures-exclusion") {
        input.Erase(json::JsonKey("signatures"));
        auto cleaned = json::CleanEmpty(input);
        if (cleaned) input = *cleaned;
      }
      try {
        const std::string actual = a2a::CanonicalizeJson(json::Stringify(input));
        const std::string expected = json::JsonText(*vector.Find(json::JsonKey("canonical_utf8_hex")));
        if (Hex(actual) != expected) {
          Expect(false, id + " canonical mismatch");
        } else {
          ++accept;
        }
      } catch (const std::exception& error) {
        Expect(false, id + " threw " + error.what());
      }
    } else {
      ++reject;
      if (group == "a2-signatures-exclusion") {
        lf::a2a::v1::AgentCard card;
        card.set_name("Example Agent");
        card.set_description("description");
        card.set_version("1.0.0");
        auto* iface = card.add_supported_interfaces();
        iface->set_url("https://example.com/a2a/v1");
        iface->set_protocol_binding("JSONRPC");
        iface->set_protocol_version("1.0");
        card.mutable_capabilities()->set_streaming(true);
        card.add_default_input_modes("text/plain");
        card.add_default_output_modes("text/plain");
        auto* skill = card.add_skills();
        skill->set_id("skill");
        skill->set_name("skill");
        skill->set_description("skill");
        skill->add_tags("tag");
        auto* signature = card.add_signatures();
        signature->set_protected_("abc");
        signature->set_signature("def");
        Expect(a2a::CanonicalizeAgentCard(card).find("signatures") == std::string::npos,
               "canonical card omits signatures");
      } else {
        const std::string literal = json::JsonText(*vector.Find(json::JsonKey("input_raw")));
        bool threw = false;
        try {
          a2a::CanonicalizeJson(literal);
        } catch (const std::exception&) {
          threw = true;
        }
        Expect(threw, id + " should be rejected");
      }
    }
  }
  Expect(accept == 47, "accepted JCS vectors " + std::to_string(accept));
  Expect(reject == 10, "rejected JCS vectors " + std::to_string(reject));

  const json::Value signing = json::Parse(ReadFile(A2A_SIGN_VECTORS));
  const json::Value& jwk = *signing.Find(json::JsonKey("test_key"))->Find(json::JsonKey("jwk"));
  const json::Value* sample = nullptr;
  for (const auto& vector : signing.Find(json::JsonKey("vectors"))->array) {
    if (json::JsonText(*vector.Find(json::JsonKey("id"))) == "S0-001") sample = &vector;
  }
  Expect(sample != nullptr, "S0-001 present");
  if (!sample) return;
  const std::string hex = json::JsonText(*sample->Find(json::JsonKey("canonical_utf8_hex")));
  std::string canonical;
  for (std::size_t i = 0; i + 1 < hex.size(); i += 2) {
    canonical.push_back(static_cast<char>(std::stoi(hex.substr(i, 2), nullptr, 16)));
  }
  const auto& signature = sample->Find(json::JsonKey("served_card"))->Find(json::JsonKey("signatures"))->array.at(0);
  const std::string input = json::JsonText(*signature.Find(json::JsonKey("protected"))) + "." + Base64Url(canonical);
  Expect(a2a::VerifyEs256(input, json::JsonText(*signature.Find(json::JsonKey("signature"))),
                          json::JsonText(*jwk.Find(json::JsonKey("x"))),
                          json::JsonText(*jwk.Find(json::JsonKey("y")))),
         "ES256 interop signature");
  const auto card = a2a::ParseAgentCardJson(json::Stringify(*sample->Find(json::JsonKey("served_card"))));
  Expect(Hex(a2a::CanonicalizeAgentCard(card)) == hex, "served card canonical bytes");
}

}  // namespace

int main() {
  try {
    TestErrorCodes();
    TestLegacyCard();
    TestTaskStore();
    TestVectors();
    TestRoundTripAndSingleFlight();
    TestV03JsonRpc();
  } catch (const std::exception& error) {
    std::cerr << "FAIL exception " << error.what() << "\n";
    return 1;
  }
  if (g_failed) {
    std::cerr << g_failed << " assertion(s) failed\n";
    return 1;
  }
  std::cout << "ok\n";
  return 0;
}
