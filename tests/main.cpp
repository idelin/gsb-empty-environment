#include "minitest.hpp"

#include <cstdio>

int main() {
    int failed_cases = 0;
    int total_checks = 0;

    for (const minitest::TestCase& test_case : minitest::registry()) {
        minitest::reset_counters();
        std::printf("[ RUN  ] %s\n", test_case.name.c_str());
        test_case.function();
        total_checks += minitest::check_count();

        if (minitest::failure_count() != 0) {
            ++failed_cases;
            std::printf("[ FAIL ] %s (%d failed check(s) of %d)\n",
                        test_case.name.c_str(), minitest::failure_count(),
                        minitest::check_count());
        } else {
            std::printf("[ PASS ] %s (%d check(s))\n", test_case.name.c_str(),
                        minitest::check_count());
        }
    }

    std::printf("\n%zu test case(s), %d case(s) failed, %d check(s) total\n",
                minitest::registry().size(), failed_cases, total_checks);
    return failed_cases == 0 ? 0 : 1;
}
