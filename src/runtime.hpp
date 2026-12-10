#pragma once

#include "a2a/client.hpp"
#include "a2a/plugin.hpp"
#include "a2a/server.hpp"

#include <atomic>
#include <condition_variable>
#include <cstdint>
#include <deque>
#include <map>
#include <memory>
#include <mutex>
#include <thread>
#include <vector>

namespace a2a {

class RuntimeContext;
class RuntimeQueue;

struct PushConfig {
  lf::a2a::v1::TaskPushNotificationConfig config;
};

class Runtime {
  friend class RuntimeContext;
  friend class RuntimeQueue;

 public:
  Runtime(std::shared_ptr<AgentExecutor> executor,
          std::shared_ptr<TaskStore> store,
          lf::a2a::v1::AgentCard card,
          lf::a2a::v1::AgentCard extended,
          bool has_extended,
          std::shared_ptr<Plugin> plugin);
  ~Runtime();

  const lf::a2a::v1::AgentCard& card() const { return card_; }
  lf::a2a::v1::AgentCard extended_card(const ServerCallContext& context) const;

  lf::a2a::v1::SendMessageResponse SendMessage(
      const lf::a2a::v1::SendMessageRequest& request,
      const ServerCallContext& context);
  void SendMessageStream(const lf::a2a::v1::SendMessageRequest& request,
                         const ServerCallContext& context,
                         const StreamCallback& on_event);
  lf::a2a::v1::Task GetTask(const lf::a2a::v1::GetTaskRequest& request,
                           const ServerCallContext& context);
  lf::a2a::v1::ListTasksResponse ListTasks(
      const lf::a2a::v1::ListTasksRequest& request,
      const ServerCallContext& context);
  lf::a2a::v1::Task CancelTask(const lf::a2a::v1::CancelTaskRequest& request,
                              const ServerCallContext& context);
  void Subscribe(const lf::a2a::v1::SubscribeToTaskRequest& request,
                 const ServerCallContext& context,
                 const StreamCallback& on_event);
  lf::a2a::v1::TaskPushNotificationConfig CreatePush(
      const lf::a2a::v1::TaskPushNotificationConfig& request,
      const ServerCallContext& context);
  lf::a2a::v1::TaskPushNotificationConfig GetPush(
      const lf::a2a::v1::GetTaskPushNotificationConfigRequest& request,
      const ServerCallContext& context);
  lf::a2a::v1::ListTaskPushNotificationConfigsResponse ListPush(
      const lf::a2a::v1::ListTaskPushNotificationConfigsRequest& request,
      const ServerCallContext& context);
  void DeletePush(const lf::a2a::v1::DeleteTaskPushNotificationConfigRequest& request,
                  const ServerCallContext& context);

 private:
  struct Active;
  class Queue;
  class Ctx;

  std::shared_ptr<Active> Prepare(const lf::a2a::v1::SendMessageRequest& request,
                                  const ServerCallContext& context,
                                  lf::a2a::v1::Message* message);
  void Run(const std::shared_ptr<Active>& active,
           const lf::a2a::v1::Message& message,
           const ServerCallContext& context);
  void Deliver(const std::shared_ptr<Active>& active,
               const lf::a2a::v1::SendMessageRequest& request,
               bool streaming,
               const StreamCallback& on_event,
               lf::a2a::v1::SendMessageResponse* response,
               const ServerCallContext& context);
  lf::a2a::v1::TaskPushNotificationConfig StorePush(
      const lf::a2a::v1::TaskPushNotificationConfig& request,
      const ServerCallContext& context,
      bool require_task);
  void ApplyAndSave(const std::shared_ptr<Active>& active,
                    const ServerCallContext& context,
                    const lf::a2a::v1::StreamResponse& event);
  void SaveTask(const lf::a2a::v1::Task& task, const ServerCallContext& context,
                std::int64_t* version);
  void NotifyPush(const lf::a2a::v1::Task& task);

  std::shared_ptr<AgentExecutor> executor_;
  std::shared_ptr<TaskStore> store_;
  lf::a2a::v1::AgentCard card_;
  lf::a2a::v1::AgentCard extended_;
  bool has_extended_ = false;
  std::shared_ptr<Plugin> plugin_;
  std::mutex registry_mu_;
  std::map<std::string, std::shared_ptr<Active>> tasks_;
  std::mutex push_mu_;
  std::map<std::string, std::vector<PushConfig>> pushes_;
};

bool PushUrlAllowed(const std::string& url);
// Delivery headers mirror a2a-python BasePushNotificationSender: the token
// travels as X-A2A-Notification-Token and authentication as
// "Authorization: {scheme} {credentials}".
void SendPush(const std::string& url, const std::string& body,
              const lf::a2a::v1::TaskPushNotificationConfig& config);

}  // namespace a2a
