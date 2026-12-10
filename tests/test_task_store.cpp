// Task store battery, run identically over the in-memory and SQLite stores
// (mirrors a2a-python tests/server/tasks/... store tests, including the
// positional page-cursor semantics from a2a-python #1280).
#include "a2a/task_store.hpp"

#include <cstdio>
#include <filesystem>
#include <memory>
#include <set>
#include <string>
#include <vector>

#include "test_framework.hpp"
#include "util.hpp"

namespace {

using a2atest::Expect;
using a2atest::ExpectThrows;

a2a::ServerCallContext AsUser(const std::string& name) {
  a2a::ServerCallContext context;
  context.user_name = name;
  return context;
}

lf::a2a::v1::Task MakeTask(const std::string& id, const std::string& context,
                           lf::a2a::v1::TaskState state, std::int64_t ts_seconds, int ts_nanos) {
  lf::a2a::v1::Task task;
  task.set_id(id);
  task.set_context_id(context);
  task.mutable_status()->set_state(state);
  if (ts_seconds >= 0) {
    task.mutable_status()->mutable_timestamp()->set_seconds(ts_seconds);
    task.mutable_status()->mutable_timestamp()->set_nanos(ts_nanos);
  }
  return task;
}

std::vector<std::string> Ids(const lf::a2a::v1::ListTasksResponse& response) {
  std::vector<std::string> ids;
  for (const auto& task : response.tasks()) ids.push_back(task.id());
  return ids;
}

void TestCrudAndOwners(a2a::TaskStore* store) {
  const auto alice = AsUser("alice");
  const auto bob = AsUser("bob");
  const auto nobody = AsUser("");
  lf::a2a::v1::Task out;

  // Get on an empty store misses.
  Expect(!store->Get("missing", alice, &out), "get on empty store misses");

  // Save + round trip, including artifacts/history/metadata payloads.
  auto task = MakeTask("t-1", "ctx-1", lf::a2a::v1::TASK_STATE_WORKING, 1000, 5);
  auto* artifact = task.add_artifacts();
  artifact->set_artifact_id("a-1");
  artifact->add_parts()->set_text("artifact body");
  task.add_history()->set_message_id("h-1");
  (*task.mutable_metadata()->mutable_fields())["origin"].set_string_value("test");
  store->Save(task, alice);
  Expect(store->Get("t-1", alice, &out), "owner reads back");
  Expect(out.artifacts_size() == 1 && out.artifacts(0).parts(0).text() == "artifact body",
         "artifacts survive the round trip");
  Expect(out.history_size() == 1 && out.history(0).message_id() == "h-1",
         "history survives the round trip");
  Expect(out.metadata().fields().at("origin").string_value() == "test",
         "metadata survives the round trip");

  // Owner isolation: other users (and the empty user) cannot see it.
  Expect(!store->Get("t-1", bob, &out), "other user cannot read");
  Expect(!store->Get("t-1", nobody, &out), "anonymous cannot read a named user's task");
  lf::a2a::v1::ListTasksRequest list;
  Expect(store->List(list, bob).tasks_size() == 0, "other user's list is empty");
  store->Delete("t-1", bob);
  Expect(store->Get("t-1", alice, &out), "other user's delete is a no-op");

  // The same id under a different owner is a different task.
  auto bobs = MakeTask("t-1", "ctx-9", lf::a2a::v1::TASK_STATE_COMPLETED, 1000, 0);
  store->Save(bobs, bob);
  Expect(store->Get("t-1", bob, &out) && out.context_id() == "ctx-9", "same id, different owner");
  Expect(store->Get("t-1", alice, &out) && out.context_id() == "ctx-1", "original untouched");

  // Optimistic concurrency.
  std::int64_t version = 0;
  Expect(store->GetWithVersion("t-1", alice, &out, &version) && version == 1,
         "first save lands at version 1");
  out.mutable_status()->set_state(lf::a2a::v1::TASK_STATE_COMPLETED);
  std::int64_t next = 0;
  Expect(store->CompareAndSwap(out, 1, &next, alice) && next == 2, "cas with current version");
  Expect(!store->CompareAndSwap(out, 1, &next, alice), "cas with stale version fails");
  Expect(!store->CompareAndSwap(out, 2, &next, bob), "cas under the wrong owner fails");
  Expect(!store->CompareAndSwap(out, 0, &next, alice), "duplicate insert fails");
  auto fresh = MakeTask("t-new", "ctx", lf::a2a::v1::TASK_STATE_SUBMITTED, -1, 0);
  Expect(!store->CompareAndSwap(fresh, 3, &next, alice), "update of missing task fails");
  Expect(store->CompareAndSwap(fresh, 0, &next, alice) && next == 1, "explicit insert works");
  // Save() bumps the version too.
  store->Save(out, alice);
  Expect(store->GetWithVersion("t-1", alice, &out, &version) && version == 3,
         "Save increments the version");

  // Delete only affects the owner.
  store->Delete("t-1", alice);
  Expect(!store->Get("t-1", alice, &out), "owner delete removes");
  Expect(store->Get("t-1", bob, &out), "other owner's copy survives");
}

void Seed(a2a::TaskStore* store, const a2a::ServerCallContext& user) {
  // Six timestamped tasks (id order matches timestamp order for clarity) plus
  // two without timestamps; contexts and states vary for the filter tests.
  store->Save(MakeTask("t1", "c1", lf::a2a::v1::TASK_STATE_WORKING, 1000, 1), user);
  store->Save(MakeTask("t2", "c1", lf::a2a::v1::TASK_STATE_COMPLETED, 1000, 2), user);
  store->Save(MakeTask("t3", "c2", lf::a2a::v1::TASK_STATE_WORKING, 2000, 0), user);
  store->Save(MakeTask("t4", "c2", lf::a2a::v1::TASK_STATE_FAILED, 2000, 1), user);
  store->Save(MakeTask("t5", "c1", lf::a2a::v1::TASK_STATE_COMPLETED, 3000, 0), user);
  store->Save(MakeTask("t6", "c1", lf::a2a::v1::TASK_STATE_WORKING, 4000, 0), user);
  store->Save(MakeTask("u1", "c2", lf::a2a::v1::TASK_STATE_WORKING, -1, 0), user);
  store->Save(MakeTask("u2", "c1", lf::a2a::v1::TASK_STATE_COMPLETED, -1, 0), user);
}

void TestListOrderingAndFilters(a2a::TaskStore* store) {
  const auto user = AsUser("owner");
  Seed(store, user);

  // Sort order: timestamped first, newest first, untimestamped last (id desc).
  const auto all = store->List(lf::a2a::v1::ListTasksRequest{}, user);
  Expect(all.total_size() == 8, "total_size counts everything");
  Expect(all.page_size() == 50, "default page size is 50");
  const std::vector<std::string> want_order = {"t6", "t5", "t4", "t3", "t2", "t1", "u2", "u1"};
  Expect(Ids(all) == want_order, "sort: ts desc, untimestamped last (id desc)");

  // Filters.
  lf::a2a::v1::ListTasksRequest by_context;
  by_context.set_context_id("c1");
  Expect(Ids(store->List(by_context, user)) ==
             (std::vector<std::string>{"t6", "t5", "t2", "t1", "u2"}),
         "context filter");
  lf::a2a::v1::ListTasksRequest by_status;
  by_status.set_status(lf::a2a::v1::TASK_STATE_COMPLETED);
  Expect(Ids(store->List(by_status, user)) == (std::vector<std::string>{"t5", "t2", "u2"}),
         "status filter");
  lf::a2a::v1::ListTasksRequest both;
  both.set_context_id("c1");
  both.set_status(lf::a2a::v1::TASK_STATE_WORKING);
  Expect(Ids(store->List(both, user)) == (std::vector<std::string>{"t6", "t1"}),
         "combined filters");
  lf::a2a::v1::ListTasksRequest after;
  after.mutable_status_timestamp_after()->set_seconds(2000);
  after.mutable_status_timestamp_after()->set_nanos(0);
  Expect(Ids(store->List(after, user)) == (std::vector<std::string>{"t6", "t5", "t4", "t3"}),
         "timestamp_after keeps the boundary (>=)");
  after.mutable_status_timestamp_after()->set_nanos(1);
  Expect(Ids(store->List(after, user)) == (std::vector<std::string>{"t6", "t5", "t4"}),
         "nanosecond precision on the cutoff");

  // total_size reflects the filtered set, page_size echoes the request.
  lf::a2a::v1::ListTasksRequest filtered;
  filtered.set_context_id("c1");
  filtered.set_page_size(2);
  const auto filtered_page = store->List(filtered, user);
  Expect(filtered_page.total_size() == 5, "total_size reflects filters");
  Expect(filtered_page.page_size() == 2, "page_size echoed");
}

void TestListPageShapes(a2a::TaskStore* store) {
  const auto user = AsUser("pager");
  Seed(store, user);

  // Walk three pages of 3.
  std::vector<std::string> seen;
  lf::a2a::v1::ListTasksRequest page;
  page.set_page_size(3);
  for (int round = 0; round < 4; ++round) {
    const auto response = store->List(page, user);
    for (const auto& id : Ids(response)) seen.push_back(id);
    if (response.next_page_token().empty()) break;
    page.set_page_token(response.next_page_token());
  }
  Expect(seen == (std::vector<std::string>{"t6", "t5", "t4", "t3", "t2", "t1", "u2", "u1"}),
         "pagination walks every task once");
  std::set<std::string> unique(seen.begin(), seen.end());
  Expect(unique.size() == seen.size(), "no task appears twice");

  // Page size rules.
  lf::a2a::v1::ListTasksRequest zero;
  zero.set_page_size(0);
  ExpectThrows<a2a::InvalidParamsError>([&] { store->List(zero, user); },
                                      "page_size 0 rejected");
  lf::a2a::v1::ListTasksRequest negative;
  negative.set_page_size(-5);
  ExpectThrows<a2a::InvalidParamsError>([&] { store->List(negative, user); },
                                      "negative page_size rejected");
  lf::a2a::v1::ListTasksRequest huge;
  huge.set_page_size(200);
  Expect(store->List(huge, user).page_size() == 100, "page_size clamped to 100");

  // Malformed cursors are rejected; a well-formed but unknown position works.
  for (const char* bad : {"garbage", "1:abc:x", "2:100:x", "1:100:", ":100:x", "1::x"}) {
    lf::a2a::v1::ListTasksRequest request;
    request.set_page_token(bad);
    ExpectThrows<a2a::InvalidParamsError>([&] { store->List(request, user); },
                                          std::string("malformed cursor rejected: ") + bad);
  }
  // A cursor naming a position before the first task restarts the walk; one
  // past the last task yields an empty page.
  lf::a2a::v1::ListTasksRequest before_start;
  before_start.set_page_token("1:99999999999999:x");
  before_start.set_page_size(2);
  Expect(Ids(store->List(before_start, user)) == (std::vector<std::string>{"t6", "t5"}),
         "cursor before the first task restarts the walk");
  lf::a2a::v1::ListTasksRequest past_end;
  // "0:0:a" sorts after every task here: untimestamped tasks come last and
  // all their ids ("u1", "u2") are greater than "a".
  past_end.set_page_token("0:0:a");
  Expect(store->List(past_end, user).tasks_size() == 0,
         "cursor past the end yields an empty page");
}

void TestCursorResilience(a2a::TaskStore* store) {
  const auto user = AsUser("cursor");
  store->Save(MakeTask("k1", "c", lf::a2a::v1::TASK_STATE_WORKING, 1000, 0), user);
  store->Save(MakeTask("k2", "c", lf::a2a::v1::TASK_STATE_WORKING, 2000, 0), user);
  store->Save(MakeTask("k3", "c", lf::a2a::v1::TASK_STATE_WORKING, 3000, 0), user);
  store->Save(MakeTask("k4", "c", lf::a2a::v1::TASK_STATE_WORKING, 4000, 0), user);
  store->Save(MakeTask("k5", "c", lf::a2a::v1::TASK_STATE_WORKING, 5000, 0), user);

  // Page 1: [k5, k4]. The cursor names the position after k4.
  lf::a2a::v1::ListTasksRequest page;
  page.set_page_size(2);
  const auto first = store->List(page, user);
  Expect(Ids(first) == (std::vector<std::string>{"k5", "k4"}), "first page");
  Expect(!first.next_page_token().empty(), "continuation offered");
  const std::string token = first.next_page_token();

  // Deleting the boundary task must not lose or repeat rows (#1280).
  store->Delete("k4", user);
  page.set_page_token(token);
  const auto after_delete = store->List(page, user);
  Expect(Ids(after_delete) == (std::vector<std::string>{"k3", "k2"}),
         "cursor survives boundary deletion");
  Expect(after_delete.next_page_token().empty() == false, "more pages after deletion");

  // Re-saving the boundary task with a new timestamp (which moves it to the
  // front of the sort order) must not disturb the continuation either.
  auto moved = MakeTask("k4", "c", lf::a2a::v1::TASK_STATE_COMPLETED, 9000, 0);
  store->Save(moved, user);
  const auto after_update = store->List(page, user);
  Expect(Ids(after_update) == (std::vector<std::string>{"k3", "k2"}),
         "cursor survives boundary update");

  // The final page holds the last task and ends the walk.
  page.set_page_token(after_update.next_page_token());
  const auto last = store->List(page, user);
  Expect(Ids(last) == (std::vector<std::string>{"k1"}), "final page");
  Expect(last.next_page_token().empty(), "walk terminates");
}

void TestListPayloadControls(a2a::TaskStore* store) {
  const auto user = AsUser("payload");
  auto task = MakeTask("t-payload", "c", lf::a2a::v1::TASK_STATE_COMPLETED, 1000, 0);
  task.add_artifacts()->set_artifact_id("a");
  for (int i = 0; i < 4; ++i) task.add_history()->set_message_id("m" + std::to_string(i));
  store->Save(task, user);

  // include_artifacts defaults to stripping artifacts from list results.
  const auto stripped = store->List(lf::a2a::v1::ListTasksRequest{}, user);
  Expect(stripped.tasks(0).artifacts_size() == 0, "list strips artifacts by default");
  lf::a2a::v1::ListTasksRequest with_artifacts;
  with_artifacts.set_include_artifacts(true);
  Expect(store->List(with_artifacts, user).tasks(0).artifacts_size() == 1,
         "include_artifacts keeps them");

  // history_length trims to the most recent messages.
  lf::a2a::v1::ListTasksRequest history;
  history.set_history_length(2);
  const auto trimmed = store->List(history, user);
  Expect(trimmed.tasks(0).history_size() == 2 &&
             trimmed.tasks(0).history(0).message_id() == "m2",
         "history_length keeps the tail");
  lf::a2a::v1::ListTasksRequest no_history;
  no_history.set_history_length(0);
  Expect(store->List(no_history, user).tasks(0).history_size() == 0, "history_length 0 clears");

  // Get still returns the full payload regardless.
  lf::a2a::v1::Task full;
  Expect(store->Get("t-payload", user, &full) && full.artifacts_size() == 1 &&
             full.history_size() == 4,
         "Get is unaffected by list controls");
}

void RunBattery(const std::string& name, a2a::TaskStore* store) {
  (void)name;
  TestCrudAndOwners(store);
  TestListOrderingAndFilters(store);
  TestListPageShapes(store);
  TestCursorResilience(store);
  TestListPayloadControls(store);
}

void TestSqliteFilePersistence() {
  const auto path =
      std::filesystem::temp_directory_path() / ("a2a-store-test-" + a2a::NewUuid() + ".db");
  const std::string file = path.string();
  const auto user = AsUser("alice");
  {
    a2a::SqliteTaskStore store(file);
    auto task = MakeTask("persist", "ctx", lf::a2a::v1::TASK_STATE_COMPLETED, 1234, 9);
    task.add_history()->set_message_id("kept");
    store.Save(task, user);
    auto updated = MakeTask("persist", "ctx", lf::a2a::v1::TASK_STATE_COMPLETED, 1235, 0);
    updated.add_history()->set_message_id("kept");
    store.Save(updated, user);
  }
  {
    a2a::SqliteTaskStore reopened(file);
    lf::a2a::v1::Task out;
    std::int64_t version = 0;
    Expect(reopened.GetWithVersion("persist", user, &out, &version),
           "task survives reopening the database file");
    Expect(version == 2, "version survives reopening");
    Expect(out.history_size() == 1 && out.status().timestamp().seconds() == 1235,
           "latest payload survives reopening");
  }
  std::error_code ec;
  std::filesystem::remove(path, ec);
  Expect(!ec, "temp database removed");
}

}  // namespace

void TestTaskStores() {
  a2a::InMemoryTaskStore memory;
  RunBattery("in-memory", &memory);
  a2a::SqliteTaskStore sqlite(":memory:");
  RunBattery("sqlite", &sqlite);
  TestSqliteFilePersistence();
}
