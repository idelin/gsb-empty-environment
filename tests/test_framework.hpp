#pragma once

#include <cstdio>
#include <cstdlib>
#include <string>
#include <vector>

namespace rdma_sim::test {

struct Registry {
    using Fn = void (*)();
    std::vector<std::pair<std::string, Fn>> cases;
    int failures{0};

    static Registry& instance() {
        static Registry registry;
        return registry;
    }
};

struct Registrar {
    Registrar(const char* name, Registry::Fn fn) {
        Registry::instance().cases.emplace_back(name, fn);
    }
};

inline void report_failure(const char* expr, const char* file, int line) {
    ++Registry::instance().failures;
    std::fprintf(stderr, "FAIL %s:%d: %s\n", file, line, expr);
}

}  // namespace rdma_sim::test

#define TEST_CASE(name)                                                    \
    static void name();                                                    \
    static ::rdma_sim::test::Registrar registrar_##name(#name, name);     \
    static void name()

#define CHECK(expr)                                                        \
    do {                                                                   \
        if (!(expr)) {                                                     \
            ::rdma_sim::test::report_failure(#expr, __FILE__, __LINE__);   \
            return;                                                        \
        }                                                                  \
    } while (false)

#define CHECK_EQ(a, b) CHECK((a) == (b))
#define CHECK_NE(a, b) CHECK((a) != (b))
