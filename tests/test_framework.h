// Minimal zero-dependency unit test framework.
#ifndef CCA_VERIFY_TEST_FRAMEWORK_H
#define CCA_VERIFY_TEST_FRAMEWORK_H

#include <cstdlib>
#include <iostream>
#include <string>

namespace cca_test {

struct Stats {
  int checks = 0;
  int failures = 0;
  std::string current_test;
};

inline Stats& stats() {
  static Stats s;
  return s;
}

inline void ReportFailure(const char* file, int line, const char* expr) {
  ++stats().failures;
  std::cerr << "  FAIL " << stats().current_test << " @ " << file << ":"
            << line << ": " << expr << "\n";
}

template <typename T, typename U>
inline void ReportEq(const char* file, int line, const char* lhs_expr,
                     const char* rhs_expr, const T& lhs, const U& rhs) {
  ++stats().failures;
  std::cerr << "  FAIL " << stats().current_test << " @ " << file << ":"
            << line << ": " << lhs_expr << " == " << rhs_expr << " ("
            << static_cast<long long>(lhs) << " vs "
            << static_cast<long long>(rhs) << ")\n";
}

inline int Run(const std::string& name, void (*fn)()) {
  stats().current_test = name;
  std::cout << "[ RUN  ] " << name << "\n";
  const int before = stats().failures;
  fn();
  if (stats().failures == before) {
    std::cout << "[  OK  ] " << name << "\n";
    return 0;
  }
  std::cout << "[ FAIL ] " << name << "\n";
  return 1;
}

}  // namespace cca_test

#define CHECK(cond)                                                  \
  do {                                                               \
    ++::cca_test::stats().checks;                                    \
    if (!(cond)) {                                                   \
      ::cca_test::ReportFailure(__FILE__, __LINE__, #cond);          \
    }                                                                \
  } while (0)

#define CHECK_EQ(lhs, rhs)                                              \
  do {                                                                  \
    ++::cca_test::stats().checks;                                       \
    auto cca_lhs = (lhs);                                               \
    auto cca_rhs = (rhs);                                               \
    if (!(cca_lhs == cca_rhs)) {                                        \
      ::cca_test::ReportEq(__FILE__, __LINE__, #lhs, #rhs, cca_lhs,     \
                           cca_rhs);                                    \
    }                                                                   \
  } while (0)

#define TEST_CAT_INNER(a, b) a##b
#define TEST_CAT(a, b) TEST_CAT_INNER(a, b)

#define RUN_TEST(fn) ::cca_test::Run(#fn, fn)

#define TEST_FN(name) void name()

#endif  // CCA_VERIFY_TEST_FRAMEWORK_H
