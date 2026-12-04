#include "test_framework.hpp"

#include <cstdio>
#include <exception>

int main() {
    int passed = 0;
    int failed = 0;
    int checks_before = 0;

    for (const kftest::TestCase& test : kftest::registry()) {
        int failures_before = kftest::total_failures();
        std::printf("[ RUN  ] %s\n", test.name.c_str());
        try {
            test.fn();
        } catch (const std::exception& ex) {
            ++kftest::total_failures();
            std::printf("    TEST EXCEPTION: %s\n", ex.what());
        } catch (...) {
            ++kftest::total_failures();
            std::printf("    TEST EXCEPTION: unknown\n");
        }
        if (kftest::total_failures() == failures_before) {
            ++passed;
            std::printf("[ PASS ] %s\n", test.name.c_str());
        } else {
            ++failed;
            std::printf("[ FAIL ] %s\n", test.name.c_str());
        }
        checks_before = kftest::total_checks();
    }

    std::printf("\n========================================\n");
    std::printf("Tests: %d passed, %d failed (%zu registered)\n",
                passed, failed, kftest::registry().size());
    std::printf("Checks executed: %d, check failures: %d\n",
                kftest::total_checks(), kftest::total_failures());
    (void)checks_before;
    return (failed == 0 && kftest::total_failures() == 0) ? 0 : 1;
}
