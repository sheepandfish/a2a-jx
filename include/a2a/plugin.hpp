#pragma once

#include "a2a/agent_executor.hpp"
#include "a2a/export.hpp"

#include "a2a.pb.h"

#include <string>

namespace a2a {

// Optional hooks. Default implementations do nothing. Exceptions from
// Before* abort the call; exceptions from After* and On* are swallowed.
class A2A_API Plugin {
 public:
  virtual ~Plugin();
  virtual void BeforeHandler(const std::string& method,
                             ServerCallContext& context);
  virtual void AfterHandler(const std::string& method,
                            const ServerCallContext& context);
  virtual void BeforeExecution(const RequestContext& context);
  virtual void OnExecutionEvent(const RequestContext& context,
                                const lf::a2a::v1::StreamResponse& event);
  virtual void AfterExecution(const RequestContext& context,
                              const std::exception* error);
  virtual void BeforePush(const std::string& url,
                          const lf::a2a::v1::Task& task);
};

}  // namespace a2a
