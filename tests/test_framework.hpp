#pragma once

#include <sstream>
#include <string>
#include <vector>

namespace whart_test {

struct Case {
  std::string name;
  void (*function)();
};

std::vector<Case>& cases();

struct Registrar {
  Registrar(const char* name, void (*function)()) {
    cases().push_back(Case{name, function});
  }
};

void report_failure(const char* file, int line, const std::string& message);
int run_all();

}  // namespace whart_test

#define WHART_TEST(name)                                                    \
  static void name();                                                       \
  static ::whart_test::Registrar whart_test_registrar_##name(#name, &name); \
  static void name()

#define CHECK(condition)                                                    \
  do {                                                                      \
    if (!(condition)) {                                                     \
      ::whart_test::report_failure(__FILE__, __LINE__, #condition);         \
    }                                                                       \
  } while (false)

#define CHECK_EQ(lhs, rhs)                                                  \
  do {                                                                      \
    const auto whart_lhs = (lhs);                                           \
    const auto whart_rhs = (rhs);                                           \
    if (!(whart_lhs == whart_rhs)) {                                        \
      std::ostringstream whart_stream;                                      \
      whart_stream << #lhs << " == " << #rhs << " (" << whart_lhs           \
                   << " vs " << whart_rhs << ")";                           \
      ::whart_test::report_failure(__FILE__, __LINE__, whart_stream.str()); \
    }                                                                       \
  } while (false)
