#pragma once

#include "a2a/export.hpp"

#ifdef SendMessage
#undef SendMessage
#endif

#include "a2a.pb.h"

#include <functional>
#include <memory>
#include <string>
#include <vector>

namespace a2a {

// Return false to stop reading a stream.
using StreamCallback =
    std::function<bool(const lf::a2a::v1::StreamResponse& event)>;

struct ClientConfig {
  bool streaming = true;
  bool polling = false;
  // Empty means JSON-RPC only, matching ClientConfig in the Python SDK.
  std::vector<std::string> supported_protocol_bindings;
  bool use_client_preference = false;
  std::vector<std::string> accepted_output_modes;
};

class A2A_API Client {
 public:
  ~Client();

  static std::unique_ptr<Client> CreateFromUrl(
      const std::string& url, const ClientConfig& config = {});
  static std::unique_ptr<Client> Create(const lf::a2a::v1::AgentCard& card,
                                         const ClientConfig& config = {});

  void SendMessage(const lf::a2a::v1::SendMessageRequest& request,
                   const StreamCallback& on_event);
  lf::a2a::v1::Task GetTask(const lf::a2a::v1::GetTaskRequest& request);
  lf::a2a::v1::ListTasksResponse ListTasks(
      const lf::a2a::v1::ListTasksRequest& request);
  lf::a2a::v1::Task CancelTask(const lf::a2a::v1::CancelTaskRequest& request);
  void Subscribe(const lf::a2a::v1::SubscribeToTaskRequest& request,
                 const StreamCallback& on_event);
  lf::a2a::v1::TaskPushNotificationConfig CreateTaskPushNotificationConfig(
      const lf::a2a::v1::TaskPushNotificationConfig& request);
  lf::a2a::v1::TaskPushNotificationConfig GetTaskPushNotificationConfig(
      const lf::a2a::v1::GetTaskPushNotificationConfigRequest& request);
  lf::a2a::v1::ListTaskPushNotificationConfigsResponse
  ListTaskPushNotificationConfigs(
      const lf::a2a::v1::ListTaskPushNotificationConfigsRequest& request);
  void DeleteTaskPushNotificationConfig(
      const lf::a2a::v1::DeleteTaskPushNotificationConfigRequest& request);
  lf::a2a::v1::AgentCard GetExtendedAgentCard(
      const lf::a2a::v1::GetExtendedAgentCardRequest& request);

  const lf::a2a::v1::AgentCard& card() const;
  void Close();

 private:
  struct Impl;
  explicit Client(std::unique_ptr<Impl> impl);
  std::unique_ptr<Impl> impl_;
};

}  // namespace a2a
