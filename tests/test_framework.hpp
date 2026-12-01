#pragma once

#include <cstdio>
#include <exception>
#include <functional>
#include <sstream>
#include <string>
#include <utility>
#include <vector>

namespace pdfsec_test {

struct TestCase {
  std::string name;
  std::function<void()> fn;
};

std::vector<TestCase>& test_cases();
void register_case(const char* name, std::function<void()> fn);
int run_all_tests();

class TestFailure : public std::exception {
public:
  explicit TestFailure(std::string message) : message_(std::move(message)) {}
  const char* what() const noexcept override { return message_.c_str(); }

private:
  std::string message_;
};

void fail_check(const char* file, int line, const std::string& expression);

template <typename T>
std::string format_value(const T& value) {
  std::ostringstream out;
  out << value;
  return out.str();
}

template <>
inline std::string format_value<bool>(const bool& value) {
  return value ? "true" : "false";
}

template <>
inline std::string format_value<std::string>(const std::string& value) {
  return "\"" + value + "\"";
}

void fail_equal(const char* file, int line, const std::string& lhs_expr,
                const std::string& rhs_expr, const std::string& lhs_value,
                const std::string& rhs_value);

struct Registrar {
  Registrar(const char* name, std::function<void()> fn) {
    register_case(name, std::move(fn));
  }
};

}  // namespace pdfsec_test

#define PDFSEC_TEST_CONCAT_IMPL(a, b) a##b
#define PDFSEC_TEST_CONCAT(a, b) PDFSEC_TEST_CONCAT_IMPL(a, b)

#define PDFSEC_TEST(name)                                                     \
  static void PDFSEC_TEST_CONCAT(pdfsec_test_fn_, name)();                    \
  static ::pdfsec_test::Registrar PDFSEC_TEST_CONCAT(                        \
      pdfsec_test_reg_, name)(#name,                                        \
                               &PDFSEC_TEST_CONCAT(pdfsec_test_fn_, name));   \
  static void PDFSEC_TEST_CONCAT(pdfsec_test_fn_, name)()

#define CHECK(condition)                                                      \
  do {                                                                        \
    if (!(condition)) {                                                       \
      ::pdfsec_test::fail_check(__FILE__, __LINE__, #condition);             \
    }                                                                         \
  } while (0)

#define CHECK_EQ(lhs, rhs)                                                    \
  do {                                                                        \
    auto pdfsec_check_lhs = (lhs);                                            \
    auto pdfsec_check_rhs = (rhs);                                            \
    if (!(pdfsec_check_lhs == pdfsec_check_rhs)) {                            \
      ::pdfsec_test::fail_equal(                                             \
          __FILE__, __LINE__, #lhs, #rhs,                                    \
          ::pdfsec_test::format_value(pdfsec_check_lhs),                     \
          ::pdfsec_test::format_value(pdfsec_check_rhs));                    \
    }                                                                         \
  } while (0)

#define CHECK_NE(lhs, rhs)                                                    \
  do {                                                                        \
    auto pdfsec_check_lhs = (lhs);                                            \
    auto pdfsec_check_rhs = (rhs);                                            \
    if (pdfsec_check_lhs == pdfsec_check_rhs) {                               \
      ::pdfsec_test::fail_equal(                                             \
          __FILE__, __LINE__, #lhs " != ", #rhs,                             \
          ::pdfsec_test::format_value(pdfsec_check_lhs),                      \
          ::pdfsec_test::format_value(pdfsec_check_rhs));                    \
    }                                                                         \
  } while (0)
