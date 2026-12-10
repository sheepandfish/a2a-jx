#include "a2a/task_store.hpp"

#include "a2a/constants.hpp"
#include "util.hpp"

#include <sqlite3.h>

#include <algorithm>
#include <map>
#include <mutex>
#include <utility>

namespace a2a {
namespace {

struct Stored {
  lf::a2a::v1::Task task;
  std::int64_t version = 0;
};

std::int64_t TimestampNs(const lf::a2a::v1::Task& task) {
  if (!task.has_status() || !task.status().has_timestamp()) return 0;
  const auto& ts = task.status().timestamp();
  return static_cast<std::int64_t>(ts.seconds()) * 1000000000LL + ts.nanos();
}

bool HasTimestamp(const lf::a2a::v1::Task& task) {
  return task.has_status() && task.status().has_timestamp();
}

bool SortLess(const lf::a2a::v1::Task& a, const lf::a2a::v1::Task& b) {
  const bool ha = HasTimestamp(a);
  const bool hb = HasTimestamp(b);
  if (ha != hb) return ha && !hb;
  if (ha && TimestampNs(a) != TimestampNs(b)) return TimestampNs(a) > TimestampNs(b);
  return a.id() > b.id();
}

std::string EncodeCursor(const lf::a2a::v1::Task& task) {
  return std::string(HasTimestamp(task) ? "1:" : "0:") +
         std::to_string(TimestampNs(task)) + ":" + task.id();
}

lf::a2a::v1::ListTasksResponse ListFrom(std::vector<lf::a2a::v1::Task> tasks,
                                        const lf::a2a::v1::ListTasksRequest& request) {
  if (!request.context_id().empty()) {
    tasks.erase(std::remove_if(tasks.begin(), tasks.end(),
                               [&](const lf::a2a::v1::Task& task) {
                                 return task.context_id() != request.context_id();
                               }),
                tasks.end());
  }
  if (request.status() != lf::a2a::v1::TASK_STATE_UNSPECIFIED) {
    tasks.erase(std::remove_if(tasks.begin(), tasks.end(),
                               [&](const lf::a2a::v1::Task& task) {
                                 return task.status().state() != request.status();
                               }),
                tasks.end());
  }
  if (request.has_status_timestamp_after()) {
    const auto& after = request.status_timestamp_after();
    const std::int64_t cutoff =
        static_cast<std::int64_t>(after.seconds()) * 1000000000LL + after.nanos();
    tasks.erase(std::remove_if(tasks.begin(), tasks.end(),
                               [&](const lf::a2a::v1::Task& task) {
                                 return !HasTimestamp(task) || TimestampNs(task) < cutoff;
                               }),
                tasks.end());
  }
  std::sort(tasks.begin(), tasks.end(), SortLess);
  int page_size = kDefaultListTasksPageSize;
  if (request.has_page_size()) page_size = request.page_size();
  if (page_size < 1) throw InvalidParamsError("page_size must be at least 1");
  if (page_size > kMaxListTasksPageSize) page_size = kMaxListTasksPageSize;

  std::size_t start = 0;
  if (!request.page_token().empty()) {
    // Cursor format "1:<ns>:<id>" (timestamped task) or "0:<ns>:<id>". The
    // cursor names a *position* in the sort order rather than a task lookup,
    // so a page token stays valid when the boundary task is later updated or
    // deleted (a2a-python #1280). Malformed tokens are rejected.
    const std::string& token = request.page_token();
    const auto first_colon = token.find(':');
    const auto second_colon =
        first_colon == std::string::npos ? std::string::npos : token.find(':', first_colon + 1);
    bool valid = first_colon == 1 && (token[0] == '0' || token[0] == '1') &&
                 second_colon != std::string::npos && second_colon + 1 < token.size();
    bool cursor_has_ts = false;
    std::int64_t cursor_ns = 0;
    std::string cursor_id;
    if (valid) {
      try {
        cursor_ns = std::stoll(token.substr(first_colon + 1, second_colon - first_colon - 1));
      } catch (const std::exception&) {
        valid = false;
      }
      cursor_has_ts = token[0] == '1';
      cursor_id = token.substr(second_colon + 1);
    }
    if (!valid) throw InvalidParamsError("invalid page token");
    // Sort keys (has timestamp, timestamp, id) are ordered descending; the
    // next page starts at the first task whose key sorts strictly after the
    // cursor position.
    const auto after_cursor = [&](const lf::a2a::v1::Task& task) {
      const bool has = HasTimestamp(task);
      if (has != cursor_has_ts) return !has;
      const std::int64_t ns = TimestampNs(task);
      if (ns != cursor_ns) return ns < cursor_ns;
      return task.id() < cursor_id;
    };
    while (start < tasks.size() && !after_cursor(tasks[start])) ++start;
  }
  lf::a2a::v1::ListTasksResponse response;
  response.set_total_size(static_cast<int>(tasks.size()));
  response.set_page_size(page_size);
  for (std::size_t i = start; i < tasks.size() && response.tasks_size() < page_size; ++i) {
    lf::a2a::v1::Task copy = tasks[i];
    if (!request.include_artifacts()) copy.clear_artifacts();
    if (request.has_history_length()) {
      ApplyHistoryLength(&copy, request.history_length(), true);
    }
    *response.add_tasks() = copy;
  }
  if (start + static_cast<std::size_t>(response.tasks_size()) < tasks.size()) {
    const auto& last = response.tasks(response.tasks_size() - 1);
    response.set_next_page_token(EncodeCursor(last));
  }
  return response;
}

std::string OwnerOf(const ServerCallContext& context) { return context.user_name; }

}  // namespace

TaskStore::~TaskStore() = default;

bool TaskStore::GetWithVersion(const std::string& task_id,
                               const ServerCallContext& context,
                               lf::a2a::v1::Task* out,
                               std::int64_t* version) const {
  if (!Get(task_id, context, out)) return false;
  if (version) *version = 0;
  return true;
}

bool TaskStore::CompareAndSwap(const lf::a2a::v1::Task& task,
                               std::int64_t,
                               std::int64_t* new_version,
                               const ServerCallContext& context) {
  Save(task, context);
  if (new_version) *new_version = 1;
  return true;
}

struct InMemoryTaskStore::Impl {
  mutable std::mutex mu;
  std::map<std::string, std::map<std::string, Stored>> by_owner;
};

InMemoryTaskStore::InMemoryTaskStore() : impl_(std::make_unique<Impl>()) {}
InMemoryTaskStore::~InMemoryTaskStore() = default;

void InMemoryTaskStore::Save(const lf::a2a::v1::Task& task,
                             const ServerCallContext& context) {
  std::int64_t version = 0;
  lf::a2a::v1::Task existing;
  if (GetWithVersion(task.id(), context, &existing, &version)) {
    CompareAndSwap(task, version, nullptr, context);
    return;
  }
  CompareAndSwap(task, 0, nullptr, context);
}

bool InMemoryTaskStore::Get(const std::string& task_id,
                            const ServerCallContext& context,
                            lf::a2a::v1::Task* out) const {
  return GetWithVersion(task_id, context, out, nullptr);
}

bool InMemoryTaskStore::GetWithVersion(const std::string& task_id,
                                       const ServerCallContext& context,
                                       lf::a2a::v1::Task* out,
                                       std::int64_t* version) const {
  std::lock_guard<std::mutex> lock(impl_->mu);
  const auto owner = impl_->by_owner.find(OwnerOf(context));
  if (owner == impl_->by_owner.end()) return false;
  const auto found = owner->second.find(task_id);
  if (found == owner->second.end()) return false;
  if (out) *out = found->second.task;
  if (version) *version = found->second.version;
  return true;
}

bool InMemoryTaskStore::CompareAndSwap(const lf::a2a::v1::Task& task,
                                       std::int64_t expected_version,
                                       std::int64_t* new_version,
                                       const ServerCallContext& context) {
  std::lock_guard<std::mutex> lock(impl_->mu);
  auto& bucket = impl_->by_owner[OwnerOf(context)];
  auto found = bucket.find(task.id());
  if (expected_version == 0) {
    if (found != bucket.end()) return false;
    Stored stored;
    stored.task = task;
    stored.version = 1;
    bucket[task.id()] = stored;
    if (new_version) *new_version = 1;
    return true;
  }
  if (found == bucket.end() || found->second.version != expected_version) return false;
  found->second.task = task;
  found->second.version = expected_version + 1;
  if (new_version) *new_version = found->second.version;
  return true;
}

lf::a2a::v1::ListTasksResponse InMemoryTaskStore::List(
    const lf::a2a::v1::ListTasksRequest& request,
    const ServerCallContext& context) const {
  std::vector<lf::a2a::v1::Task> tasks;
  {
    std::lock_guard<std::mutex> lock(impl_->mu);
    const auto owner = impl_->by_owner.find(OwnerOf(context));
    if (owner != impl_->by_owner.end()) {
      for (const auto& entry : owner->second) tasks.push_back(entry.second.task);
    }
  }
  return ListFrom(std::move(tasks), request);
}

void InMemoryTaskStore::Delete(const std::string& task_id,
                               const ServerCallContext& context) {
  std::lock_guard<std::mutex> lock(impl_->mu);
  auto owner = impl_->by_owner.find(OwnerOf(context));
  if (owner == impl_->by_owner.end()) return;
  owner->second.erase(task_id);
}

struct SqliteTaskStore::Impl {
  explicit Impl(const std::string& path) {
    if (sqlite3_open(path.c_str(), &db) != SQLITE_OK) {
      throw InternalError(std::string("failed to open sqlite database: ") + path);
    }
    const char* sql =
        "CREATE TABLE IF NOT EXISTS tasks ("
        "id TEXT NOT NULL,"
        "context_id TEXT NOT NULL,"
        "kind TEXT NOT NULL DEFAULT 'task',"
        "owner TEXT NOT NULL DEFAULT '',"
        "last_updated TEXT,"
        "status TEXT NOT NULL,"
        "artifacts TEXT,"
        "history TEXT,"
        "protocol_version TEXT,"
        "metadata TEXT,"
        "version INTEGER NOT NULL DEFAULT 1,"
        "PRIMARY KEY (id, owner))";
    char* error = nullptr;
    if (sqlite3_exec(db, sql, nullptr, nullptr, &error) != SQLITE_OK) {
      std::string message = error ? error : "sqlite schema error";
      sqlite3_free(error);
      throw InternalError(message);
    }
  }
  ~Impl() {
    if (db) sqlite3_close(db);
  }
  sqlite3* db = nullptr;
  mutable std::mutex mu;
};

SqliteTaskStore::SqliteTaskStore(const std::string& path)
    : impl_(std::make_unique<Impl>(path)) {}
SqliteTaskStore::~SqliteTaskStore() = default;

namespace {

void BindTask(sqlite3_stmt* stmt, const lf::a2a::v1::Task& task, const std::string& owner,
              std::int64_t version) {
  lf::a2a::v1::TaskStatus status = task.status();
  lf::a2a::v1::Task artifacts_only;
  for (const auto& artifact : task.artifacts()) *artifacts_only.add_artifacts() = artifact;
  lf::a2a::v1::Task history_only;
  for (const auto& message : task.history()) *history_only.add_history() = message;
  const std::string status_json = ToJson(status);
  const std::string artifacts_json = task.artifacts_size() ? ToJson(artifacts_only) : "[]";
  const std::string history_json = task.history_size() ? ToJson(history_only) : "[]";
  const std::string metadata_json = task.has_metadata() ? ToJson(task.metadata()) : "";
  sqlite3_bind_text(stmt, 1, task.id().c_str(), -1, SQLITE_TRANSIENT);
  sqlite3_bind_text(stmt, 2, task.context_id().c_str(), -1, SQLITE_TRANSIENT);
  sqlite3_bind_text(stmt, 3, "task", -1, SQLITE_STATIC);
  sqlite3_bind_text(stmt, 4, owner.c_str(), -1, SQLITE_TRANSIENT);
  sqlite3_bind_text(stmt, 5, "", -1, SQLITE_STATIC);
  sqlite3_bind_text(stmt, 6, status_json.c_str(), -1, SQLITE_TRANSIENT);
  sqlite3_bind_text(stmt, 7, artifacts_json.c_str(), -1, SQLITE_TRANSIENT);
  sqlite3_bind_text(stmt, 8, history_json.c_str(), -1, SQLITE_TRANSIENT);
  sqlite3_bind_text(stmt, 9, "1.0", -1, SQLITE_STATIC);
  if (metadata_json.empty()) sqlite3_bind_null(stmt, 10);
  else sqlite3_bind_text(stmt, 10, metadata_json.c_str(), -1, SQLITE_TRANSIENT);
  sqlite3_bind_int64(stmt, 11, version);
}

lf::a2a::v1::Task ReadTask(sqlite3_stmt* stmt) {
  lf::a2a::v1::Task task;
  task.set_id(reinterpret_cast<const char*>(sqlite3_column_text(stmt, 0)));
  task.set_context_id(reinterpret_cast<const char*>(sqlite3_column_text(stmt, 1)));
  const char* status = reinterpret_cast<const char*>(sqlite3_column_text(stmt, 2));
  if (status && *status) FromJson(status, task.mutable_status());
  const char* artifacts = reinterpret_cast<const char*>(sqlite3_column_text(stmt, 3));
  if (artifacts && *artifacts && std::string(artifacts) != "[]") {
    lf::a2a::v1::Task wrapper;
    FromJson(artifacts, &wrapper);
    for (const auto& artifact : wrapper.artifacts()) *task.add_artifacts() = artifact;
  }
  const char* history = reinterpret_cast<const char*>(sqlite3_column_text(stmt, 4));
  if (history && *history && std::string(history) != "[]") {
    lf::a2a::v1::Task wrapper;
    FromJson(history, &wrapper);
    for (const auto& message : wrapper.history()) *task.add_history() = message;
  }
  if (sqlite3_column_type(stmt, 5) != SQLITE_NULL) {
    const char* metadata = reinterpret_cast<const char*>(sqlite3_column_text(stmt, 5));
    if (metadata && *metadata) FromJson(metadata, task.mutable_metadata());
  }
  return task;
}

}  // namespace

void SqliteTaskStore::Save(const lf::a2a::v1::Task& task,
                           const ServerCallContext& context) {
  std::int64_t version = 0;
  lf::a2a::v1::Task existing;
  if (GetWithVersion(task.id(), context, &existing, &version)) {
    if (!CompareAndSwap(task, version, nullptr, context)) {
      throw InternalError("concurrent task modification");
    }
    return;
  }
  if (!CompareAndSwap(task, 0, nullptr, context)) {
    throw InternalError("concurrent task modification");
  }
}

bool SqliteTaskStore::Get(const std::string& task_id, const ServerCallContext& context,
                          lf::a2a::v1::Task* out) const {
  return GetWithVersion(task_id, context, out, nullptr);
}

bool SqliteTaskStore::GetWithVersion(const std::string& task_id,
                                     const ServerCallContext& context,
                                     lf::a2a::v1::Task* out,
                                     std::int64_t* version) const {
  std::lock_guard<std::mutex> lock(impl_->mu);
  sqlite3_stmt* stmt = nullptr;
  const char* sql =
      "SELECT id, context_id, status, artifacts, history, metadata, version "
      "FROM tasks WHERE id = ? AND ifnull(owner, '') = ?";
  if (sqlite3_prepare_v2(impl_->db, sql, -1, &stmt, nullptr) != SQLITE_OK) {
    throw InternalError("sqlite prepare failed");
  }
  const std::string owner = OwnerOf(context);
  sqlite3_bind_text(stmt, 1, task_id.c_str(), -1, SQLITE_TRANSIENT);
  sqlite3_bind_text(stmt, 2, owner.c_str(), -1, SQLITE_TRANSIENT);
  const int rc = sqlite3_step(stmt);
  if (rc != SQLITE_ROW) {
    sqlite3_finalize(stmt);
    return false;
  }
  if (out) *out = ReadTask(stmt);
  if (version) *version = sqlite3_column_int64(stmt, 6);
  sqlite3_finalize(stmt);
  return true;
}

bool SqliteTaskStore::CompareAndSwap(const lf::a2a::v1::Task& task,
                                     std::int64_t expected_version,
                                     std::int64_t* new_version,
                                     const ServerCallContext& context) {
  std::lock_guard<std::mutex> lock(impl_->mu);
  const std::string owner = OwnerOf(context);
  if (expected_version == 0) {
    sqlite3_stmt* stmt = nullptr;
    const char* sql =
        "INSERT INTO tasks (id, context_id, kind, owner, last_updated, status, "
        "artifacts, history, protocol_version, metadata, version) "
        "VALUES (?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?)";
    if (sqlite3_prepare_v2(impl_->db, sql, -1, &stmt, nullptr) != SQLITE_OK) {
      throw InternalError("sqlite prepare failed");
    }
    BindTask(stmt, task, owner, 1);
    const int rc = sqlite3_step(stmt);
    sqlite3_finalize(stmt);
    if (rc != SQLITE_DONE) return false;
    if (new_version) *new_version = 1;
    return true;
  }
  sqlite3_stmt* stmt = nullptr;
  const char* sql =
      "UPDATE tasks SET context_id = ?, kind = ?, owner = ?, last_updated = ?, "
      "status = ?, artifacts = ?, history = ?, protocol_version = ?, metadata = ?, "
      "version = version + 1 WHERE id = ? AND ifnull(owner, '') = ? AND version = ?";
  if (sqlite3_prepare_v2(impl_->db, sql, -1, &stmt, nullptr) != SQLITE_OK) {
    throw InternalError("sqlite prepare failed");
  }
  lf::a2a::v1::TaskStatus status = task.status();
  lf::a2a::v1::Task artifacts_only;
  for (const auto& artifact : task.artifacts()) *artifacts_only.add_artifacts() = artifact;
  lf::a2a::v1::Task history_only;
  for (const auto& message : task.history()) *history_only.add_history() = message;
  const std::string status_json = ToJson(status);
  const std::string artifacts_json = task.artifacts_size() ? ToJson(artifacts_only) : "[]";
  const std::string history_json = task.history_size() ? ToJson(history_only) : "[]";
  const std::string metadata_json = task.has_metadata() ? ToJson(task.metadata()) : "";
  sqlite3_bind_text(stmt, 1, task.context_id().c_str(), -1, SQLITE_TRANSIENT);
  sqlite3_bind_text(stmt, 2, "task", -1, SQLITE_STATIC);
  sqlite3_bind_text(stmt, 3, owner.c_str(), -1, SQLITE_TRANSIENT);
  sqlite3_bind_text(stmt, 4, "", -1, SQLITE_STATIC);
  sqlite3_bind_text(stmt, 5, status_json.c_str(), -1, SQLITE_TRANSIENT);
  sqlite3_bind_text(stmt, 6, artifacts_json.c_str(), -1, SQLITE_TRANSIENT);
  sqlite3_bind_text(stmt, 7, history_json.c_str(), -1, SQLITE_TRANSIENT);
  sqlite3_bind_text(stmt, 8, "1.0", -1, SQLITE_STATIC);
  if (metadata_json.empty()) sqlite3_bind_null(stmt, 9);
  else sqlite3_bind_text(stmt, 9, metadata_json.c_str(), -1, SQLITE_TRANSIENT);
  sqlite3_bind_text(stmt, 10, task.id().c_str(), -1, SQLITE_TRANSIENT);
  sqlite3_bind_text(stmt, 11, owner.c_str(), -1, SQLITE_TRANSIENT);
  sqlite3_bind_int64(stmt, 12, expected_version);
  const int rc = sqlite3_step(stmt);
  sqlite3_finalize(stmt);
  if (rc != SQLITE_DONE || sqlite3_changes(impl_->db) != 1) return false;
  if (new_version) *new_version = expected_version + 1;
  return true;
}

lf::a2a::v1::ListTasksResponse SqliteTaskStore::List(
    const lf::a2a::v1::ListTasksRequest& request,
    const ServerCallContext& context) const {
  std::lock_guard<std::mutex> lock(impl_->mu);
  sqlite3_stmt* stmt = nullptr;
  const char* sql =
      "SELECT id, context_id, status, artifacts, history, metadata, version "
      "FROM tasks WHERE ifnull(owner, '') = ?";
  if (sqlite3_prepare_v2(impl_->db, sql, -1, &stmt, nullptr) != SQLITE_OK) {
    throw InternalError("sqlite prepare failed");
  }
  const std::string owner = OwnerOf(context);
  sqlite3_bind_text(stmt, 1, owner.c_str(), -1, SQLITE_TRANSIENT);
  std::vector<lf::a2a::v1::Task> tasks;
  while (sqlite3_step(stmt) == SQLITE_ROW) tasks.push_back(ReadTask(stmt));
  sqlite3_finalize(stmt);
  return ListFrom(std::move(tasks), request);
}

void SqliteTaskStore::Delete(const std::string& task_id,
                             const ServerCallContext& context) {
  std::lock_guard<std::mutex> lock(impl_->mu);
  sqlite3_stmt* stmt = nullptr;
  const char* sql = "DELETE FROM tasks WHERE id = ? AND ifnull(owner, '') = ?";
  if (sqlite3_prepare_v2(impl_->db, sql, -1, &stmt, nullptr) != SQLITE_OK) return;
  const std::string owner = OwnerOf(context);
  sqlite3_bind_text(stmt, 1, task_id.c_str(), -1, SQLITE_TRANSIENT);
  sqlite3_bind_text(stmt, 2, owner.c_str(), -1, SQLITE_TRANSIENT);
  sqlite3_step(stmt);
  sqlite3_finalize(stmt);
}

}  // namespace a2a
