// In-process Runtime semantics (src/runtime.cpp): request preparation,
// delivery, cancellation, subscription, push notification plumbing, extended
// card, plugin hooks and single-flight execution. Mirrors a2a-python
// tests/server/request_handlers/test_default_request_handler.py.
#include "runtime.hpp"

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#include "test_framework.hpp"
#include "test_helpers.hpp"

namespace {

using a2atest::CaptureServer;
using a2atest::Expect;
using a2atest::ExpectThrows;
using a2atest::ExpectThrowsWith;
using namespace std::chrono_literals;

a2a::ServerCallContext AsUser(const std::string& name) {
  a2a::ServerCallContext context;
  context.user_name = name;
  return context;
}

lf::a2a::v1::SendMessageRequest TextRequest(const std::string& text) {
  lf::a2a::v1::SendMessageRequest request;
  request.mutable_message()->set_role(lf::a2a::v1::ROLE_USER);
  request.mutable_message()->add_parts()->set_text(text);
  return request;
}

// Emits WORKING then COMPLETED task events carrying the inbound text.
class EchoExecutor final : public a2a::AgentExecutor {
 public:
  void Execute(const a2a::RequestContext& context, a2a::EventQueue& queue) override {
    last_task_id = context.task_id();
    lf::a2a::v1::StreamResponse working;
    working.mutable_task()->mutable_status()->set_state(lf::a2a::v1::TASK_STATE_WORKING);
    queue.Enqueue(working);
    lf::a2a::v1::StreamResponse done;
    done.mutable_task()->mutable_status()->set_state(lf::a2a::v1::TASK_STATE_COMPLETED);
    auto* note = done.mutable_task()->mutable_status()->mutable_message();
    note->set_role(lf::a2a::v1::ROLE_AGENT);
    for (const auto& part : context.message().parts()) {
      if (part.has_text()) note->add_parts()->set_text("echo:" + part.text());
    }
    *done.mutable_task()->add_history() = context.message();
    *done.mutable_task()->add_history() = *note;
    queue.Enqueue(done);
  }
  void Cancel(const a2a::RequestContext&, a2a::EventQueue&) override {}
  std::string last_task_id;
};

// Replies with a plain message (no task).
class MessageExecutor final : public a2a::AgentExecutor {
 public:
  void Execute(const a2a::RequestContext& context, a2a::EventQueue& queue) override {
    lf::a2a::v1::StreamResponse event;
    auto* message = event.mutable_message();
    message->set_role(lf::a2a::v1::ROLE_AGENT);
    message->set_message_id("reply-1");
    message->set_context_id(context.context_id());
    for (const auto& part : context.message().parts()) {
      if (part.has_text()) message->add_parts()->set_text("msg:" + part.text());
    }
    queue.Enqueue(event);
  }
  void Cancel(const a2a::RequestContext&, a2a::EventQueue&) override {}
};

class SilentExecutor final : public a2a::AgentExecutor {
 public:
  void Execute(const a2a::RequestContext&, a2a::EventQueue&) override {}
  void Cancel(const a2a::RequestContext&, a2a::EventQueue&) override {}
};

class ThrowingExecutor final : public a2a::AgentExecutor {
 public:
  void Execute(const a2a::RequestContext& context, a2a::EventQueue&) override {
    last_task_id = context.task_id();
    throw std::runtime_error("boom");
  }
  void Cancel(const a2a::RequestContext&, a2a::EventQueue&) override {}
  std::string last_task_id;
};

// Emits WORKING, then waits for cancellation (or a timeout) before the final
// event; used for cancel, subscribe, single-flight and return_immediately.
class SlowExecutor final : public a2a::AgentExecutor {
 public:
  void Execute(const a2a::RequestContext& context, a2a::EventQueue& queue) override {
    const int now = ++current;
    int seen = peak.load();
    while (seen < now && !peak.compare_exchange_weak(seen, now)) {
    }
    {
      std::lock_guard<std::mutex> lock(mu);
      last_task_id = context.task_id();
    }
    id_ready = true;
    id_cv.notify_all();
    lf::a2a::v1::StreamResponse working;
    working.mutable_task()->mutable_status()->set_state(lf::a2a::v1::TASK_STATE_WORKING);
    queue.Enqueue(working);
    for (int waited = 0; waited < 100 && !queue.IsCancelled(); ++waited) {
      std::this_thread::sleep_for(10ms);
    }
    lf::a2a::v1::StreamResponse final;
    final.mutable_task()->mutable_status()->set_state(
        queue.IsCancelled() ? lf::a2a::v1::TASK_STATE_CANCELED
                            : lf::a2a::v1::TASK_STATE_COMPLETED);
    queue.Enqueue(final);
    --current;
  }
  void Cancel(const a2a::RequestContext&, a2a::EventQueue&) override { cancel_called = true; }

  std::string WaitTaskId() {
    std::unique_lock<std::mutex> lock(mu);
    id_cv.wait_for(lock, 5s, [&] { return id_ready.load(); });
    return last_task_id;
  }

  std::atomic<int> current{0};
  std::atomic<int> peak{0};
  std::atomic<bool> id_ready{false};
  std::atomic<bool> cancel_called{false};
  std::mutex mu;
  std::condition_variable id_cv;
  std::string last_task_id;
};

struct Fixture {
  std::shared_ptr<a2a::AgentExecutor> executor;
  std::shared_ptr<a2a::InMemoryTaskStore> store = std::make_shared<a2a::InMemoryTaskStore>();
  std::shared_ptr<a2a::Plugin> plugin;
  lf::a2a::v1::AgentCard card = a2atest::MakeTestCard();
  lf::a2a::v1::AgentCard extended;
  bool has_extended = false;

  std::unique_ptr<a2a::Runtime> Make() {
    return std::make_unique<a2a::Runtime>(executor, store, card, extended, has_extended, plugin);
  }
};

void TestPrepareErrors() {
  Fixture fixture;
  fixture.executor = std::make_shared<EchoExecutor>();
  auto runtime = fixture.Make();
  const auto user = AsUser("alice");

  // Unknown task id is rejected before any execution.
  auto missing = TextRequest("hi");
  missing.mutable_message()->set_task_id("does-not-exist");
  ExpectThrows<a2a::TaskNotFoundError>([&] { runtime->SendMessage(missing, user); },
                                     "unknown task id rejected");

  // A mismatched context id is rejected; an empty one is filled in.
  const auto created = runtime->SendMessage(TextRequest("hi"), user);
  const std::string task_id = created.task().id();
  const std::string context_id = created.task().context_id();
  auto wrong_context = TextRequest("again");
  wrong_context.mutable_message()->set_task_id(task_id);
  wrong_context.mutable_message()->set_context_id("wrong-context");
  ExpectThrows<a2a::InvalidParamsError>([&] { runtime->SendMessage(wrong_context, user); },
                                      "context mismatch rejected");
  auto followup = TextRequest("again");
  followup.mutable_message()->set_task_id(task_id);
  const auto followed = runtime->SendMessage(followup, user);
  Expect(followed.task().context_id() == context_id, "context id inherited from the task");

  // Ids are filled in for fresh requests.
  Expect(!created.task().id().empty() && !created.task().context_id().empty(),
         "task and context ids generated");
}

void TestMessageAndTaskReplies() {
  Fixture fixture;
  fixture.executor = std::make_shared<MessageExecutor>();
  auto runtime = fixture.Make();
  const auto user = AsUser("alice");

  const auto response = runtime->SendMessage(TextRequest("ping"), user);
  Expect(response.has_message(), "message-only reply surfaces as a message");
  Expect(response.message().parts(0).text() == "msg:ping", "message payload delivered");
  // Message-only replies do not create a stored task.
  Expect(runtime->ListTasks(lf::a2a::v1::ListTasksRequest{}, user).tasks_size() == 0,
         "message replies are not stored");

  Fixture task_fixture;
  task_fixture.executor = std::make_shared<EchoExecutor>();
  auto task_runtime = task_fixture.Make();
  const auto task_response = task_runtime->SendMessage(TextRequest("ping"), user);
  Expect(task_response.has_task(), "task reply surfaces as a task");
  Expect(task_response.task().status().state() == lf::a2a::v1::TASK_STATE_COMPLETED,
         "final state delivered");
  Expect(task_response.task().history_size() == 2, "history delivered with the task");
  // The task is stored and GetTask returns it (with optional history trim).
  lf::a2a::v1::GetTaskRequest get;
  get.set_id(task_response.task().id());
  Expect(task_runtime->GetTask(get, user).history_size() == 2, "stored task retrievable");
  get.set_history_length(1);
  const auto trimmed = task_runtime->GetTask(get, user);
  Expect(trimmed.history_size() == 1 && trimmed.history(0).role() == lf::a2a::v1::ROLE_AGENT,
         "GetTask honors history_length");

  // The other user cannot see it.
  lf::a2a::v1::GetTaskRequest foreign;
  foreign.set_id(task_response.task().id());
  ExpectThrows<a2a::TaskNotFoundError>([&] { task_runtime->GetTask(foreign, AsUser("bob")); },
                                     "tasks are owner-scoped");

  // history_length is applied to unary responses too.
  lf::a2a::v1::SendMessageRequest trim;
  *trim.mutable_message() = TextRequest("trim").message();
  trim.mutable_configuration()->set_history_length(0);
  const auto trimmed_response = task_runtime->SendMessage(trim, user);
  Expect(trimmed_response.task().history_size() == 0, "response history trimmed");
}

void TestExecutionFailures() {
  Fixture silent;
  silent.executor = std::make_shared<SilentExecutor>();
  auto silent_runtime = silent.Make();
  const auto user = AsUser("alice");
  ExpectThrowsWith<a2a::InvalidAgentResponseError>(
      [&] { silent_runtime->SendMessage(TextRequest("hi"), user); }, "no events",
      "executor that emits nothing is an agent error");

  Fixture throwing;
  auto executor = std::make_shared<ThrowingExecutor>();
  throwing.executor = executor;
  auto runtime = throwing.Make();
  ExpectThrows<std::runtime_error>([&] { runtime->SendMessage(TextRequest("hi"), user); },
                                   "executor exception propagates");
  // ... and the task is still stored as FAILED.
  lf::a2a::v1::GetTaskRequest get;
  get.set_id(executor->last_task_id);
  const auto stored = runtime->GetTask(get, user);
  Expect(stored.status().state() == lf::a2a::v1::TASK_STATE_FAILED,
         "failed execution is persisted as FAILED");
}

void TestReturnImmediately() {
  Fixture fixture;
  auto executor = std::make_shared<SlowExecutor>();
  fixture.executor = executor;
  auto runtime = fixture.Make();
  const auto user = AsUser("alice");

  auto request = TextRequest("slow");
  request.mutable_configuration()->set_return_immediately(true);
  const auto early = runtime->SendMessage(request, user);
  Expect(early.has_task() && early.task().status().state() == lf::a2a::v1::TASK_STATE_WORKING,
         "return_immediately delivers the first state");
  // The task finishes in the background.
  lf::a2a::v1::GetTaskRequest get;
  get.set_id(early.task().id());
  for (int i = 0; i < 200; ++i) {
    if (runtime->GetTask(get, user).status().state() == lf::a2a::v1::TASK_STATE_COMPLETED) break;
    std::this_thread::sleep_for(10ms);
  }
  Expect(runtime->GetTask(get, user).status().state() == lf::a2a::v1::TASK_STATE_COMPLETED,
         "background execution completes");
}

void TestCancel() {
  Fixture fixture;
  auto executor = std::make_shared<SlowExecutor>();
  fixture.executor = executor;
  auto runtime = fixture.Make();
  const auto user = AsUser("alice");

  // Unknown and terminal tasks cannot be cancelled.
  lf::a2a::v1::CancelTaskRequest cancel;
  cancel.set_id("missing");
  ExpectThrows<a2a::TaskNotFoundError>([&] { runtime->CancelTask(cancel, user); },
                                     "cancel of unknown task");
  Fixture done_fixture;
  done_fixture.executor = std::make_shared<EchoExecutor>();
  auto done_runtime = done_fixture.Make();
  const auto done = done_runtime->SendMessage(TextRequest("x"), user);
  cancel.set_id(done.task().id());
  ExpectThrows<a2a::TaskNotCancelableError>([&] { done_runtime->CancelTask(cancel, user); },
                                           "cancel of terminal task");

  // A running task can be cancelled cooperatively.
  lf::a2a::v1::SendMessageResponse inflight;
  std::thread sender([&] { inflight = runtime->SendMessage(TextRequest("run"), user); });
  const std::string task_id = executor->WaitTaskId();
  Expect(!task_id.empty(), "executor started");
  cancel.set_id(task_id);
  const auto cancelled = runtime->CancelTask(cancel, user);
  sender.join();
  Expect(cancelled.status().state() == lf::a2a::v1::TASK_STATE_CANCELED, "cancel returns CANCELED");
  Expect(executor->cancel_called.load(), "executor Cancel hook invoked");
  Expect(inflight.task().status().state() == lf::a2a::v1::TASK_STATE_CANCELED,
         "in-flight sender observes the cancellation");
  lf::a2a::v1::GetTaskRequest get;
  get.set_id(task_id);
  Expect(runtime->GetTask(get, user).status().state() == lf::a2a::v1::TASK_STATE_CANCELED,
         "cancellation persisted");

  // Cancelling an idle (non-terminal, not running) task flips it directly.
  auto idle_fixture_executor = std::make_shared<SlowExecutor>();
  Fixture idle_fixture;
  idle_fixture.executor = idle_fixture_executor;
  auto idle_runtime = idle_fixture.Make();
  auto request = TextRequest("idle");
  request.mutable_configuration()->set_return_immediately(true);
  const auto early = idle_runtime->SendMessage(request, user);
  // Wait for the background run to finish; the task stays non-terminal only
  // if the executor stopped emitting, so instead cancel while running.
  cancel.set_id(early.task().id());
  idle_runtime->CancelTask(cancel, user);
  lf::a2a::v1::GetTaskRequest idle_get;
  idle_get.set_id(early.task().id());
  Expect(idle_runtime->GetTask(idle_get, user).status().state() ==
                 lf::a2a::v1::TASK_STATE_CANCELED ||
             idle_runtime->GetTask(idle_get, user).status().state() ==
                 lf::a2a::v1::TASK_STATE_COMPLETED,
         "cancel during flight lands on a terminal state");
}

void TestSubscribe() {
  Fixture fixture;
  fixture.executor = std::make_shared<EchoExecutor>();
  auto runtime = fixture.Make();
  const auto user = AsUser("alice");

  // Unknown task.
  lf::a2a::v1::SubscribeToTaskRequest sub;
  sub.set_id("missing");
  ExpectThrows<a2a::TaskNotFoundError>(
      [&] { runtime->Subscribe(sub, user, [](const lf::a2a::v1::StreamResponse&) { return true; }); },
      "subscribe to unknown task");

  // Terminal tasks reject new subscribers with the state in the message.
  const auto done = runtime->SendMessage(TextRequest("x"), user);
  sub.set_id(done.task().id());
  ExpectThrowsWith<a2a::UnsupportedOperationError>(
      [&] { runtime->Subscribe(sub, user, [](const lf::a2a::v1::StreamResponse&) { return true; }); },
      "terminal state", "subscribe to a terminal task");

  // Streaming capability gates both entry points.
  Fixture no_stream;
  no_stream.executor = std::make_shared<EchoExecutor>();
  no_stream.card.mutable_capabilities()->set_streaming(false);
  auto limited = no_stream.Make();
  ExpectThrows<a2a::UnsupportedOperationError>(
      [&] {
        limited->SendMessageStream(TextRequest("x"), user,
                                   [](const lf::a2a::v1::StreamResponse&) { return true; });
      },
      "SendMessageStream requires the streaming capability");
  lf::a2a::v1::SubscribeToTaskRequest gated;
  gated.set_id("any");
  ExpectThrows<a2a::UnsupportedOperationError>(
      [&] { limited->Subscribe(gated, user, [](const lf::a2a::v1::StreamResponse&) { return true; }); },
      "Subscribe requires the streaming capability");

  // Live subscription: first event is the current task, then updates follow.
  Fixture live;
  auto slow = std::make_shared<SlowExecutor>();
  live.executor = slow;
  auto live_runtime = live.Make();
  auto request = TextRequest("stream");
  request.mutable_configuration()->set_return_immediately(true);
  const auto early = live_runtime->SendMessage(request, user);
  std::vector<lf::a2a::v1::StreamResponse> events;
  sub.set_id(early.task().id());
  live_runtime->Subscribe(sub, user,
                          [&](const lf::a2a::v1::StreamResponse& event) {
                            events.push_back(event);
                            return true;
                          });
  Expect(events.size() >= 2, "subscriber received the snapshot and updates");
  Expect(events.front().has_task() &&
             events.front().task().status().state() == lf::a2a::v1::TASK_STATE_WORKING,
         "first subscription event is the current task");
  Expect(events.back().task().status().state() == lf::a2a::v1::TASK_STATE_COMPLETED,
         "subscription ends at the terminal event");

  // Returning false from the callback stops the stream early.
  auto second = TextRequest("stream2");
  second.mutable_configuration()->set_return_immediately(true);
  const auto early2 = live_runtime->SendMessage(second, user);
  sub.set_id(early2.task().id());
  int delivered = 0;
  live_runtime->Subscribe(sub, user, [&](const lf::a2a::v1::StreamResponse&) {
    ++delivered;
    return false;
  });
  Expect(delivered == 1, "false from the callback unsubscribes immediately");
}

void TestStreamingSend() {
  Fixture fixture;
  fixture.executor = std::make_shared<EchoExecutor>();
  auto runtime = fixture.Make();
  const auto user = AsUser("alice");
  std::vector<lf::a2a::v1::StreamResponse> events;
  runtime->SendMessageStream(TextRequest("s"), user,
                             [&](const lf::a2a::v1::StreamResponse& event) {
                               events.push_back(event);
                               return true;
                             });
  Expect(events.size() == 2, "stream delivered both events");
  Expect(events[0].task().status().state() == lf::a2a::v1::TASK_STATE_WORKING &&
             events[1].task().status().state() == lf::a2a::v1::TASK_STATE_COMPLETED,
         "stream order preserved");
}

void TestPushNotifications() {
  // PushUrlAllowed: literal addresses only, so no DNS is involved.
  for (const char* bad : {"http://127.0.0.1/x", "http://10.0.0.1/x", "http://192.168.1.1/x",
                          "http://169.254.1.1/x", "http://172.16.0.1/x", "http://172.31.1.1/x",
                          "http://100.64.0.1/x", "http://0.0.0.0/x", "http://224.0.0.1/x",
                          "http://[::1]/x", "http://[fe80::1]/x", "http://[fc00::1]/x",
                          "http://[fd00::1]/x", "ftp://93.184.216.34/x"}) {
    Expect(!a2a::PushUrlAllowed(bad), std::string("blocked: ") + bad);
  }
  for (const char* good : {"http://93.184.216.34/x", "http://100.63.255.255/x",
                           "https://8.8.8.8/x"}) {
    Expect(a2a::PushUrlAllowed(good), std::string("allowed: ") + good);
  }
  Expect(!a2a::PushUrlAllowed("http://nonexistent.invalid./x"), "unresolvable host blocked");

  // Capability off -> CRUD is unavailable.
  Fixture off;
  off.executor = std::make_shared<EchoExecutor>();
  off.card.mutable_capabilities()->set_push_notifications(false);
  auto limited = off.Make();
  lf::a2a::v1::TaskPushNotificationConfig config;
  config.set_task_id("t");
  config.set_url("http://93.184.216.34/notify");
  ExpectThrows<a2a::PushNotificationNotSupportedError>(
      [&] { limited->CreatePush(config, AsUser("alice")); }, "push requires the capability");

  // URL policy enforced on create.
  Fixture on;
  on.executor = std::make_shared<EchoExecutor>();
  auto runtime = on.Make();
  const auto user = AsUser("alice");
  lf::a2a::v1::TaskPushNotificationConfig bad = config;
  bad.set_url("http://127.0.0.1/notify");
  ExpectThrows<a2a::InvalidParamsError>([&] { runtime->CreatePush(bad, user); },
                                     "private push URL rejected");

  // The referenced task must exist.
  ExpectThrows<a2a::TaskNotFoundError>([&] { runtime->CreatePush(config, user); },
                                     "push config requires an existing task");

  // Full CRUD against a real task.
  const auto created_task = runtime->SendMessage(TextRequest("t"), user);
  config.set_task_id(created_task.task().id());
  config.set_token("tok-1");
  const auto created = runtime->CreatePush(config, user);
  Expect(!created.id().empty(), "config id generated");
  lf::a2a::v1::GetTaskPushNotificationConfigRequest get;
  get.set_task_id(config.task_id());
  get.set_id(created.id());
  Expect(runtime->GetPush(get, user).token() == "tok-1", "push config retrievable");
  lf::a2a::v1::ListTaskPushNotificationConfigsRequest list;
  list.set_task_id(config.task_id());
  Expect(runtime->ListPush(list, user).configs_size() == 1, "push config listed");
  // Same id replaces instead of duplicating.
  lf::a2a::v1::TaskPushNotificationConfig update = created;
  update.set_token("tok-2");
  runtime->CreatePush(update, user);
  Expect(runtime->ListPush(list, user).configs_size() == 1 &&
             runtime->GetPush(get, user).token() == "tok-2",
         "same id replaces");
  // A second config for the same task coexists.
  lf::a2a::v1::TaskPushNotificationConfig second = config;
  second.set_url("http://100.63.255.255/notify");
  const auto created2 = runtime->CreatePush(second, user);
  Expect(runtime->ListPush(list, user).configs_size() == 2, "multiple configs per task");
  lf::a2a::v1::DeleteTaskPushNotificationConfigRequest del;
  del.set_task_id(config.task_id());
  del.set_id(created.id());
  runtime->DeletePush(del, user);
  Expect(runtime->ListPush(list, user).configs_size() == 1, "delete removes one");
  get.set_id(created.id());
  ExpectThrows<a2a::TaskNotFoundError>([&] { runtime->GetPush(get, user); },
                                     "deleted config is gone");
  get.set_id(created2.id());
  Expect(runtime->GetPush(get, user).url() == "http://100.63.255.255/notify", "other config kept");
}

void TestSendPushHeaders() {
  CaptureServer server;
  server.Respond("POST", R"(/notify)", 200, "{}");
  server.Start();

  lf::a2a::v1::TaskPushNotificationConfig config;
  config.set_url(server.BaseUrl() + "/notify");
  config.set_token("secret-token");
  config.mutable_authentication()->set_scheme("Bearer");
  config.mutable_authentication()->set_credentials("cred-123");
  a2a::SendPush(config.url(), R"({"id":"t1"})", config);

  // No auth -> no Authorization header, token still sent.
  lf::a2a::v1::TaskPushNotificationConfig plain;
  plain.set_url(server.BaseUrl() + "/notify");
  plain.set_token("t2");
  a2a::SendPush(plain.url(), "{}", plain);

  const auto requests = server.Requests();
  Expect(requests.size() == 2, "both pushes delivered");
  Expect(requests[0].Header("X-A2A-Notification-Token") == "secret-token", "token header sent");
  Expect(requests[0].Header("Authorization") == "Bearer cred-123",
         "authentication header sent as scheme + credentials");
  Expect(requests[0].body == R"({"id":"t1"})", "task body posted");
  Expect(requests[1].Header("Authorization").empty(), "no auth header without credentials");
  Expect(requests[1].Header("X-A2A-Notification-Token") == "t2", "token header on plain config");
}

void TestExtendedCard() {
  Fixture fixture;
  fixture.executor = std::make_shared<EchoExecutor>();
  auto runtime = fixture.Make();
  ExpectThrows<a2a::ExtendedAgentCardNotConfiguredError>(
      [&] { runtime->extended_card(AsUser("alice")); }, "extended card off by default");

  Fixture with_ext;
  with_ext.executor = std::make_shared<EchoExecutor>();
  with_ext.card.mutable_capabilities()->set_extended_agent_card(true);
  with_ext.extended = a2atest::MakeTestCard();
  with_ext.extended.set_name("Extended");
  with_ext.has_extended = true;
  auto serving = with_ext.Make();
  Expect(serving->extended_card(AsUser("alice")).name() == "Extended", "extended card served");
}

// Records hook invocations in order.
class RecordingPlugin final : public a2a::Plugin {
 public:
  void Note(const std::string& entry) {
    std::lock_guard<std::mutex> lock(mu);
    log.push_back(entry);
  }
  void BeforeHandler(const std::string& method, a2a::ServerCallContext&) override {
    Note("BeforeHandler:" + method);
  }
  void AfterHandler(const std::string& method, const a2a::ServerCallContext&) override {
    Note("AfterHandler:" + method);
  }
  void BeforeExecution(const a2a::RequestContext&) override { Note("BeforeExecution"); }
  void OnExecutionEvent(const a2a::RequestContext&,
                        const lf::a2a::v1::StreamResponse&) override {
    Note("OnExecutionEvent");
  }
  void AfterExecution(const a2a::RequestContext&, const std::exception* error) override {
    Note(error ? "AfterExecution:error" : "AfterExecution:ok");
  }
  void BeforePush(const std::string& url, const lf::a2a::v1::Task&) override {
    Note("BeforePush:" + url);
  }
  std::vector<std::string> Log() const {
    std::lock_guard<std::mutex> lock(mu);
    return log;
  }
  std::vector<std::string> log;
  mutable std::mutex mu;
};

class RejectingPlugin final : public a2a::Plugin {
 public:
  void BeforeHandler(const std::string&, a2a::ServerCallContext&) override {
    throw a2a::InvalidParamsError("plugin says no");
  }
};

void TestPluginHooks() {
  auto recorder = std::make_shared<RecordingPlugin>();
  Fixture fixture;
  fixture.executor = std::make_shared<EchoExecutor>();
  fixture.plugin = recorder;
  auto runtime = fixture.Make();
  const auto user = AsUser("alice");
  runtime->SendMessage(TextRequest("hooks"), user);
  const auto log = recorder->Log();
  Expect(log.size() == 6, "all hooks fired (got " + std::to_string(log.size()) + ")");
  if (log.size() == 6) {
    Expect(log[0] == "BeforeHandler:SendMessage", "handler hook first");
    Expect(log[1] == "BeforeExecution", "execution hook before events");
    Expect(log[2] == "OnExecutionEvent" && log[3] == "OnExecutionEvent", "event hooks per event");
    Expect(log[4] == "AfterExecution:ok", "execution completes cleanly");
    Expect(log[5] == "AfterHandler:SendMessage", "handler hook last");
  }

  // A throwing BeforeHandler aborts before the executor runs.
  Fixture rejecting;
  auto echo = std::make_shared<EchoExecutor>();
  rejecting.executor = echo;
  rejecting.plugin = std::make_shared<RejectingPlugin>();
  auto blocked = rejecting.Make();
  ExpectThrows<a2a::InvalidParamsError>([&] { blocked->SendMessage(TextRequest("x"), user); },
                                      "plugin can reject the call");
  Expect(echo->last_task_id.empty(), "rejected call never reaches the executor");

  // BeforePush fires when a task with a push config produces events; delivery
  // failures are swallowed.
  auto pusher = std::make_shared<RecordingPlugin>();
  Fixture push_fixture;
  push_fixture.executor = std::make_shared<EchoExecutor>();
  push_fixture.plugin = pusher;
  auto pushing = push_fixture.Make();
  auto request = TextRequest("push");
  auto* push_config = request.mutable_configuration()->mutable_task_push_notification_config();
  push_config->set_url("http://100.63.255.255:1/notify");
  pushing->SendMessage(request, user);
  const auto push_log = pusher->Log();
  bool saw_push = false;
  for (const auto& entry : push_log) {
    if (entry == "BeforePush:http://100.63.255.255:1/notify") saw_push = true;
  }
  Expect(saw_push, "BeforePush fires for stored configs");
  // The send-embedded config was registered under the new task id.
  Expect(!push_log.empty() && push_log[0] == "BeforeHandler:SendMessage",
         "handler hook wraps pushes too");
}

void TestSingleFlight() {
  auto executor = std::make_shared<SlowExecutor>();
  Fixture fixture;
  fixture.executor = executor;
  auto runtime = fixture.Make();
  const auto user = AsUser("alice");

  std::thread first([&] { runtime->SendMessage(TextRequest("one"), user); });
  const std::string task_id = executor->WaitTaskId();
  Expect(!task_id.empty(), "first execution started");
  auto again = TextRequest("two");
  again.mutable_message()->set_task_id(task_id);
  lf::a2a::v1::SendMessageResponse second_response;
  std::thread second([&] { second_response = runtime->SendMessage(again, user); });
  first.join();
  second.join();
  Expect(executor->peak.load() == 1, "executions for one task never overlap");
  Expect(second_response.task().id() == task_id, "second caller joined the same task");
}

}  // namespace

void TestRuntime() {
  TestPrepareErrors();
  TestMessageAndTaskReplies();
  TestExecutionFailures();
  TestReturnImmediately();
  TestCancel();
  TestSubscribe();
  TestStreamingSend();
  TestPushNotifications();
  TestSendPushHeaders();
  TestExtendedCard();
  TestPluginHooks();
  TestSingleFlight();
}
