// SPDX-License-Identifier: MIT
// Tiny zero-dependency unit-test registry used by gnap_tests.
#pragma once

#include <exception>
#include <functional>
#include <sstream>
#include <string>
#include <type_traits>
#include <utility>
#include <vector>

namespace gnap_test {

struct Failure : std::exception {
  std::string message;
  explicit Failure(std::string msg) : message(std::move(msg)) {}
  const char* what() const noexcept override { return message.c_str(); }
};

struct TestCase {
  std::string suite;
  std::string name;
  std::function<void()> fn;
};

std::vector<TestCase>& registry();
int registerCase(const char* suite, const char* name, std::function<void()> fn);

void checkTrue(bool condition, const std::string& expression,
               const char* file, int line);

template <typename T,
          typename std::enable_if<std::is_enum<T>::value, int>::type = 0>
std::string valueToString(const T& value) {
  return "enum(" +
         std::to_string(static_cast<long long>(
             static_cast<typename std::underlying_type<T>::type>(value))) +
         ")";
}

template <typename T,
          typename std::enable_if<!std::is_enum<T>::value, int>::type = 0>
std::string valueToString(const T& value) {
  std::ostringstream out;
  out << value;
  return out.str();
}

inline std::string valueToString(const std::string& value) {
  return "\"" + value + "\"";
}

inline std::string valueToString(const char* value) {
  return std::string("\"") + value + "\"";
}

inline std::string valueToString(bool value) {
  return value ? "true" : "false";
}

template <typename A, typename B>
void checkEq(const A& actual, const B& expected, const char* actual_expr,
             const char* expected_expr, const char* file, int line) {
  if (!(actual == expected)) {
    std::ostringstream out;
    out << file << ":" << line << ": CHECK_EQ failed: " << actual_expr
        << " == " << expected_expr << " (actual=" << valueToString(actual)
        << ", expected=" << valueToString(expected) << ")";
    throw Failure(out.str());
  }
}

template <typename A, typename B>
void checkNe(const A& actual, const B& unexpected, const char* actual_expr,
             const char* unexpected_expr, const char* file, int line) {
  if (actual == unexpected) {
    std::ostringstream out;
    out << file << ":" << line << ": CHECK_NE failed: " << actual_expr
        << " != " << unexpected_expr << " (both=" << valueToString(actual)
        << ")";
    throw Failure(out.str());
  }
}

}  // namespace gnap_test

#define GNAP_TEST_PASTE_(a, b) a##b
#define GNAP_TEST_PASTE(a, b) GNAP_TEST_PASTE_(a, b)

#define GNAP_TEST(suite, name)                                                \
  static void GNAP_TEST_PASTE(gnap_test_fn_, __LINE__)();                     \
  static int GNAP_TEST_PASTE(gnap_test_reg_, __LINE__) =                      \
      ::gnap_test::registerCase(                                              \
          suite, name, &GNAP_TEST_PASTE(gnap_test_fn_, __LINE__));             \
  static void GNAP_TEST_PASTE(gnap_test_fn_, __LINE__)()

#define CHECK(cond)                                                            \
  ::gnap_test::checkTrue(static_cast<bool>(cond), #cond, __FILE__, __LINE__)

#define CHECK_EQ(actual, expected)                                             \
  ::gnap_test::checkEq((actual), (expected), #actual, #expected, __FILE__,    \
                       __LINE__)

#define CHECK_NE(actual, unexpected)                                           \
  ::gnap_test::checkNe((actual), (unexpected), #actual, #unexpected,          \
                       __FILE__, __LINE__)
