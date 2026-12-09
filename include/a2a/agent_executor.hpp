#pragma once

#include "a2a/context.hpp"
#include "a2a/export.hpp"

#include "a2a.pb.h"

#include <string>

namespace a2a {

// Queue the agent uses to publish task, message, status, and artifact events.
// The library owns the queue for the duration of Execute and Cancel.
class A2A_API EventQueue {
 public:
  virtual ~EventQueue();
  virtual void Enqueue(const lf::a2a::v1::StreamResponse& event) = 0;
  virtual bool IsCancelled() const = 0;
};

// One inbound message, with task and context ids already filled in.
class A2A_API RequestContext {
 public:
  virtual ~RequestContext();
  virtual const lf::a2a::v1::Message& message() const = 0;
  virtual const std::string& task_id() const = 0;
  virtual const std::string& context_id() const = 0;
  virtual const ServerCallContext& call_context() const = 0;
  virtual bool IsCancelled() const = 0;
};

// Business logic. The library guarantees a single Execute per task at a time.
// Cancel is cooperative: IsCancelled becomes true, then Cancel is called.
class A2A_API AgentExecutor {
 public:
  virtual ~AgentExecutor();
  virtual void Execute(const RequestContext& context, EventQueue& queue) = 0;
  virtual void Cancel(const RequestContext& context, EventQueue& queue) = 0;
};

}  // namespace a2a
