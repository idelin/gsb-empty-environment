#pragma once

#include <cstdio>
#include <string>
#include <vector>

namespace ikev2test {

struct TestRunner {
  int checks = 0;
  int failures = 0;

  void check(bool condition, const char* expression, const char* file,
             int line) {
    ++checks;
    if (!condition) {
      ++failures;
      std::printf("  FAIL %s:%d: CHECK(%s)\n", file, line, expression);
    }
  }
};

using TestFunction = void (*)(TestRunner&);

struct TestCase {
  const char* name;
  TestFunction function;
};

std::vector<TestCase>& testRegistry();

struct TestRegistrar {
  TestRegistrar(const char* name, TestFunction function) {
    testRegistry().push_back({name, function});
  }
};

} // namespace ikev2test

#define IKE_CHECK(runner, condition)                                            \
  (runner).check(static_cast<bool>(condition), #condition, __FILE__, __LINE__)

#define IKE_TEST_CASE(name)                                                     \
  static void name(::ikev2test::TestRunner& runner);                            \
  static ::ikev2test::TestRegistrar registrar_##name(#name, name);              \
  static void name(::ikev2test::TestRunner& runner)
