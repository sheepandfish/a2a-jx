#include "a2a/agent_executor.hpp"
#include "a2a/plugin.hpp"

namespace a2a {

EventQueue::~EventQueue() = default;
RequestContext::~RequestContext() = default;
AgentExecutor::~AgentExecutor() = default;

Plugin::~Plugin() = default;
void Plugin::BeforeHandler(const std::string&, ServerCallContext&) {}
void Plugin::AfterHandler(const std::string&, const ServerCallContext&) {}
void Plugin::BeforeExecution(const RequestContext&) {}
void Plugin::OnExecutionEvent(const RequestContext&,
                              const lf::a2a::v1::StreamResponse&) {}
void Plugin::AfterExecution(const RequestContext&, const std::exception*) {}
void Plugin::BeforePush(const std::string&, const lf::a2a::v1::Task&) {}

}  // namespace a2a
