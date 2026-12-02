#pragma once

// Minimal self-contained test framework (no third-party dependencies).

#include <cstdio>
#include <exception>
#include <functional>
#include <sstream>
#include <string>
#include <vector>

namespace s3bs_test {

struct TestCase {
  const char* name;
  std::function<void()> fn;
};

inline std::vector<TestCase>& Registry() {
  static std::vector<TestCase> registry;
  return registry;
}

struct Registrar {
  Registrar(const char* name, void (*fn)()) {
    Registry().push_back(TestCase{name, fn});
  }
};

class AssertionFailure : public std::exception {
 public:
  explicit AssertionFailure(std::string message) : message_(std::move(message)) {}
  const char* what() const noexcept override { return message_.c_str(); }

 private:
  std::string message_;
};

inline void Fail(const std::string& detail) {
  throw AssertionFailure(detail);
}

template <typename A, typename B>
void CheckEq(const A& actual, const B& expected, const char* exprA,
              const char* exprB, const char* file, int line) {
  if (!(actual == expected)) {
    std::ostringstream out;
    out << file << ':' << line << ": CHECK_EQ(" << exprA << ", " << exprB
        << ") failed (values differ)";
    Fail(out.str());
  }
}

}  // namespace s3bs_test

#define S3BS_CHECK(cond)                                                     \
  do {                                                                       \
    if (!(cond)) {                                                           \
      std::ostringstream s3bs_os_;                                          \
      s3bs_os_ << __FILE__ << ':' << __LINE__ << ": CHECK(" #cond ") failed"; \
      ::s3bs_test::Fail(s3bs_os_.str());                                    \
    }                                                                        \
  } while (0)

#define S3BS_CHECK_EQ(a, b)                                                  \
  ::s3bs_test::CheckEq((a), (b), #a, #b, __FILE__, __LINE__)

#define S3BS_CHECK_NE(a, b)                                                  \
  do {                                                                       \
    if ((a) == (b)) {                                                        \
      std::ostringstream s3bs_os_;                                          \
      s3bs_os_ << __FILE__ << ':' << __LINE__ << ": CHECK_NE(" #a ", " #b   \
                   ") failed";                                              \
      ::s3bs_test::Fail(s3bs_os_.str());                                    \
    }                                                                        \
  } while (0)

#define S3BS_TEST(name)                                                      \
  static void s3bs_test_fn_##name();                                         \
  static ::s3bs_test::Registrar s3bs_test_reg_##name(#name,                 \
                                                    s3bs_test_fn_##name);    \
  static void s3bs_test_fn_##name()
