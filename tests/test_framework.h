// Minimal zero-dependency test harness.
#ifndef CGL_TEST_FRAMEWORK_H
#define CGL_TEST_FRAMEWORK_H

#include <cstdio>
#include <cstdlib>
#include <functional>
#include <vector>

namespace cgltest {

struct Case {
    const char* name;
    std::function<void()> fn;
};

inline std::vector<Case>& Registry() {
    static std::vector<Case> reg;
    return reg;
}

struct Registrar {
    Registrar(const char* name, std::function<void()> fn) {
        Registry().push_back({name, std::move(fn)});
    }
};

inline int RunAll() {
    int failed = 0;
    for (const auto& tc : Registry()) {
        std::printf("[ RUN      ] %s\n", tc.name);
        try {
            tc.fn();
        } catch (const std::exception& e) {
            std::printf("  uncaught exception: %s\n", e.what());
            ++failed;
            std::printf("[  FAILED  ] %s\n", tc.name);
            continue;
        }
        std::printf("[       OK ] %s\n", tc.name);
    }
    std::printf("\n%zu tests, %d failed\n", Registry().size(), failed);
    return failed == 0 ? 0 : 1;
}

}  // namespace cgltest

#define CGL_TEST(name)                                                  \
    static void name();                                                 \
    static cgltest::Registrar reg_##name(#name, name);                 \
    static void name()

#define CGL_CHECK(cond)                                                 \
    do {                                                                \
        if (!(cond)) {                                                  \
            std::fprintf(stderr, "  CHECK failed: %s (%s:%d)\n",        \
                         #cond, __FILE__, __LINE__);                    \
            std::abort();                                               \
        }                                                               \
    } while (0)

#define CGL_CHECK_EQ(a, b)                                              \
    do {                                                                \
        auto va_ = (a);                                                 \
        auto vb_ = (b);                                                 \
        if (!(va_ == vb_)) {                                            \
            std::fprintf(stderr,                                        \
                         "  CHECK_EQ failed: %s != %s (%s:%d)\n",      \
                         #a, #b, __FILE__, __LINE__);                   \
            std::abort();                                               \
        }                                                               \
    } while (0)

#endif  // CGL_TEST_FRAMEWORK_H
