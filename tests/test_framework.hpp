#pragma once

#include <cstdio>
#include <functional>
#include <string>
#include <vector>

namespace tf {

struct TestCase {
  std::string name;
  std::function<void()> fn;
};

inline std::vector<TestCase>& registry() {
  static std::vector<TestCase> r;
  return r;
}

struct Registrar {
  Registrar(const char* name, std::function<void()> fn) {
    registry().push_back(TestCase{name, std::move(fn)});
  }
};

inline int& checks() {
  static int n = 0;
  return n;
}

inline int& failures() {
  static int n = 0;
  return n;
}

inline int run_all() {
  int failed_tests = 0;
  for (const TestCase& t : registry()) {
    const int before = failures();
    t.fn();
    if (failures() != before) {
      ++failed_tests;
      std::printf("[FAIL] %s\n", t.name.c_str());
    } else {
      std::printf("[ ok ] %s\n", t.name.c_str());
    }
  }
  std::printf("----\n%d checks, %d failed, %zu/%zu tests passed\n", checks(),
              failures(), registry().size() - static_cast<std::size_t>(failed_tests),
              registry().size());
  return failed_tests == 0 ? 0 : 1;
}

}  // namespace tf

#define TEST(name)                                            \
  static void name();                                         \
  static ::tf::Registrar registrar_##name(#name, name);       \
  static void name()

#define CHECK(...)                                                        \
  do {                                                                    \
    ++::tf::checks();                                                     \
    if (!(__VA_ARGS__)) {                                                 \
      ++::tf::failures();                                                 \
      std::printf("  CHECK failed %s:%d: %s\n", __FILE__, __LINE__,       \
                  #__VA_ARGS__);                                          \
    }                                                                     \
  } while (0)
