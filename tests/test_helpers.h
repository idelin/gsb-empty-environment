#ifndef BPTREE_TEST_HELPERS_H
#define BPTREE_TEST_HELPERS_H

#include <cstdio>
#include <cstdlib>
#include <string>
#include <vector>

namespace bptree_test {

inline int& failureCount() {
    static int failures = 0;
    return failures;
}

inline int& checkCount() {
    static int checks = 0;
    return checks;
}

#define CHECK(...)                                                      \
    do {                                                                \
        ++::bptree_test::checkCount();                                  \
        if (!(__VA_ARGS__)) {                                           \
            ++::bptree_test::failureCount();                            \
            std::fprintf(stderr, "CHECK failed: %s (%s:%d)\n",         \
                         #__VA_ARGS__, __FILE__, __LINE__);             \
        }                                                               \
    } while (0)

#define CHECK_STATUS(...)                                               \
    do {                                                                \
        ++::bptree_test::checkCount();                                  \
        auto _st = (__VA_ARGS__);                                       \
        if (!_st.ok()) {                                                \
            ++::bptree_test::failureCount();                            \
            std::fprintf(stderr, "status failed: %s (%s:%d)\n",        \
                         _st.message.c_str(), __FILE__, __LINE__);      \
        }                                                               \
    } while (0)

template <class Tree>
void checkAllKeysPresent(const Tree& tree, int keyCount) {
    for (int key = 0; key < keyCount; ++key) {
        const auto* value = tree.find(key);
        CHECK(value != nullptr);
        if (value) CHECK(*value == key);
    }
}

template <class Tree>
void checkRangeContent(const Tree& tree, int low, int high,
                       const std::vector<int>& expected) {
    std::vector<int> got;
    tree.rangeScan(low, high,
                   [&got](const int& k, const int&) { got.push_back(k); });
    CHECK(got == expected);
}

inline int summary(const char* suiteName) {
    std::printf("[%s] %d checks, %d failures\n", suiteName, checkCount(),
                failureCount());
    return failureCount() == 0 ? 0 : 1;
}

}  // namespace bptree_test

#endif  // BPTREE_TEST_HELPERS_H
