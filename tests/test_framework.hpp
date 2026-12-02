#pragma once

// Minimal dependency-free unit test harness used by the cuckoo filter suite.

#include <cstdio>
#include <cstdlib>
#include <string>
#include <vector>

namespace cftest {

struct TestCase {
  const char* name;
  void (*fn)();
};

inline std::vector<TestCase>& registry() {
  static std::vector<TestCase> cases;
  return cases;
}

struct Registrar {
  Registrar(const char* name, void (*fn)()) {
    registry().push_back(TestCase{name, fn});
  }
};

inline int run_all() {
  int failures = 0;
  for (const TestCase& test : registry()) {
    std::printf("[ RUN      ] %s\n", test.name);
    try {
      test.fn();
    } catch (const std::exception& ex) {
      std::printf("  unexpected exception: %s\n", ex.what());
      ++failures;
      std::printf("[  FAILED  ] %s\n", test.name);
      continue;
    }
    std::printf("[       OK ] %s\n", test.name);
  }
  std::printf("\n%zu tests, %d failure(s)\n", registry().size(), failures);
  return failures == 0 ? 0 : 1;
}

}  // namespace cftest

#define CF_TEST(name)                                                    \
  static void name();                                                    \
  static ::cftest::Registrar registrar_##name(#name, name);              \
  static void name()

#define CF_CHECK(cond)                                                   \
  do {                                                                   \
    if (!(cond)) {                                                       \
      std::fprintf(stderr, "CHECK failed: %s (%s:%d)\n", #cond,          \
                   __FILE__, __LINE__);                                  \
      std::abort();                                                      \
    }                                                                    \
  } while (0)

#define CF_CHECK_EQ(a, b) CF_CHECK((a) == (b))
#define CF_CHECK_NE(a, b) CF_CHECK((a) != (b))
