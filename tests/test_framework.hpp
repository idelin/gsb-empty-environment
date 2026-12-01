#pragma once

#include <cmath>
#include <exception>
#include <functional>
#include <iomanip>
#include <iostream>
#include <sstream>
#include <string>
#include <vector>

#include "ddp_comm/schedule.hpp"
#include "ddp_comm/types.hpp"

inline std::ostream& operator<<(std::ostream& stream, ddp::ReduceOp op) {
    return stream << ddp::reduceOpName(op);
}

inline std::ostream& operator<<(std::ostream& stream, ddp::InstrKind kind) {
    switch (kind) {
        case ddp::InstrKind::Send:
            return stream << "Send";
        case ddp::InstrKind::Recv:
            return stream << "Recv";
        case ddp::InstrKind::Reduce:
            return stream << "Reduce";
        case ddp::InstrKind::Scale:
            return stream << "Scale";
    }
    return stream << "UnknownInstr";
}

template <typename T>
inline std::ostream& operator<<(std::ostream& stream, const std::vector<T>& values) {
    stream << '[';
    for (std::size_t i = 0; i < values.size(); ++i) {
        if (i != 0) {
            stream << ", ";
        }
        stream << values[i];
    }
    return stream << ']';
}

namespace ddp_test {

struct TestCase {
    std::string name;
    std::function<void()> function;
};

std::vector<TestCase>& registry();
int registerCase(const char* name, std::function<void()> function);

class TestFailure : public std::runtime_error {
public:
    explicit TestFailure(const std::string& message) : std::runtime_error(message) {}
};

[[noreturn]] inline void failAt(const char* file, int line, const std::string& expression) {
    std::ostringstream message;
    message << file << ":" << line << " " << expression;
    throw TestFailure(message.str());
}

int runAll(int argc, char** argv);

}  // namespace ddp_test

#define DDP_TEST_CONCAT_(a, b) a##b
#define DDP_TEST_CONCAT(a, b) DDP_TEST_CONCAT_(a, b)

#define TEST_CASE(name)                                                                          \
    static void DDP_TEST_CONCAT(ddp_test_body_, name)();                                         \
    static int DDP_TEST_CONCAT(ddp_test_reg_, name) =                                             \
        ::ddp_test::registerCase(#name, &DDP_TEST_CONCAT(ddp_test_body_, name));               \
    static void DDP_TEST_CONCAT(ddp_test_body_, name)()

#define CHECK(condition)                                                                         \
    do {                                                                                         \
        if (!(condition)) {                                                                      \
            ::ddp_test::failAt(__FILE__, __LINE__, std::string("CHECK failed: ") + #condition);\
        }                                                                                        \
    } while (false)

#define CHECK_MSG(condition, message)                                                            \
    do {                                                                                         \
        if (!(condition)) {                                                                      \
            ::ddp_test::failAt(__FILE__, __LINE__,                                              \
                                  std::string("CHECK failed: ") + #condition + " (" + (message) + ")"); \
        }                                                                                        \
    } while (false)

#define CHECK_EQ(actual, expected)                                                              \
    do {                                                                                         \
        auto ddp_check_actual = (actual);                                                        \
        auto ddp_check_expected = (expected);                                                    \
        if (!(ddp_check_actual == ddp_check_expected)) {                                         \
            std::ostringstream ddp_check_stream;                                                 \
            ddp_check_stream << "CHECK_EQ failed: " << #actual << " == " << #expected           \
                             << " (actual=" << ddp_check_actual << ", expected="                \
                             << ddp_check_expected << ")";                                       \
            ::ddp_test::failAt(__FILE__, __LINE__, ddp_check_stream.str());                     \
        }                                                                                        \
    } while (false)

#define CHECK_NEAR(actual, expected, tolerance)                                                 \
    do {                                                                                         \
        float ddp_check_actual = static_cast<float>(actual);                                    \
        float ddp_check_expected = static_cast<float>(expected);                                 \
        float ddp_check_diff = std::fabs(ddp_check_actual - ddp_check_expected);                 \
        float ddp_check_scale = std::max(std::fabs(ddp_check_actual),                           \
                                         std::fabs(ddp_check_expected));                         \
        if (ddp_check_diff > tolerance * std::max(1.0f, ddp_check_scale)) {                     \
            std::ostringstream ddp_check_stream;                                                 \
            ddp_check_stream << "CHECK_NEAR failed: " << #actual << " ~ " << #expected          \
                             << " (actual=" << ddp_check_actual << ", expected="                \
                             << ddp_check_expected << ", diff=" << ddp_check_diff << ")";       \
            ::ddp_test::failAt(__FILE__, __LINE__, ddp_check_stream.str());                     \
        }                                                                                        \
    } while (false)

#define CHECK_THROWS(expression, exception_type)                                                \
    do {                                                                                         \
        bool ddp_check_threw = false;                                                           \
        try {                                                                                    \
            (void)(expression);                                                                  \
        } catch (const exception_type&) {                                                        \
            ddp_check_threw = true;                                                              \
        } catch (...) {                                                                          \
            ::ddp_test::failAt(__FILE__, __LINE__,                                              \
                                std::string("CHECK_THROWS failed: ") + #expression +            \
                                    " threw a different exception");                            \
        }                                                                                        \
        if (!ddp_check_threw) {                                                                  \
            ::ddp_test::failAt(__FILE__, __LINE__,                                              \
                                std::string("CHECK_THROWS failed: ") + #expression +            \
                                    " did not throw " + #exception_type);                       \
        }                                                                                        \
    } while (false)
