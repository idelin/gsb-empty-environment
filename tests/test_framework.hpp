#pragma once

#include <iostream>
#include <sstream>
#include <string>
#include <vector>

namespace test {

using TestFunction = void (*)();

struct TestCase {
  std::string name;
  TestFunction function;
};

struct Failure {
  std::string message;
};

inline std::vector<TestCase>& registry() {
  static std::vector<TestCase> tests;
  return tests;
}

struct Registrar {
  Registrar(const char* name, TestFunction function) {
    registry().push_back(TestCase{name, function});
  }
};

inline int& failureCount() {
  static int failures = 0;
  return failures;
}

inline void recordFailure(const std::string& message) {
  ++failureCount();
  std::cerr << "  FAIL: " << message << '\n';
}

template <typename Lhs, typename Rhs>
std::string comparisonMessage(const char* lhsText, const Lhs& lhs,
                              const char* rhsText, const Rhs& rhs,
                              const char* file, int line) {
  std::ostringstream stream;
  stream << file << ':' << line << ": expected " << lhsText << " == "
         << rhsText << " (" << lhs << " vs " << rhs << ')';
  return stream.str();
}

inline int runAll() {
  int executed = 0;
  for (const TestCase& testCase : registry()) {
    const int before = failureCount();
    std::cout << "[ RUN      ] " << testCase.name << '\n';
    try {
      testCase.function();
    } catch (const Failure& failure) {
      recordFailure(failure.message);
    } catch (const std::exception& exception) {
      recordFailure(std::string("unexpected exception: ") + exception.what());
    } catch (...) {
      recordFailure("unexpected non-standard exception");
    }
    ++executed;
    if (failureCount() == before) {
      std::cout << "[       OK ] " << testCase.name << '\n';
    } else {
      std::cout << "[  FAILED  ] " << testCase.name << '\n';
    }
  }
  std::cout << executed << " tests, " << failureCount() << " failure(s)\n";
  return failureCount() == 0 ? 0 : 1;
}

}  // namespace test

#define TEST(name)                                                   \
  static void name();                                                \
  static ::test::Registrar registrar_##name(#name, &name);           \
  static void name()

#define CHECK(condition)                                              \
  do {                                                               \
    if (!(condition)) {                                              \
      ::test::recordFailure(std::string(__FILE__) + ":" +            \
                            std::to_string(__LINE__) +               \
                            ": check failed: " #condition);          \
    }                                                                \
  } while (false)

#define CHECK_EQ(lhs, rhs)                                           \
  do {                                                               \
    const auto& checkLhs = (lhs);                                    \
    const auto& checkRhs = (rhs);                                    \
    if (!(checkLhs == checkRhs)) {                                   \
      ::test::recordFailure(::test::comparisonMessage(                \
          #lhs, checkLhs, #rhs, checkRhs, __FILE__, __LINE__));       \
    }                                                                \
  } while (false)

#define CHECK_THROWS_AS(expression, exceptionType)                    \
  do {                                                               \
    bool caughtExpected = false;                                     \
    try {                                                            \
      expression;                                                    \
    } catch (const exceptionType&) {                                 \
      caughtExpected = true;                                         \
    } catch (...) {                                                  \
      ::test::recordFailure(std::string(__FILE__) + ":" +            \
                            std::to_string(__LINE__) +               \
                            ": wrong exception type from: " #expression); \
    }                                                                \
    if (!caughtExpected) {                                           \
      ::test::recordFailure(std::string(__FILE__) + ":" +            \
                            std::to_string(__LINE__) +               \
                            ": expected " #exceptionType " from: " #expression); \
    }                                                                \
  } while (false)

#define CHECK_NO_THROW(expression)                                   \
  do {                                                               \
    try {                                                            \
      expression;                                                    \
    } catch (...) {                                                  \
      ::test::recordFailure(std::string(__FILE__) + ":" +            \
                            std::to_string(__LINE__) +               \
                            ": unexpected exception from: " #expression); \
    }                                                                \
  } while (false)
