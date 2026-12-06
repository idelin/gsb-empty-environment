#pragma once

#include <cstdio>
#include <cstdlib>
#include <functional>
#include <iostream>
#include <sstream>
#include <string>
#include <vector>

namespace cmc_test {

struct TestCase {
  std::string name;
  std::function<void()> fn;
};

inline std::vector<TestCase>& registry() {
  static std::vector<TestCase> cases;
  return cases;
}

struct Registrar {
  Registrar(const char* name, std::function<void()> fn) {
    registry().push_back(TestCase{name, std::move(fn)});
  }
};

struct Failure {
  std::string test;
  std::string what;
};

inline std::vector<Failure>& failures() {
  static std::vector<Failure> f;
  return f;
}

inline int g_current_line = 0;
inline std::string g_current_expr;

inline void recordFailure(const std::string& what) {
  failures().push_back(Failure{registry().empty() ? "<unknown>" : "", what});
  std::cerr << "    CHECK FAILED: " << what << "\n";
}

inline int runAll() {
  int passed = 0;
  for (const TestCase& tc : registry()) {
    std::cout << "[ RUN  ] " << tc.name << "\n";
    const std::size_t before = failures().size();
    try {
      tc.fn();
    } catch (const std::exception& e) {
      recordFailure(std::string("uncaught exception: ") + e.what());
    } catch (...) {
      recordFailure("uncaught unknown exception");
    }
    if (failures().size() == before) {
      ++passed;
      std::cout << "[  OK  ] " << tc.name << "\n";
    } else {
      std::cout << "[ FAIL ] " << tc.name << "\n";
    }
  }
  std::cout << "\n========================================\n";
  std::cout << passed << "/" << registry().size() << " tests passed\n";
  if (!failures().empty()) {
    std::cout << failures().size() << " check group(s) failed\n";
    return 1;
  }
  return 0;
}

inline std::string toHex(const std::vector<unsigned char>& v) {
  static const char* d = "0123456789abcdef";
  std::string s;
  s.reserve(v.size() * 2);
  for (unsigned char b : v) {
    s.push_back(d[b >> 4]);
    s.push_back(d[b & 0xF]);
  }
  return s;
}

}  // namespace cmc_test

#define CMC_TEST_CONCAT_(a, b) a##b
#define CMC_TEST_CONCAT(a, b) CMC_TEST_CONCAT_(a, b)

#define TEST(name)                                                                      \
  static void CMC_TEST_CONCAT(cmc_test_fn_, __LINE__)();                                \
  static cmc_test::Registrar CMC_TEST_CONCAT(cmc_test_reg_, __LINE__)(                   \
      #name, &CMC_TEST_CONCAT(cmc_test_fn_, __LINE__));                                \
  static void CMC_TEST_CONCAT(cmc_test_fn_, __LINE__)()

#define CHECK(cond)                                                                     \
  do {                                                                                  \
    if (!(cond)) {                                                                     \
      std::ostringstream cmc_os_;                                                       \
      cmc_os_ << #cond << " is false (" << __FILE__ << ":" << __LINE__ << ")";        \
      cmc_test::recordFailure(cmc_os_.str());                                           \
    }                                                                                   \
  } while (0)

#define CHECK_EQ(a, b)                                                                  \
  do {                                                                                  \
    auto cmc_a_ = (a);                                                                  \
    auto cmc_b_ = (b);                                                                  \
    if (!(cmc_a_ == cmc_b_)) {                                                         \
      std::ostringstream cmc_os_;                                                       \
      cmc_os_ << #a " == " #b " failed at " << __FILE__ << ":" << __LINE__             \
              << " (values differ)";                                                    \
      cmc_test::recordFailure(cmc_os_.str());                                           \
    }                                                                                   \
  } while (0)

#define CHECK_HEX_EQ(bytes, expected_hex)                                               \
  do {                                                                                  \
    std::string cmc_actual_ = cmc_test::toHex(bytes);                                    \
    std::string cmc_expected_ = (expected_hex);                                         \
    if (cmc_actual_ != cmc_expected_) {                                                \
      std::ostringstream cmc_os_;                                                       \
      cmc_os_ << "hex mismatch at " << __FILE__ << ":" << __LINE__                     \
                << "\n      expected: " << cmc_expected_                                \
                << "\n      actual:   " << cmc_actual_;                                 \
      cmc_test::recordFailure(cmc_os_.str());                                           \
    }                                                                                   \
  } while (0)

#define CHECK_THROWS_CODE(expr, expected_code)                                          \
  do {                                                                                  \
    bool cmc_threw_ = false;                                                           \
    cmc_verify::CmcError cmc_code_ = cmc_verify::CmcError::Ok;                          \
    try {                                                                               \
      (void)(expr);                                                                    \
    } catch (const cmc_verify::der::DerError& e) {                                     \
      cmc_threw_ = true;                                                                \
      cmc_code_ = e.code();                                                            \
    }                                                                                   \
    if (!cmc_threw_) {                                                                  \
      cmc_test::recordFailure(std::string("expected DerError at ") + __FILE__ + ":" +   \
                              std::to_string(__LINE__));                                \
    } else if (cmc_code_ != (expected_code)) {                                         \
      std::ostringstream cmc_os_;                                                       \
      cmc_os_ << "DerError code mismatch at " << __FILE__ << ":" << __LINE__            \
              << " expected " << cmc_verify::errorCodeName(expected_code)               \
              << " got " << cmc_verify::errorCodeName(cmc_code_);                       \
      cmc_test::recordFailure(cmc_os_.str());                                           \
    }                                                                                   \
  } while (0)
