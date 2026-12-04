#pragma once

#include <openexr_guard/openexr_guard.hpp>

#include <cstdio>
#include <exception>
#include <functional>
#include <sstream>
#include <string>
#include <vector>

namespace ogtest {

struct TestCase {
    std::string name;
    std::function<void()> function;
};

std::vector<TestCase>& testCases();

int registerTestCase(const char* name, std::function<void()> function);

extern int g_checkCount;
extern int g_failureCount;

class TestFailure : public std::exception {
public:
    explicit TestFailure(std::string message) : message_(std::move(message)) {}
    const char* what() const noexcept override { return message_.c_str(); }

private:
    std::string message_;
};

void reportFailure(const char* file, int line, const std::string& detail);

inline bool hasCode(const openexr_guard::Report& report,
                    openexr_guard::Code code) {
    return report.hasCode(code);
}

inline int countCode(const openexr_guard::Report& report,
                     openexr_guard::Code code) {
    int count = 0;
    for (const auto& finding : report.findings) {
        if (finding.code == code) ++count;
    }
    return count;
}

inline const openexr_guard::Finding* findCode(
    const openexr_guard::Report& report, openexr_guard::Code code) {
    return report.findCode(code);
}

} // namespace ogtest

#define OG_CHECK(condition)                                                       \
    do {                                                                          \
        ++ogtest::g_checkCount;                                                   \
        if (!(condition)) {                                                       \
            ogtest::reportFailure(__FILE__, __LINE__,                             \
                                  std::string("CHECK failed: ") + #condition);    \
        }                                                                         \
    } while (0)

#define OG_REQUIRE(condition)                                                     \
    do {                                                                          \
        ++ogtest::g_checkCount;                                                   \
        if (!(condition)) {                                                       \
            ogtest::reportFailure(__FILE__, __LINE__,                             \
                                  std::string("REQUIRE failed: ") + #condition);  \
            throw ogtest::TestFailure(#condition);                                \
        }                                                                         \
    } while (0)

#define OG_CHECK_EQ(actual, expected)                                             \
    do {                                                                          \
        ++ogtest::g_checkCount;                                                   \
        const auto og_actual_ = (actual);                                         \
        const auto og_expected_ = (expected);                                     \
        if (!(og_actual_ == og_expected_)) {                                      \
            std::ostringstream og_stream_;                                        \
            og_stream_ << "CHECK_EQ failed: " #actual " = " << og_actual_        \
                       << ", expected " << og_expected_;                          \
            ogtest::reportFailure(__FILE__, __LINE__, og_stream_.str());          \
        }                                                                         \
    } while (0)

#define TEST_CASE(name)                                                           \
    static void name();                                                           \
    static const int og_registrar_##name =                                        \
        ogtest::registerTestCase(#name, &name);                                    \
    static void name()
