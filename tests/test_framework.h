#ifndef WISCDB_TEST_FRAMEWORK_H_
#define WISCDB_TEST_FRAMEWORK_H_

#include <atomic>
#include <chrono>
#include <cstdint>
#include <filesystem>
#include <iostream>
#include <sstream>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

#include <unistd.h>

namespace test {

using TestFunction = void (*)();

struct TestCase {
  std::string name;
  TestFunction function;
};

inline std::vector<TestCase>& Registry() {
  static std::vector<TestCase> cases;
  return cases;
}

class Registrar {
 public:
  Registrar(std::string name, TestFunction function) {
    Registry().push_back(TestCase{std::move(name), function});
  }
};

class Failure : public std::runtime_error {
 public:
  explicit Failure(const std::string& message) : std::runtime_error(message) {}
};

inline std::atomic<std::uint64_t>& FailureCount() {
  static std::atomic<std::uint64_t> count{0U};
  return count;
}

inline int RunAll(int argc, char** argv) {
  std::string filter;
  if (argc > 1) {
    filter = argv[1];
  }
  std::uint64_t ran = 0U;
  for (const TestCase& test : Registry()) {
    if (!filter.empty() && test.name.find(filter) == std::string::npos) {
      continue;
    }
    ++ran;
    const std::uint64_t before = FailureCount().load();
    const auto start = std::chrono::steady_clock::now();
    try {
      test.function();
    } catch (const std::exception& error) {
      ++FailureCount();
      std::cerr << "  exception: " << error.what() << '\n';
    } catch (...) {
      ++FailureCount();
      std::cerr << "  unknown exception\n";
    }
    const auto elapsed = std::chrono::duration_cast<std::chrono::milliseconds>(
        std::chrono::steady_clock::now() - start);
    const std::uint64_t failures = FailureCount().load() - before;
    std::cerr << (failures == 0U ? "[ PASS ] " : "[ FAIL ] ") << test.name
              << " (" << elapsed.count() << " ms)\n";
  }
  const std::uint64_t failures = FailureCount().load();
  std::cerr << "\n" << ran << " tests, " << failures << " failures\n";
  return failures == 0U ? 0 : 1;
}

class TempDir {
 public:
  TempDir() {
    static std::atomic<std::uint64_t> counter{0U};
    const std::uint64_t id = counter.fetch_add(1U);
    std::ostringstream name;
    name << "wiscdb-test-" << static_cast<long long>(::getpid()) << "-" << id;
    path_ = std::filesystem::temp_directory_path() / name.str();
    std::error_code error;
    std::filesystem::remove_all(path_, error);
    std::filesystem::create_directories(path_, error);
    if (error) {
      throw Failure("cannot create temporary directory: " + error.message());
    }
  }

  ~TempDir() {
    std::error_code ignored;
    std::filesystem::remove_all(path_, ignored);
  }

  TempDir(const TempDir&) = delete;
  TempDir& operator=(const TempDir&) = delete;

  [[nodiscard]] const std::filesystem::path& path() const { return path_; }
  [[nodiscard]] std::string string() const { return path_.string(); }

 private:
  std::filesystem::path path_;
};

}  // namespace test

#define TEST_CASE(name)                                                     \
  static void name();                                                       \
  static ::test::Registrar registrar_##name(#name, &name);                  \
  static void name()

#define TEST_REQUIRE(condition)                                             \
  do {                                                                      \
    if (!(condition)) {                                                     \
      throw ::test::Failure(std::string(__FILE__) + ":" +                  \
                            std::to_string(__LINE__) + ": requirement " +   \
                            #condition + " failed");                         \
    }                                                                       \
  } while (false)

#define TEST_CHECK(condition)                                               \
  do {                                                                      \
    if (!(condition)) {                                                     \
      ++::test::FailureCount();                                             \
      std::cerr << __FILE__ << ":" << __LINE__ << ": check " << #condition \
                << " failed\n";                                             \
    }                                                                       \
  } while (false)

#define TEST_REQUIRE_EQ(actual, expected)                                   \
  do {                                                                      \
    const auto& actual_value = (actual);                                    \
    const auto& expected_value = (expected);                                \
    if (!(actual_value == expected_value)) {                                \
      std::ostringstream message;                                           \
      message << __FILE__ << ":" << __LINE__ << ": expected "              \
              << #actual << " == " << #expected;                            \
      throw ::test::Failure(message.str());                                 \
    }                                                                       \
  } while (false)

#define TEST_CHECK_EQ(actual, expected)                                     \
  do {                                                                      \
    const auto& actual_value = (actual);                                    \
    const auto& expected_value = (expected);                                \
    if (!(actual_value == expected_value)) {                                \
      ++::test::FailureCount();                                             \
      std::cerr << __FILE__ << ":" << __LINE__ << ": expected " << #actual  \
                << " == " << #expected << " (got " << actual_value          \
                << ", expected " << expected_value << ")\n";                \
    }                                                                       \
  } while (false)

#endif  // WISCDB_TEST_FRAMEWORK_H_
