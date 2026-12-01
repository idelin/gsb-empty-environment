#pragma once

#include "extsort/record.hpp"

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <exception>
#include <functional>
#include <random>
#include <string>
#include <vector>

namespace extsort_test {

struct TestCase {
    const char* name;
    std::function<void()> fn;
};

inline std::vector<TestCase>& registry() {
    static std::vector<TestCase> cases;
    return cases;
}

struct Registrar {
    Registrar(const char* name, std::function<void()> fn) {
        registry().push_back({name, std::move(fn)});
    }
};

#define TEST_CASE(name)                                                      \
    static void name();                                                      \
    static extsort_test::Registrar registrar_##name(#name, name);            \
    static void name()

#define CHECK(cond)                                                          \
    do {                                                                     \
        if (!(cond)) {                                                       \
            std::fprintf(stderr, "CHECK failed: %s (%s:%d)\n", #cond,       \
                         __FILE__, __LINE__);                                \
            std::abort();                                                    \
        }                                                                    \
    } while (0)

#define CHECK_EQ(a, b)                                                       \
    do {                                                                     \
        auto va_ = (a);                                                      \
        auto vb_ = (b);                                                      \
        if (!(va_ == vb_)) {                                                 \
            std::fprintf(stderr, "CHECK_EQ failed: %s == %s (%s:%d)\n",     \
                         #a, #b, __FILE__, __LINE__);                        \
            std::abort();                                                    \
        }                                                                    \
    } while (0)

inline std::mt19937_64& rng() {
    static std::mt19937_64 engine(0x890c3742e5ULL);
    return engine;
}

inline std::string random_key(std::size_t max_len = 24) {
    static const char alphabet[] = "abcdefghijklmnopqrstuvwxyz0123456789";
    std::uniform_int_distribution<std::size_t> len_dist(1, max_len);
    const std::size_t len = len_dist(rng());
    std::string key;
    key.reserve(len);
    std::uniform_int_distribution<int> char_dist(
        0, static_cast<int>(sizeof(alphabet) - 2));
    for (std::size_t i = 0; i < len; ++i)
        key.push_back(alphabet[char_dist(rng())]);
    return key;
}

inline std::string random_value(std::size_t max_len = 64) {
    std::uniform_int_distribution<std::size_t> len_dist(0, max_len);
    const std::size_t len = len_dist(rng());
    std::string value(len, '\0');
    std::uniform_int_distribution<int> byte_dist(0, 255);
    for (char& c : value)
        c = static_cast<char>(byte_dist(rng()));
    return value;
}

// Reference stable order matching the engine: key, then original position.
inline std::vector<extsort::Record>
reference_sorted(const std::vector<extsort::Record>& input) {
    std::vector<extsort::Record> ref = input;
    std::stable_sort(ref.begin(), ref.end(),
                     [](const extsort::Record& a,
                        const extsort::Record& b) {
                         if (a.key != b.key) return a.key < b.key;
                         return a.seq < b.seq;
                     });
    return ref;
}

} // namespace extsort_test
