#include <cstdio>
#include <exception>
#include "test_util.hpp"

int main() {
    int passed = 0;
    for (const auto& tc : extsort_test::registry()) {
        try {
            tc.fn();
        } catch (const std::exception& e) {
            std::fprintf(stderr, "[FAIL] %s: %s\n", tc.name, e.what());
            return 1;
        } catch (...) {
            std::fprintf(stderr, "[FAIL] %s: unknown exception\n", tc.name);
            return 1;
        }
        std::printf("[ OK ] %s\n", tc.name);
        ++passed;
    }
    std::printf("\n%d test(s) passed\n", passed);
    return 0;
}
