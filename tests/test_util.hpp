#pragma once

#include <atomic>
#include <condition_variable>
#include <cstdio>
#include <mutex>
#include <sstream>
#include <string>
#include <vector>

namespace psbpf_test {

inline std::atomic<long>& check_count() {
  static std::atomic<long> count{0};
  return count;
}

inline std::atomic<long>& failure_count() {
  static std::atomic<long> failures{0};
  return failures;
}

inline void record_check() noexcept { check_count().fetch_add(1, std::memory_order_relaxed); }

inline void record_failure(const char* expression, const char* file, int line) {
  failure_count().fetch_add(1, std::memory_order_relaxed);
  std::fprintf(stderr, "  [CHECK-FAIL] %s  (%s:%d)\n", expression, file, line);
}

struct TestCase {
  const char* name;
  void (*function)();
};

inline int run_suite(const char* suite_name, const std::vector<TestCase>& cases) {
  std::printf("== suite '%s': %zu cases ==\n", suite_name, cases.size());
  for (const TestCase& test : cases) {
    std::printf("[ RUN  ] %s\n", test.name);
    std::fflush(stdout);
    test.function();
    std::printf("[ PASS ] %s\n", test.name);
    std::fflush(stdout);
  }
  const long checks = check_count().load(std::memory_order_relaxed);
  const long failures = failure_count().load(std::memory_order_relaxed);
  std::printf("== suite '%s': %ld checks, %ld failures ==\n", suite_name, checks,
              failures);
  return failures == 0 ? 0 : 1;
}

// Deterministic xorshift64 PRNG so tests are reproducible.
class Xorshift64 {
 public:
  explicit Xorshift64(std::uint64_t seed = 0x123456789ABCDEFULL) noexcept
      : state_(seed != 0 ? seed : 1ULL) {}

  std::uint64_t next() noexcept {
    std::uint64_t x = state_;
    x ^= x << 13;
    x ^= x >> 7;
    x ^= x << 17;
    state_ = x;
    return x;
  }

  std::uint64_t below(std::uint64_t bound) noexcept {
    if (bound == 0) return 0;
    return next() % bound;
  }

 private:
  std::uint64_t state_;
};

// Simple reusable C++17 barrier for multi-threaded tests.
class Barrier {
 public:
  explicit Barrier(unsigned parties) : parties_(parties) {}

  void wait() {
    std::unique_lock<std::mutex> lock(mutex_);
    const unsigned generation = generation_;
    if (++arrived_ == parties_) {
      arrived_ = 0;
      ++generation_;
      condition_.notify_all();
    } else {
      condition_.wait(lock, [&] { return generation_ != generation; });
    }
  }

 private:
  std::mutex mutex_;
  std::condition_variable condition_;
  unsigned parties_;
  unsigned arrived_ = 0;
  unsigned generation_ = 0;
};

}  // namespace psbpf_test

#define PSBPF_CHECK(condition)                                                  \
  do {                                                                          \
    ::psbpf_test::record_check();                                               \
    if (!(condition)) {                                                          \
      ::psbpf_test::record_failure(#condition, __FILE__, __LINE__);              \
    }                                                                           \
  } while (0)

#define PSBPF_CHECK_EQ(actual, expected)                                         \
  do {                                                                          \
    auto psbpf_actual_ = (actual);                                              \
    auto psbpf_expected_ = (expected);                                          \
    ::psbpf_test::record_check();                                               \
    if (!(psbpf_actual_ == psbpf_expected_)) {                                   \
      std::ostringstream psbpf_stream_;                                         \
      psbpf_stream_ << #actual << "=" << psbpf_actual_ << " != " << #expected   \
                     << "=" << psbpf_expected_;                                  \
      ::psbpf_test::record_failure(psbpf_stream_.str().c_str(), __FILE__,       \
                                    __LINE__);                                  \
    }                                                                           \
  } while (0)

#define PSBPF_TEST_MAIN(suite_name, ...)                                        \
  int main() {                                                                  \
    const std::vector<::psbpf_test::TestCase> cases = {__VA_ARGS__};            \
    return ::psbpf_test::run_suite(suite_name, cases);                          \
  }
