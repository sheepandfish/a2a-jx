#pragma once

#include "a2a/context.hpp"
#include "a2a/export.hpp"

#include "a2a.pb.h"

#include <cstdint>
#include <memory>
#include <string>

namespace a2a {

// Task persistence. Owner is ServerCallContext::user_name, matching the
// Python in-memory store. CompareAndSwap is the multi-process optimistic
// lock: expected_version 0 inserts a new row at version 1.
class A2A_API TaskStore {
 public:
  virtual ~TaskStore();

  virtual void Save(const lf::a2a::v1::Task& task,
                    const ServerCallContext& context) = 0;
  virtual bool Get(const std::string& task_id,
                   const ServerCallContext& context,
                   lf::a2a::v1::Task* out) const = 0;
  virtual lf::a2a::v1::ListTasksResponse List(
      const lf::a2a::v1::ListTasksRequest& request,
      const ServerCallContext& context) const = 0;
  virtual void Delete(const std::string& task_id,
                      const ServerCallContext& context) = 0;

  virtual bool GetWithVersion(const std::string& task_id,
                              const ServerCallContext& context,
                              lf::a2a::v1::Task* out,
                              std::int64_t* version) const;
  virtual bool CompareAndSwap(const lf::a2a::v1::Task& task,
                              std::int64_t expected_version,
                              std::int64_t* new_version,
                              const ServerCallContext& context);
};

class A2A_API InMemoryTaskStore : public TaskStore {
 public:
  InMemoryTaskStore();
  ~InMemoryTaskStore() override;

  void Save(const lf::a2a::v1::Task& task,
            const ServerCallContext& context) override;
  bool Get(const std::string& task_id,
           const ServerCallContext& context,
           lf::a2a::v1::Task* out) const override;
  lf::a2a::v1::ListTasksResponse List(
      const lf::a2a::v1::ListTasksRequest& request,
      const ServerCallContext& context) const override;
  void Delete(const std::string& task_id,
              const ServerCallContext& context) override;
  bool GetWithVersion(const std::string& task_id,
                      const ServerCallContext& context,
                      lf::a2a::v1::Task* out,
                      std::int64_t* version) const override;
  bool CompareAndSwap(const lf::a2a::v1::Task& task,
                      std::int64_t expected_version,
                      std::int64_t* new_version,
                      const ServerCallContext& context) override;

 private:
  struct Impl;
  std::unique_ptr<Impl> impl_;
};

// SQLite file (or ":memory:") with the same columns as the Python TaskMixin
// plus a version column used by CompareAndSwap.
class A2A_API SqliteTaskStore : public TaskStore {
 public:
  explicit SqliteTaskStore(const std::string& path);
  ~SqliteTaskStore() override;

  void Save(const lf::a2a::v1::Task& task,
            const ServerCallContext& context) override;
  bool Get(const std::string& task_id,
           const ServerCallContext& context,
           lf::a2a::v1::Task* out) const override;
  lf::a2a::v1::ListTasksResponse List(
      const lf::a2a::v1::ListTasksRequest& request,
      const ServerCallContext& context) const override;
  void Delete(const std::string& task_id,
              const ServerCallContext& context) override;
  bool GetWithVersion(const std::string& task_id,
                      const ServerCallContext& context,
                      lf::a2a::v1::Task* out,
                      std::int64_t* version) const override;
  bool CompareAndSwap(const lf::a2a::v1::Task& task,
                      std::int64_t expected_version,
                      std::int64_t* new_version,
                      const ServerCallContext& context) override;

 private:
  struct Impl;
  std::unique_ptr<Impl> impl_;
};

}  // namespace a2a
