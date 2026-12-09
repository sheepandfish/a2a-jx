#include "a2a/a2a.hpp"

#include <iostream>
#include <string>

namespace {

class HelloExecutor : public a2a::AgentExecutor {
 public:
  void Execute(const a2a::RequestContext& context, a2a::EventQueue& queue) override {
    std::string text;
    for (const auto& part : context.message().parts()) {
      if (part.has_text()) text += part.text();
    }
    lf::a2a::v1::StreamResponse event;
    auto* message = event.mutable_message();
    message->set_message_id(context.task_id() + "-reply");
    message->set_role(lf::a2a::v1::ROLE_AGENT);
    message->set_context_id(context.context_id());
    message->set_task_id(context.task_id());
    message->add_parts()->set_text(text.empty() ? "hello" : "hello, " + text);
    queue.Enqueue(event);
  }

  void Cancel(const a2a::RequestContext&, a2a::EventQueue&) override {}
};

lf::a2a::v1::AgentCard MakeCard(int http_port, int grpc_port) {
  lf::a2a::v1::AgentCard card;
  card.set_name("Hello Agent");
  card.set_description("Replies to a text message.");
  card.set_version("1.0.0");
  card.mutable_capabilities()->set_streaming(true);
  card.add_default_input_modes("text/plain");
  card.add_default_output_modes("text/plain");
  auto* skill = card.add_skills();
  skill->set_id("hello");
  skill->set_name("Hello");
  skill->set_description("Says hello");
  skill->add_tags("hello");

  auto add = [&](const std::string& url, const char* binding) {
    auto* iface = card.add_supported_interfaces();
    iface->set_url(url);
    iface->set_protocol_binding(binding);
    iface->set_protocol_version("1.0");
  };
  add("http://127.0.0.1:" + std::to_string(http_port) + "/", "JSONRPC");
  add("http://127.0.0.1:" + std::to_string(http_port), "HTTP+JSON");
  add("127.0.0.1:" + std::to_string(grpc_port), "GRPC");
  return card;
}

void Serve(int http_port, int grpc_port) {
  a2a::ServerConfig config;
  config.http_host = "127.0.0.1";
  config.http_port = http_port;
  config.grpc_host = "127.0.0.1";
  config.grpc_port = grpc_port;
  config.agent_card = MakeCard(http_port == 0 ? 0 : http_port, grpc_port == 0 ? 0 : grpc_port);
  if (http_port == 0) {
    config.agent_card.mutable_supported_interfaces(0)->set_url("http://127.0.0.1:0/");
    config.agent_card.mutable_supported_interfaces(1)->set_url("http://127.0.0.1:0");
  }
  if (grpc_port == 0) config.agent_card.mutable_supported_interfaces(2)->set_url("127.0.0.1:0");
  config.executor = std::make_shared<HelloExecutor>();
  a2a::Server server(std::move(config));
  server.Start();
  std::cout << "http " << server.http_port() << "\ngrpc " << server.grpc_port() << "\n";
  std::string line;
  std::getline(std::cin, line);
  server.Stop();
}

void Call(const std::string& url, const std::string& text) {
  auto client = a2a::Client::CreateFromUrl(url);
  lf::a2a::v1::SendMessageRequest request;
  auto* message = request.mutable_message();
  message->set_role(lf::a2a::v1::ROLE_USER);
  message->add_parts()->set_text(text);
  client->SendMessage(request, [](const lf::a2a::v1::StreamResponse& event) {
    if (event.has_message()) {
      for (const auto& part : event.message().parts()) {
        if (part.has_text()) std::cout << part.text() << "\n";
      }
    } else if (event.has_task()) {
      std::cout << lf::a2a::v1::TaskState_Name(event.task().status().state()) << "\n";
    }
    return true;
  });
}

}  // namespace

int main(int argc, char** argv) {
  const std::string command = argc > 1 ? argv[1] : "serve";
  try {
    if (command == "call") {
      Call(argc > 2 ? argv[2] : "http://127.0.0.1:41241", argc > 3 ? argv[3] : "world");
      return 0;
    }
    const int http_port = argc > 2 ? std::stoi(argv[2]) : 41241;
    const int grpc_port = argc > 3 ? std::stoi(argv[3]) : 50051;
    Serve(http_port, grpc_port);
  } catch (const std::exception& error) {
    std::cerr << error.what() << "\n";
    return 1;
  }
  return 0;
}
