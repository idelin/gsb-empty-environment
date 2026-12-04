#pragma once

#include <cstdio>
#include <cstring>
#include <string>
#include <vector>
#include "wapi/types.hpp"

namespace wapi_test {

struct TestRegistry {
    struct Case {
        const char* name;
        void (*fn)();
    };
    std::vector<Case>& cases() {
        static std::vector<Case> value;
        return value;
    }
    int failures = 0;
    const char* current = "";

    static TestRegistry& instance() {
        static TestRegistry reg;
        return reg;
    }
};

struct Registrar {
    Registrar(const char* name, void (*fn)()) {
        TestRegistry::instance().cases().push_back({name, fn});
    }
};

inline void fail(const char* expr, const char* file, int line) {
    auto& reg = TestRegistry::instance();
    std::printf("  [FAIL] %s:%d: %s (in %s)\n", file, line, expr, reg.current);
    ++reg.failures;
}

inline std::vector<uint8_t> bytes(std::initializer_list<uint8_t> vals) {
    return std::vector<uint8_t>(vals);
}

inline std::vector<uint8_t> hexToBytes(const std::string& hex) {
    std::vector<uint8_t> out;
    for (std::size_t i = 0; i + 1 < hex.size(); i += 2) {
        auto nib = [](char c) -> int {
            if (c >= '0' && c <= '9') return c - '0';
            if (c >= 'a' && c <= 'f') return c - 'a' + 10;
            if (c >= 'A' && c <= 'F') return c - 'A' + 10;
            return 0;
        };
        out.push_back(uint8_t((nib(hex[i]) << 4) | nib(hex[i + 1])));
    }
    return out;
}

inline std::string bytesToHex(const std::vector<uint8_t>& b) {
    static const char* d = "0123456789ABCDEF";
    std::string s;
    for (uint8_t v : b) {
        s.push_back(d[v >> 4]);
        s.push_back(d[v & 0xF]);
    }
    return s;
}

}  // namespace wapi_test

#define WAPI_TEST(name)                                                          \
    static void name();                                                          \
    static ::wapi_test::Registrar registrar_##name(#name, name);                \
    static void name()

#define CHECK(cond)                                                              \
    do {                                                                         \
        if (!(cond)) ::wapi_test::fail(#cond, __FILE__, __LINE__);               \
    } while (0)

#define CHECK_EQ(a, b)                                                           \
    do {                                                                         \
        auto va = (a);                                                           \
        auto vb = (b);                                                           \
        if (!(va == vb)) {                                                       \
            std::printf("  [FAIL] %s:%d: %s != %s (in %s)\n", __FILE__,         \
                        __LINE__, #a, #b,                                        \
                        ::wapi_test::TestRegistry::instance().current);          \
            ++::wapi_test::TestRegistry::instance().failures;                   \
        }                                                                        \
    } while (0)

#define CHECK_STATUS(expr, expected)                                             \
    do {                                                                         \
        auto st = (expr);                                                        \
        if (st != (expected)) {                                                  \
            std::printf("  [FAIL] %s:%d: status %d != %d (%s) (in %s)\n",       \
                        __FILE__, __LINE__, static_cast<int>(st),                \
                        static_cast<int>(expected), #expr,                      \
                        ::wapi_test::TestRegistry::instance().current);          \
            ++::wapi_test::TestRegistry::instance().failures;                   \
        }                                                                        \
    } while (0)
