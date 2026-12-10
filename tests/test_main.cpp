// Test runner. Suites live in per-area files mirroring a2a-python/tests:
//   errors/util/json/card/compat/signing  — pure units
//   task_store                            — persistence (mirrors tests/server/tasks)
//   runtime                               — request-handler semantics (in-process)
//   client                                — factory selection + client error mapping
//   wire                                  — raw HTTP/gRPC protocol behavior
#include "test_framework.hpp"

#include <chrono>
#include <exception>
#include <iostream>
#include <utility>

void TestErrors();
void TestUtil();
void TestJson();
void TestCard();
void TestCompat();
void TestSigning();
void TestTaskStores();
void TestRuntime();
void TestClientTransports();
void TestWire();

int main() {
  const std::pair<const char*, void (*)()> suites[] = {
      {"errors", TestErrors},   {"util", TestUtil},
      {"json", TestJson},       {"card", TestCard},
      {"compat", TestCompat},   {"signing", TestSigning},
      {"task_store", TestTaskStores},
      {"runtime", TestRuntime}, {"client", TestClientTransports},
      {"wire", TestWire},
  };
  for (const auto& [name, run] : suites) {
    const auto started = std::chrono::steady_clock::now();
    try {
      run();
    } catch (const std::exception& error) {
      std::cerr << "FAIL suite " << name << " threw " << error.what() << "\n";
      ++a2atest::FailureCount();
    } catch (...) {
      std::cerr << "FAIL suite " << name << " threw an unknown exception\n";
      ++a2atest::FailureCount();
    }
    const auto elapsed = std::chrono::steady_clock::now() - started;
    std::cout << "suite " << name << " took "
              << std::chrono::duration<double>(elapsed).count() << "s\n";
  }
  if (a2atest::FailureCount() > 0) {
    std::cerr << a2atest::FailureCount() << " assertion(s) failed\n";
    return 1;
  }
  std::cout << "ok\n";
  return 0;
}
