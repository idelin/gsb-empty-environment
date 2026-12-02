#pragma once

#include <cstdio>
#include <cstdlib>
#include <functional>
#include <stdexcept>
#include <string>
#include <vector>

namespace clockpro_test {

struct TestCase {
    std::string name;
    std::function<void()> fn;
};

inline std::vector<TestCase>& registry() {
    static std::vector<TestCase> cases;
    return cases;
}

struct Registrar {
    Registrar(const std::string& name, std::function<void()> fn) {
        registry().push_back({name, std::move(fn)});
    }
};

inline int run_all() {
    int failed = 0;
    for (const auto& tc : registry()) {
        try {
            tc.fn();
            std::printf("[ PASS ] %s\n", tc.name.c_str());
        } catch (const std::exception& ex) {
            ++failed;
            std::printf("[ FAIL ] %s: %s\n", tc.name.c_str(), ex.what());
        } catch (...) {
            ++failed;
            std::printf("[ FAIL ] %s: unknown exception\n", tc.name.c_str());
        }
    }
    std::printf("\n%zu tests, %d failed\n", registry().size(), failed);
    return failed == 0 ? 0 : 1;
}

} // namespace clockpro_test

#define CLOCKPRO_TEST(name)                                                    \
    static void name();                                                        \
    static ::clockpro_test::Registrar registrar_##name(#name, name);           \
    static void name()

#define CHECK(cond)                                                            \
    do {                                                                       \
        if (!(cond)) {                                                         \
            throw std::runtime_error(std::string("CHECK failed: ") + #cond +   \
                                     " at " + __FILE__ + ":" +                 \
                                     std::to_string(__LINE__));                \
        }                                                                      \
    } while (0)

#define CHECK_EQ(a, b)                                                         \
    do {                                                                       \
        auto va_ = (a);                                                        \
        auto vb_ = (b);                                                        \
        if (!(va_ == vb_)) {                                                   \
            throw std::runtime_error(std::string("CHECK_EQ failed: ") +        \
                                     #a " == " #b " at " + __FILE__ + ":" +    \
                                     std::to_string(__LINE__));                \
        }                                                                      \
    } while (0)

#define CLOCKPRO_DEFINE_CMP(name, op)                                          \
    template <class A, class B>                                                \
    inline void check_##name(const A& a, const B& b, const char* sa,           \
                             const char* sb, const char* file, int line) {     \
        if (!(a op b)) {                                                       \
            throw std::runtime_error(std::string(#name " failed: ") + sa +     \
                                     " " #op " " + sb + " at " + file + ":" +  \
                                     std::to_string(line));                    \
        }                                                                      \
    }

CLOCKPRO_DEFINE_CMP(lt, <)
CLOCKPRO_DEFINE_CMP(le, <=)
CLOCKPRO_DEFINE_CMP(gt, >)
CLOCKPRO_DEFINE_CMP(ge, >=)
CLOCKPRO_DEFINE_CMP(ne, !=)

#define CHECK_LT(a, b) check_lt((a), (b), #a, #b, __FILE__, __LINE__)
#define CHECK_LE(a, b) check_le((a), (b), #a, #b, __FILE__, __LINE__)
#define CHECK_GT(a, b) check_gt((a), (b), #a, #b, __FILE__, __LINE__)
#define CHECK_GE(a, b) check_ge((a), (b), #a, #b, __FILE__, __LINE__)
#define CHECK_NE(a, b) check_ne((a), (b), #a, #b, __FILE__, __LINE__)
