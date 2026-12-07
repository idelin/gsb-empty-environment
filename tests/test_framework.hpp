#pragma once

#include <functional>
#include <iostream>
#include <sstream>
#include <stdexcept>
#include <string>
#include <vector>

#include "calypso/common.hpp"

namespace calypso_test {

struct TestCase {
    std::string name;
    std::function<void()> function;
};

class TestRegistry {
public:
    static TestRegistry& instance() {
        static TestRegistry registry;
        return registry;
    }

    int add(const std::string& name, std::function<void()> function) {
        tests.push_back({name, std::move(function)});
        return static_cast<int>(tests.size());
    }

    std::vector<TestCase> tests;
};

class TestAssertion : public std::runtime_error {
public:
    explicit TestAssertion(const std::string& message) : std::runtime_error(message) {}
};

inline void checkTrue(bool condition, const char* expression, const char* file, int line) {
    if (!condition) {
        std::ostringstream stream;
        stream << file << ':' << line << " CHECK failed: " << expression;
        throw TestAssertion(stream.str());
    }
}

template <typename Actual, typename Expected>
void checkEqual(const Actual& actual, const Expected& expected, const char* actual_text,
                 const char* expected_text, const char* file, int line) {
    if (!(actual == expected)) {
        std::ostringstream stream;
        stream << file << ':' << line << " CHECK_EQ failed: " << actual_text << " != "
               << expected_text;
        throw TestAssertion(stream.str());
    }
}

}  // namespace calypso_test

#define TEST(name)                                                                               \
    static void name();                                                                          \
    static const int registrar_##name =                                                          \
        ::calypso_test::TestRegistry::instance().add(#name, name);                               \
    static void name()

#define CHECK(condition) ::calypso_test::checkTrue((condition), #condition, __FILE__, __LINE__)

#define CHECK_EQ(actual, expected)                                                               \
    ::calypso_test::checkEqual((actual), (expected), #actual, #expected, __FILE__, __LINE__)

#define CHECK_NE(actual, expected) CHECK(!((actual) == (expected)))

#define CHECK_THROWS(expression)                                                                \
    do {                                                                                         \
        bool calypso_test_caught = false;                                                         \
        try {                                                                                    \
            (void)(expression);                                                                  \
        } catch (const std::exception&) {                                                        \
            calypso_test_caught = true;                                                         \
        }                                                                                        \
        CHECK(calypso_test_caught);                                                              \
    } while (0)

#define CHECK_THROWS_CODE(expression, expected_code)                                             \
    do {                                                                                         \
        bool calypso_test_caught = false;                                                         \
        ::calypso::ErrorCode calypso_test_code = ::calypso::ErrorCode::Ok;                       \
        try {                                                                                    \
            (void)(expression);                                                                  \
        } catch (const ::calypso::CalypsoError& error) {                                         \
            calypso_test_caught = true;                                                         \
            calypso_test_code = error.code();                                                    \
        }                                                                                        \
        CHECK(calypso_test_caught);                                                              \
        CHECK_EQ(calypso_test_code, expected_code);                                              \
    } while (0)
