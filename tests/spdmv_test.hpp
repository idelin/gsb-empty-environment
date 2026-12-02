#pragma once

#include <cstdio>
#include <cstdlib>
#include <functional>
#include <string>
#include <vector>

namespace spdmv_test {

struct TestCase {
    std::string name;
    std::function<void()> fn;
};

std::vector<TestCase>& registry();
int& failures();
int& checks();

struct Registrar {
    Registrar(const char* name, std::function<void()> fn) {
        registry().push_back({name, std::move(fn)});
    }
};

int runAll();

inline void reportFailure(const char* file, int line, const std::string& detail) {
    ++failures();
    std::printf("  FAIL %s:%d: %s\n", file, line, detail.c_str());
}

}  // namespace spdmv_test

#define SPDMV_TEST(name)                                                        \
    static void spdmv_test_fn_##name();                                        \
    static spdmv_test::Registrar spdmv_test_reg_##name(                         \
        #name, &spdmv_test_fn_##name);                                          \
    static void spdmv_test_fn_##name()

#define CHECK(cond)                                                             \
    do {                                                                       \
        ++spdmv_test::checks();                                                \
        if (!(cond)) {                                                         \
            spdmv_test::reportFailure(__FILE__, __LINE__,                      \
                                      std::string("CHECK failed: ") + #cond);   \
        }                                                                      \
    } while (0)

#define CHECK_EQ(a, b)                                                          \
    do {                                                                       \
        ++spdmv_test::checks();                                                \
        auto _spdmv_a = (a);                                                   \
        auto _spdmv_b = (b);                                                   \
        if (!(_spdmv_a == _spdmv_b)) {                                         \
            spdmv_test::reportFailure(                                         \
                __FILE__, __LINE__,                                            \
                std::string("CHECK_EQ failed: ") + #a " == " #b);               \
        }                                                                      \
    } while (0)

#define CHECK_TRUE(cond) CHECK(cond)
#define CHECK_FALSE(cond) CHECK(!(cond))

#define CHECK_STATUS_OK(st)                                                    \
    do {                                                                       \
        ++spdmv_test::checks();                                                \
        const auto& _spdmv_st = (st);                                          \
        if (!_spdmv_st.ok()) {                                                 \
            spdmv_test::reportFailure(                                         \
                __FILE__, __LINE__,                                            \
                std::string("expected OK but got ") +                          \
                    spdmv::errorName(_spdmv_st.code) + ": " +                 \
                    _spdmv_st.message);                                         \
        }                                                                      \
    } while (0)

#define CHECK_ERROR_CODE(st, expected)                                         \
    do {                                                                       \
        ++spdmv_test::checks();                                                \
        const auto& _spdmv_st = (st);                                          \
        if (_spdmv_st.code != spdmv::Error::expected) {                        \
            spdmv_test::reportFailure(                                         \
                __FILE__, __LINE__,                                            \
                std::string("expected error ") + #expected " but got " +        \
                    spdmv::errorName(_spdmv_st.code) + ": " +                 \
                    _spdmv_st.message);                                         \
        }                                                                      \
    } while (0)
