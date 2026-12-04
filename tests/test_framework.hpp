#pragma once

#include <cstdio>
#include <cstdlib>
#include <functional>
#include <iostream>
#include <sstream>
#include <string>
#include <type_traits>
#include <vector>

namespace nvme_dhchap_test {

struct TestCase {
  std::string name;
  std::function<void()> fn;
};

inline std::vector<TestCase>& registry() {
  static std::vector<TestCase> cases;
  return cases;
}

inline int& failure_count() {
  static int count = 0;
  return count;
}

inline int& check_count() {
  static int count = 0;
  return count;
}

struct Registrar {
  Registrar(const char* name, std::function<void()> fn) {
    registry().push_back({name, std::move(fn)});
  }
};

inline void report_failure(const char* file, int line,
                           const std::string& message) {
  ++failure_count();
  std::cerr << "  FAIL " << file << ":" << line << " " << message << "\n";
}

inline std::string to_string(const std::string& value) { return value; }
inline std::string to_string(const char* value) { return value ? value : "<null>"; }

namespace detail {

template <typename T, typename = void>
struct has_ostream_insert : std::false_type {};

template <typename T>
struct has_ostream_insert<
    T, std::void_t<decltype(std::declval<std::ostream&>() <<
                           std::declval<const T&>())>> : std::true_type {};

} // namespace detail

template <typename T>
std::string to_string(const T& value) {
  if constexpr (std::is_enum<T>::value) {
    return std::to_string(static_cast<unsigned long long>(
        static_cast<std::underlying_type_t<T>>(value)));
  } else if constexpr (detail::has_ostream_insert<T>::value) {
    std::ostringstream oss;
    oss << value;
    return oss.str();
  } else {
    return "<non-printable>";
  }
}

} // namespace nvme_dhchap_test

#define NVME_TEST_CONCAT_INNER(a, b) a##b
#define NVME_TEST_CONCAT(a, b) NVME_TEST_CONCAT_INNER(a, b)

#define TEST_CASE(name)                                                         \
  static void NVME_TEST_CONCAT(nvme_test_fn_, __LINE__)();                      \
  static ::nvme_dhchap_test::Registrar NVME_TEST_CONCAT(nvme_test_reg_, __LINE__)( \
      name, &NVME_TEST_CONCAT(nvme_test_fn_, __LINE__));                        \
  static void NVME_TEST_CONCAT(nvme_test_fn_, __LINE__)()

#define CHECK(cond)                                                            \
  do {                                                                         \
    ++::nvme_dhchap_test::check_count();                                        \
    if (!(cond)) {                                                             \
      ::nvme_dhchap_test::report_failure(__FILE__, __LINE__,                  \
                                         "CHECK failed: " #cond);              \
    }                                                                          \
  } while (0)

#define CHECK_EQ(a, b)                                                         \
  do {                                                                         \
    ++::nvme_dhchap_test::check_count();                                        \
    auto nvme_lhs_ = (a);                                                      \
    auto nvme_rhs_ = (b);                                                      \
    if (!(nvme_lhs_ == nvme_rhs_)) {                                           \
      std::ostringstream nvme_oss_;                                            \
      nvme_oss_ << "CHECK_EQ failed: " #a " == " #b " ("                      \
                 << ::nvme_dhchap_test::to_string(nvme_lhs_) << " vs "          \
                 << ::nvme_dhchap_test::to_string(nvme_rhs_) << ")";           \
      ::nvme_dhchap_test::report_failure(__FILE__, __LINE__,                  \
                                         nvme_oss_.str());                     \
    }                                                                          \
  } while (0)

#define CHECK_NE(a, b)                                                         \
  do {                                                                         \
    ++::nvme_dhchap_test::check_count();                                        \
    auto nvme_lhs_ = (a);                                                      \
    auto nvme_rhs_ = (b);                                                      \
    if (nvme_lhs_ == nvme_rhs_) {                                              \
      std::ostringstream nvme_oss_;                                            \
      nvme_oss_ << "CHECK_NE failed: " #a " != " #b;                          \
      ::nvme_dhchap_test::report_failure(__FILE__, __LINE__,                  \
                                         nvme_oss_.str());                     \
    }                                                                          \
  } while (0)

#define CHECK_TRUE(cond) CHECK(cond)
#define CHECK_FALSE(cond) CHECK(!(cond))
