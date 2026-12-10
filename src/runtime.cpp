#include "runtime.hpp"

#include "util.hpp"

#include <httplib.h>

#include <algorithm>
#include <cctype>
#include <cstdio>
#include <exception>
#include <functional>
#include <utility>

#include "windows_cleanup.hpp"

#if defined(_WIN32)
#  include <winsock2.h>
#  include <ws2tcpip.h>
#else
#  include <arpa/inet.h>
#  include <netdb.h>
#  include <sys/socket.h>
#endif

namespace a2a {

struct Runtime::Active {
  std::mutex mu;
  std::condition_variable cv;
  bool running = false;
  bool done = false;
  std::atomic<bool> cancel{false};
  std::string task_id;
  std::string context_id;
  std::int64_t version = 0;
  bool saw_task = false;
  lf::a2a::v1::Message initial;
  std::deque<lf::a2a::v1::StreamResponse> events;
  std::exception_ptr error;
  std::thread worker;
};

namespace {

bool BlockedAddress(const std::string& ip) {
  unsigned a = 0, b = 0, c = 0, d = 0;
  if (std::sscanf(ip.c_str(), "%u.%u.%u.%u", &a, &b, &c, &d) == 4) {
    if (a == 0 || a == 10 || a == 127) return true;
    if (a == 169 && b == 254) return true;
    if (a == 192 && b == 168) return true;
    if (a == 172 && b >= 16 && b <= 31) return true;
    if (a == 100 && b >= 64 && b <= 127) return true;
    if (a >= 224) return true;
    return false;
  }
  std::string lower = ip;
  std::transform(lower.begin(), lower.end(), lower.begin(), [](unsigned char ch) {
    return static_cast<char>(std::tolower(ch));
  });
  if (lower == "::1") return true;
  if (lower.rfind("fe80:", 0) == 0 || lower.rfind("fc", 0) == 0 ||
      lower.rfind("fd", 0) == 0) {
    return true;
  }
  return false;
}

}  // namespace

class RuntimeContext final : public RequestContext {
 public:
  RuntimeContext(lf::a2a::v1::Message message,
                 ServerCallContext call,
                 std::shared_ptr<Runtime::Active> active)
      : message_(std::move(message)), call_(std::move(call)), active_(std::move(active)) {}

  const lf::a2a::v1::Message& message() const override { return message_; }
  const std::string& task_id() const override { return active_->task_id; }
  const std::string& context_id() const override { return active_->context_id; }
  const ServerCallContext& call_context() const override { return call_; }
  bool IsCancelled() const override { return active_->cancel.load(); }

 private:
  lf::a2a::v1::Message message_;
  ServerCallContext call_;
  std::shared_ptr<Runtime::Active> active_;
};

class RuntimeQueue final : public EventQueue {
 public:
  RuntimeQueue(std::shared_ptr<Runtime::Active> active,
               std::function<void(const lf::a2a::v1::StreamResponse&)> apply)
      : active_(std::move(active)), apply_(std::move(apply)) {}

  void Enqueue(const lf::a2a::v1::StreamResponse& event) override {
    lf::a2a::v1::StreamResponse normalized = event;
    // Agents may omit the identifiers on task events; stamp them from the
    // active task so stored and delivered copies always carry them (the
    // Python request handler does the same enrichment).
    if (normalized.has_task()) {
      auto* task = normalized.mutable_task();
      if (task->id().empty()) task->set_id(active_->task_id);
      if (task->context_id().empty()) task->set_context_id(active_->context_id);
    } else if (normalized.has_status_update()) {
      auto* update = normalized.mutable_status_update();
      if (update->task_id().empty()) update->set_task_id(active_->task_id);
    } else if (normalized.has_artifact_update()) {
      auto* update = normalized.mutable_artifact_update();
      if (update->task_id().empty()) update->set_task_id(active_->task_id);
    }
    apply_(normalized);
    std::lock_guard<std::mutex> lock(active_->mu);
    active_->events.push_back(normalized);
    active_->cv.notify_all();
  }

  bool IsCancelled() const override { return active_->cancel.load(); }

 private:
  std::shared_ptr<Runtime::Active> active_;
  std::function<void(const lf::a2a::v1::StreamResponse&)> apply_;
};

namespace {

void HookAfter(Plugin* plugin, const std::string& method, const ServerCallContext& context) {
  if (!plugin) return;
  try {
    plugin->AfterHandler(method, context);
  } catch (const std::exception&) {
  }
}

}  // namespace

bool PushUrlAllowed(const std::string& url) {
#if defined(_WIN32)
  static const bool kWinsock = [] {
    WSADATA data;
    return WSAStartup(MAKEWORD(2, 2), &data) == 0;
  }();
  if (!kWinsock) return false;
#endif
  HttpUrl parsed;
  try {
    parsed = ParseHttpUrl(url);
  } catch (const std::exception&) {
    return false;
  }
  if (parsed.scheme != "http" && parsed.scheme != "https") return false;
  if (parsed.host.empty()) return false;
  if (BlockedAddress(parsed.host)) return false;
  addrinfo hints{};
  hints.ai_socktype = SOCK_STREAM;
  addrinfo* info = nullptr;
  if (getaddrinfo(parsed.host.c_str(), nullptr, &hints, &info) != 0) return false;
  bool allowed = true;
  for (addrinfo* it = info; it != nullptr; it = it->ai_next) {
    char buffer[128] = {};
    if (it->ai_family == AF_INET) {
      auto* addr = reinterpret_cast<sockaddr_in*>(it->ai_addr);
      inet_ntop(AF_INET, &addr->sin_addr, buffer, sizeof(buffer));
    } else if (it->ai_family == AF_INET6) {
      auto* addr = reinterpret_cast<sockaddr_in6*>(it->ai_addr);
      inet_ntop(AF_INET6, &addr->sin6_addr, buffer, sizeof(buffer));
    }
    if (buffer[0] != '\0' && BlockedAddress(buffer)) allowed = false;
  }
  freeaddrinfo(info);
  return allowed;
}

void SendPush(const std::string& url, const std::string& body,
              const lf::a2a::v1::TaskPushNotificationConfig& config) {
  const HttpUrl parsed = ParseHttpUrl(url);
  httplib::Headers headers;
  if (!config.token().empty()) headers.emplace("X-A2A-Notification-Token", config.token());
  if (config.has_authentication() && !config.authentication().scheme().empty() &&
      !config.authentication().credentials().empty()) {
    headers.emplace("Authorization", config.authentication().scheme() + " " +
                                         config.authentication().credentials());
  }
  const auto send = [&](auto& client) {
    client.set_connection_timeout(2, 0);
    client.set_read_timeout(5, 0);
    client.Post(parsed.path.empty() ? "/" : parsed.path, headers, body, "application/json");
  };
  if (parsed.scheme == "https") {
#ifdef CPPHTTPLIB_OPENSSL_SUPPORT
    httplib::SSLClient client(parsed.host, parsed.port);
    client.enable_server_certificate_verification(true);
    send(client);
#else
    throw UnsupportedOperationError("HTTPS push requires OpenSSL");
#endif
  } else {
    httplib::Client client(parsed.host, parsed.port);
    send(client);
  }
}

Runtime::Runtime(std::shared_ptr<AgentExecutor> executor,
                 std::shared_ptr<TaskStore> store,
                 lf::a2a::v1::AgentCard card,
                 lf::a2a::v1::AgentCard extended,
                 bool has_extended,
                 std::shared_ptr<Plugin> plugin)
    : executor_(std::move(executor)),
      store_(std::move(store)),
      card_(std::move(card)),
      extended_(std::move(extended)),
      has_extended_(has_extended),
      plugin_(std::move(plugin)) {
  if (!executor_) throw InvalidParamsError("AgentExecutor is required");
  if (!store_) store_ = std::make_shared<InMemoryTaskStore>();
}

Runtime::~Runtime() {
  std::map<std::string, std::shared_ptr<Active>> tasks;
  {
    std::lock_guard<std::mutex> lock(registry_mu_);
    tasks.swap(tasks_);
  }
  for (auto& entry : tasks) {
    if (entry.second->worker.joinable()) entry.second->worker.join();
  }
}

lf::a2a::v1::AgentCard Runtime::extended_card(const ServerCallContext& context) const {
  if (plugin_) {
    ServerCallContext copy = context;
    const_cast<Plugin*>(plugin_.get())->BeforeHandler("GetExtendedAgentCard", copy);
  }
  if (!card_.capabilities().extended_agent_card() || !has_extended_) {
    throw ExtendedAgentCardNotConfiguredError();
  }
  HookAfter(plugin_.get(), "GetExtendedAgentCard", context);
  return extended_;
}

void Runtime::SaveTask(const lf::a2a::v1::Task& task,
                       const ServerCallContext& context,
                       std::int64_t* version) {
  for (int attempt = 0; attempt < 3; ++attempt) {
    std::int64_t current = 0;
    lf::a2a::v1::Task existing;
    const bool found = store_->GetWithVersion(task.id(), context, &existing, &current);
    std::int64_t next = 0;
    if (store_->CompareAndSwap(task, found ? current : 0, &next, context)) {
      if (version) *version = next;
      return;
    }
  }
  throw InternalError("concurrent task modification");
}

void Runtime::NotifyPush(const lf::a2a::v1::Task& task) {
  std::vector<PushConfig> configs;
  {
    std::lock_guard<std::mutex> lock(push_mu_);
    const auto found = pushes_.find(task.id());
    if (found == pushes_.end()) return;
    configs = found->second;
  }
  const std::string body = ToJson(task);
  for (const auto& config : configs) {
    try {
      if (plugin_) plugin_->BeforePush(config.config.url(), task);
      SendPush(config.config.url(), body, config.config);
    } catch (const std::exception&) {
    }
  }
}

void Runtime::ApplyAndSave(const std::shared_ptr<Active>& active,
                           const ServerCallContext& context,
                           const lf::a2a::v1::StreamResponse& event) {
  if (event.has_message()) return;
  lf::a2a::v1::Task task;
  if (event.has_task()) {
    if (!event.task().id().empty() && event.task().id() != active->task_id) {
      throw InternalError("Task ID mismatch in agent response");
    }
    task = event.task();
    if (task.id().empty()) task.set_id(active->task_id);
    if (task.context_id().empty()) task.set_context_id(active->context_id);
  } else if (event.has_status_update() || event.has_artifact_update()) {
    const std::string event_task = event.has_status_update()
                                       ? event.status_update().task_id()
                                       : event.artifact_update().task_id();
    if (!event_task.empty() && event_task != active->task_id) {
      throw InternalError("Task ID mismatch in agent response");
    }
    if (!store_->Get(active->task_id, context, &task)) {
      task.set_id(active->task_id);
      task.set_context_id(active->context_id);
      task.mutable_status()->set_state(lf::a2a::v1::TASK_STATE_SUBMITTED);
      if (!active->initial.message_id().empty()) *task.add_history() = active->initial;
    }
    if (event.has_status_update()) {
      if (task.status().has_message()) *task.add_history() = task.status().message();
      *task.mutable_status() = event.status_update().status();
      if (event.status_update().has_metadata()) {
        task.mutable_metadata()->MergeFrom(event.status_update().metadata());
      }
    } else {
      const auto& update = event.artifact_update();
      bool merged = false;
      if (update.append()) {
        for (auto& artifact : *task.mutable_artifacts()) {
          if (artifact.artifact_id() == update.artifact().artifact_id()) {
            for (const auto& part : update.artifact().parts()) *artifact.add_parts() = part;
            merged = true;
            break;
          }
        }
      }
      if (!merged) *task.add_artifacts() = update.artifact();
    }
  } else {
    return;
  }
  std::int64_t version = 0;
  SaveTask(task, context, &version);
  active->version = version;
  active->saw_task = true;
  NotifyPush(task);
}

std::shared_ptr<Runtime::Active> Runtime::Prepare(
    const lf::a2a::v1::SendMessageRequest& request,
    const ServerCallContext& context,
    lf::a2a::v1::Message* message) {
  *message = request.message();
  if (!message->task_id().empty()) {
    lf::a2a::v1::Task existing;
    if (!store_->Get(message->task_id(), context, &existing)) {
      throw TaskNotFoundError("Task " + message->task_id() + " not found");
    }
    if (!message->context_id().empty() &&
        message->context_id() != existing.context_id()) {
      throw InvalidParamsError("Context " + message->context_id() +
                               " does not match context " + existing.context_id());
    }
    if (message->context_id().empty()) message->set_context_id(existing.context_id());
  } else {
    message->set_task_id(NewUuid());
  }
  if (message->context_id().empty()) message->set_context_id(NewUuid());
  if (message->message_id().empty()) message->set_message_id(NewUuid());

  if (request.has_configuration() &&
      request.configuration().has_task_push_notification_config()) {
    auto config = request.configuration().task_push_notification_config();
    if (config.task_id().empty()) config.set_task_id(message->task_id());
    StorePush(config, context, false);
  }

  std::shared_ptr<Active> active;
  {
    std::lock_guard<std::mutex> lock(registry_mu_);
    auto& slot = tasks_[message->task_id()];
    if (!slot) slot = std::make_shared<Active>();
    slot->task_id = message->task_id();
    slot->context_id = message->context_id();
    active = slot;
  }
  {
    std::unique_lock<std::mutex> lock(active->mu);
    active->cv.wait(lock, [&] { return !active->running; });
    active->running = true;
    active->done = false;
    active->cancel = false;
    active->error = nullptr;
    active->events.clear();
    active->saw_task = false;
    active->initial = *message;
  }
  if (active->worker.joinable()) active->worker.join();
  return active;
}

void Runtime::Run(const std::shared_ptr<Active>& active,
                  const lf::a2a::v1::Message& message,
                  const ServerCallContext& context) {
  auto ctx = std::make_shared<RuntimeContext>(message, context, active);
  active->worker = std::thread([this, active, ctx, context] {
    RuntimeQueue queue(active, [this, active, ctx, context](const lf::a2a::v1::StreamResponse& event) {
      if (plugin_) {
        try {
          plugin_->OnExecutionEvent(*ctx, event);
        } catch (const std::exception&) {
        }
      }
      ApplyAndSave(active, context, event);
    });
    try {
      if (plugin_) plugin_->BeforeExecution(*ctx);
      executor_->Execute(*ctx, queue);
      if (plugin_) {
        try {
          plugin_->AfterExecution(*ctx, nullptr);
        } catch (const std::exception&) {
        }
      }
    } catch (const std::exception& ex) {
      lf::a2a::v1::Task failed;
      if (!store_->Get(active->task_id, context, &failed)) {
        failed.set_id(active->task_id);
        failed.set_context_id(active->context_id);
      }
      failed.mutable_status()->set_state(lf::a2a::v1::TASK_STATE_FAILED);
      try {
        SaveTask(failed, context, nullptr);
        active->saw_task = true;
      } catch (const std::exception&) {
      }
      if (plugin_) {
        try {
          plugin_->AfterExecution(*ctx, &ex);
        } catch (const std::exception&) {
        }
      }
      std::lock_guard<std::mutex> lock(active->mu);
      active->error = std::current_exception();
    } catch (...) {
      std::lock_guard<std::mutex> lock(active->mu);
      active->error = std::current_exception();
    }
    {
      std::lock_guard<std::mutex> lock(active->mu);
      active->running = false;
      active->done = true;
      active->cv.notify_all();
    }
  });
}

void Runtime::Deliver(const std::shared_ptr<Active>& active,
                      const lf::a2a::v1::SendMessageRequest& request,
                      bool streaming,
                      const StreamCallback& on_event,
                      lf::a2a::v1::SendMessageResponse* response,
                      const ServerCallContext& context) {
  const bool immediate =
      request.has_configuration() && request.configuration().return_immediately();
  bool have = false;
  bool stop = false;
  while (!stop) {
    std::deque<lf::a2a::v1::StreamResponse> batch;
    std::exception_ptr error;
    bool done = false;
    {
      std::unique_lock<std::mutex> lock(active->mu);
      active->cv.wait(lock, [&] { return !active->events.empty() || active->done; });
      batch.swap(active->events);
      done = active->done;
      error = active->error;
    }
    for (const auto& event : batch) {
      if (streaming && on_event && !on_event(event)) {
        active->cancel = true;
        stop = true;
        break;
      }
      if (event.has_task()) {
        const auto state = event.task().status().state();
        if (immediate || IsTerminal(state) || IsInterrupted(state)) {
          *response->mutable_task() = event.task();
          if (request.has_configuration()) {
            ApplyHistoryLength(response->mutable_task(),
                               request.configuration().history_length(),
                               request.configuration().has_history_length());
          }
          have = true;
          if (!streaming && (immediate || state != lf::a2a::v1::TASK_STATE_FAILED)) {
            stop = true;
            break;
          }
        }
      } else if (event.has_message()) {
        *response->mutable_message() = event.message();
        have = true;
        if (!streaming) {
          stop = true;
          break;
        }
      }
    }
    if (error && !have) std::rethrow_exception(error);
    if (done) break;
  }
  if (!have) {
    if (!active->saw_task) {
      throw InvalidAgentResponseError("Agent execution produced no events");
    }
    lf::a2a::v1::Task task;
    if (!store_->Get(active->task_id, context, &task)) {
      throw InvalidAgentResponseError("Agent execution produced no events");
    }
    *response->mutable_task() = task;
  }
}

lf::a2a::v1::SendMessageResponse Runtime::SendMessage(
    const lf::a2a::v1::SendMessageRequest& request,
    const ServerCallContext& context) {
  ServerCallContext call = context;
  if (plugin_) plugin_->BeforeHandler("SendMessage", call);
  try {
    lf::a2a::v1::Message message;
    auto active = Prepare(request, call, &message);
    Run(active, message, call);
    lf::a2a::v1::SendMessageResponse response;
    Deliver(active, request, false, {}, &response, call);
    HookAfter(plugin_.get(), "SendMessage", call);
    return response;
  } catch (...) {
    HookAfter(plugin_.get(), "SendMessage", call);
    throw;
  }
}

void Runtime::SendMessageStream(const lf::a2a::v1::SendMessageRequest& request,
                                const ServerCallContext& context,
                                const StreamCallback& on_event) {
  if (!card_.capabilities().streaming()) {
    throw UnsupportedOperationError("Streaming is not supported by the agent");
  }
  ServerCallContext call = context;
  if (plugin_) plugin_->BeforeHandler("SendStreamingMessage", call);
  try {
    lf::a2a::v1::Message message;
    auto active = Prepare(request, call, &message);
    Run(active, message, call);
    lf::a2a::v1::SendMessageResponse ignored;
    Deliver(active, request, true, on_event, &ignored, call);
    HookAfter(plugin_.get(), "SendStreamingMessage", call);
  } catch (...) {
    HookAfter(plugin_.get(), "SendStreamingMessage", call);
    throw;
  }
}

lf::a2a::v1::Task Runtime::GetTask(const lf::a2a::v1::GetTaskRequest& request,
                                  const ServerCallContext& context) {
  ServerCallContext call = context;
  if (plugin_) plugin_->BeforeHandler("GetTask", call);
  try {
    lf::a2a::v1::Task task;
    if (!store_->Get(request.id(), call, &task)) {
      throw TaskNotFoundError("Task " + request.id() + " not found");
    }
    if (request.has_history_length()) {
      ApplyHistoryLength(&task, request.history_length(), true);
    }
    HookAfter(plugin_.get(), "GetTask", call);
    return task;
  } catch (...) {
    HookAfter(plugin_.get(), "GetTask", call);
    throw;
  }
}

lf::a2a::v1::ListTasksResponse Runtime::ListTasks(
    const lf::a2a::v1::ListTasksRequest& request,
    const ServerCallContext& context) {
  ServerCallContext call = context;
  if (plugin_) plugin_->BeforeHandler("ListTasks", call);
  try {
    auto response = store_->List(request, call);
    HookAfter(plugin_.get(), "ListTasks", call);
    return response;
  } catch (...) {
    HookAfter(plugin_.get(), "ListTasks", call);
    throw;
  }
}

lf::a2a::v1::Task Runtime::CancelTask(const lf::a2a::v1::CancelTaskRequest& request,
                                     const ServerCallContext& context) {
  ServerCallContext call = context;
  if (plugin_) plugin_->BeforeHandler("CancelTask", call);
  try {
    lf::a2a::v1::Task task;
    if (!store_->Get(request.id(), call, &task)) {
      throw TaskNotFoundError("Task " + request.id() + " not found");
    }
    if (IsTerminal(task.status().state())) throw TaskNotCancelableError();
    std::shared_ptr<Active> active;
    {
      std::lock_guard<std::mutex> lock(registry_mu_);
      const auto found = tasks_.find(request.id());
      if (found != tasks_.end()) active = found->second;
    }
    if (active) active->cancel = true;
    if (active && active->running) {
      RuntimeContext ctx(active->initial, call, active);
      RuntimeQueue queue(active, [this, active, call](const lf::a2a::v1::StreamResponse& event) {
        ApplyAndSave(active, call, event);
      });
      executor_->Cancel(ctx, queue);
    }
    if (!store_->Get(request.id(), call, &task) || !IsTerminal(task.status().state())) {
      task.mutable_status()->set_state(lf::a2a::v1::TASK_STATE_CANCELED);
      SaveTask(task, call, nullptr);
    }
    HookAfter(plugin_.get(), "CancelTask", call);
    return task;
  } catch (...) {
    HookAfter(plugin_.get(), "CancelTask", call);
    throw;
  }
}

void Runtime::Subscribe(const lf::a2a::v1::SubscribeToTaskRequest& request,
                        const ServerCallContext& context,
                        const StreamCallback& on_event) {
  if (!card_.capabilities().streaming()) {
    throw UnsupportedOperationError("Streaming is not supported by the agent");
  }
  ServerCallContext call = context;
  if (plugin_) plugin_->BeforeHandler("SubscribeToTask", call);
  try {
    lf::a2a::v1::Task task;
    if (!store_->Get(request.id(), call, &task)) {
      throw TaskNotFoundError("Task " + request.id() + " not found");
    }
    // A terminal task cannot be resubscribed to (nothing further to stream),
    // matching the Python request handler.
    if (IsTerminal(task.status().state())) {
      throw UnsupportedOperationError("Task " + request.id() +
                                      " is in terminal state: " +
                                      lf::a2a::v1::TaskState_Name(task.status().state()));
    }
    lf::a2a::v1::StreamResponse first;
    *first.mutable_task() = task;
    if (on_event && !on_event(first)) {
      HookAfter(plugin_.get(), "SubscribeToTask", call);
      return;
    }
    std::shared_ptr<Active> active;
    {
      std::lock_guard<std::mutex> lock(registry_mu_);
      const auto found = tasks_.find(request.id());
      if (found != tasks_.end()) active = found->second;
    }
    if (active) {
      while (true) {
        std::deque<lf::a2a::v1::StreamResponse> batch;
        bool done = false;
        {
          std::unique_lock<std::mutex> lock(active->mu);
          active->cv.wait(lock, [&] { return !active->events.empty() || active->done; });
          batch.swap(active->events);
          done = active->done;
        }
        for (const auto& event : batch) {
          if (on_event && !on_event(event)) {
            done = true;
            break;
          }
        }
        if (done) break;
      }
    }
    HookAfter(plugin_.get(), "SubscribeToTask", call);
  } catch (...) {
    HookAfter(plugin_.get(), "SubscribeToTask", call);
    throw;
  }
}

lf::a2a::v1::TaskPushNotificationConfig Runtime::StorePush(
    const lf::a2a::v1::TaskPushNotificationConfig& request,
    const ServerCallContext& context,
    bool require_task) {
  if (!card_.capabilities().push_notifications()) {
    throw PushNotificationNotSupportedError();
  }
  if (!PushUrlAllowed(request.url())) {
    throw InvalidParamsError("push notification URL is not allowed");
  }
  lf::a2a::v1::Task ignored;
  if (require_task && !request.task_id().empty() &&
      !store_->Get(request.task_id(), context, &ignored)) {
    throw TaskNotFoundError("Task " + request.task_id() + " not found");
  }
  auto stored = request;
  if (stored.id().empty()) stored.set_id(NewUuid());
  {
    std::lock_guard<std::mutex> lock(push_mu_);
    auto& list = pushes_[stored.task_id()];
    bool replaced = false;
    for (auto& item : list) {
      if (item.config.id() == stored.id()) {
        item.config = stored;
        replaced = true;
        break;
      }
    }
    if (!replaced) list.push_back(PushConfig{stored});
  }
  return stored;
}

lf::a2a::v1::TaskPushNotificationConfig Runtime::CreatePush(
    const lf::a2a::v1::TaskPushNotificationConfig& request,
    const ServerCallContext& context) {
  ServerCallContext call = context;
  if (plugin_) plugin_->BeforeHandler("CreateTaskPushNotificationConfig", call);
  try {
    auto stored = StorePush(request, call, true);
    HookAfter(plugin_.get(), "CreateTaskPushNotificationConfig", call);
    return stored;
  } catch (...) {
    HookAfter(plugin_.get(), "CreateTaskPushNotificationConfig", call);
    throw;
  }
}

lf::a2a::v1::TaskPushNotificationConfig Runtime::GetPush(
    const lf::a2a::v1::GetTaskPushNotificationConfigRequest& request,
    const ServerCallContext& context) {
  std::lock_guard<std::mutex> lock(push_mu_);
  const auto found = pushes_.find(request.task_id());
  if (found == pushes_.end()) throw TaskNotFoundError();
  for (const auto& item : found->second) {
    if (item.config.id() == request.id()) return item.config;
  }
  throw TaskNotFoundError();
}

lf::a2a::v1::ListTaskPushNotificationConfigsResponse Runtime::ListPush(
    const lf::a2a::v1::ListTaskPushNotificationConfigsRequest& request,
    const ServerCallContext&) {
  lf::a2a::v1::ListTaskPushNotificationConfigsResponse response;
  std::lock_guard<std::mutex> lock(push_mu_);
  const auto found = pushes_.find(request.task_id());
  if (found != pushes_.end()) {
    for (const auto& item : found->second) *response.add_configs() = item.config;
  }
  return response;
}

void Runtime::DeletePush(
    const lf::a2a::v1::DeleteTaskPushNotificationConfigRequest& request,
    const ServerCallContext&) {
  std::lock_guard<std::mutex> lock(push_mu_);
  auto found = pushes_.find(request.task_id());
  if (found == pushes_.end()) return;
  auto& list = found->second;
  list.erase(std::remove_if(list.begin(), list.end(),
                            [&](const PushConfig& item) {
                              return item.config.id() == request.id();
                            }),
             list.end());
}

}  // namespace a2a
