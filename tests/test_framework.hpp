#pragma once

#include <functional>
#include <iostream>
#include <sstream>
#include <string>
#include <utility>
#include <vector>

#include "bpsec/bytes.h"
#include "bpsec/eid.h"

namespace testfw {

struct TestCase {
  std::string name;
  std::function<void()> function;
};

struct State {
  std::vector<TestCase> tests;
  long checks = 0;
  long failures = 0;
};

inline State& state() {
  static State instance;
  return instance;
}

struct Registrar {
  Registrar(const char* name, std::function<void()> function) {
    state().tests.push_back(TestCase{name, std::move(function)});
  }
};

inline void reportFailure(const char* file, int line, const std::string& message) {
  ++state().failures;
  std::cerr << "  FAIL " << file << ":" << line << " — " << message << "\n";
}

}  // namespace testfw

inline std::ostream& operator<<(std::ostream& out, const bpsec::Bytes& value) {
  return out << bpsec::hexEncode(bpsec::ByteView(value));
}

namespace bpsec {

inline std::ostream& operator<<(std::ostream& out, const EID& eid) {
  return out << eid.toString();
}

}  // namespace bpsec

template <typename T>
inline std::ostream& operator<<(std::ostream& out, const std::vector<T>& value) {
  out << "[";
  for (std::size_t i = 0; i < value.size(); ++i) {
    if (i) out << ",";
    out << value[i];
  }
  return out << "]";
}

#define TEST_CASE(name)                                                                  \
  static void name();                                                                    \
  static testfw::Registrar registrar_##name(#name, &name);                              \
  static void name()

#define CHECK(condition)                                                                 \
  do {                                                                                   \
    ++testfw::state().checks;                                                            \
    if (!(condition)) {                                                                 \
      testfw::reportFailure(__FILE__, __LINE__, std::string("CHECK failed: ") + #condition); \
    }                                                                                    \
  } while (0)

#define CHECK_EQ(actual, expected)                                                       \
  do {                                                                                   \
    ++testfw::state().checks;                                                            \
    auto checkActual_ = (actual);                                                        \
    auto checkExpected_ = (expected);                                                    \
    if (!(checkActual_ == checkExpected_)) {                                             \
      std::ostringstream checkStream_;                                                   \
      checkStream_ << "CHECK_EQ failed: " << #actual << " == " << #expected             \
                    << " (actual=" << checkActual_ << ", expected=" << checkExpected_ << ")"; \
      testfw::reportFailure(__FILE__, __LINE__, checkStream_.str());                     \
    }                                                                                    \
  } while (0)

#define CHECK_TRUE(condition) CHECK(condition)
#define CHECK_FALSE(condition) CHECK(!(condition))

#define CHECK_THROWS(expression, ExceptionType)                                          \
  do {                                                                                   \
    ++testfw::state().checks;                                                            \
    bool threw_ = false;                                                                \
    try {                                                                                \
      (void)(expression);                                                                \
    } catch (const ExceptionType&) {                                                     \
      threw_ = true;                                                                    \
    } catch (...) {                                                                      \
      testfw::reportFailure(__FILE__, __LINE__,                                         \
                               "CHECK_THROWS expected " #ExceptionType " but another exception was thrown"); \
    }                                                                                    \
    if (!threw_) testfw::reportFailure(__FILE__, __LINE__,                               \
                                     "CHECK_THROWS expected " #ExceptionType " but none was thrown"); \
  } while (0)
