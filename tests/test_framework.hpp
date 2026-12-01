#pragma once

#include <cstdio>
#include <string>
#include <vector>

namespace sepgate_test {

struct TestCounters {
    int checks = 0;
    int failures = 0;
};

TestCounters& counters();

void recordCheck(bool condition, const std::string& expression, const char* file,
                  int line);

void runTest(const char* name, void (*function)());

int finishTests();

} // namespace sepgate_test

#define SEGATE_CHECK(condition) \
    ::sepgate_test::recordCheck((condition), #condition, __FILE__, __LINE__)

#define SEGATE_CHECK_EQ(expected, actual)                                                        \
    do {                                                                                         \
        auto seGateExpected_ = (expected);                                                       \
        auto seGateActual_ = (actual);                                                           \
        bool seGateEqual_ = (seGateExpected_ == seGateActual_);                                 \
        std::string seGateMessage_ =                                                             \
            std::string(#expected " == " #actual " (expected ") +                                 \
            std::to_string(seGateExpected_) + ", got " +                                         \
            std::to_string(seGateActual_) + ")";                                                  \
        ::sepgate_test::recordCheck(seGateEqual_, seGateMessage_, __FILE__, __LINE__);           \
    } while (0)

#define SEGATE_CHECK_STR_EQ(expected, actual)                                                    \
    do {                                                                                         \
        std::string seGateExpected_ = (expected);                                                \
        std::string seGateActual_ = (actual);                                                   \
        bool seGateEqual_ = (seGateExpected_ == seGateActual_);                                  \
        std::string seGateMessage_ = "string equality: expected '" + seGateExpected_ +             \
                                     "' got '" + seGateActual_ + "'";                            \
        ::sepgate_test::recordCheck(seGateEqual_, seGateMessage_, __FILE__, __LINE__);          \
    } while (0)
