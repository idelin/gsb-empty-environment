#include "test_support.hpp"

namespace p25test {
void run_aes_tests();
void run_lfsr_mi_tests();
void run_frame_tests();
void run_lla_tests();
void run_integration_tests();
} // namespace p25test

int main() {
    p25test::run_aes_tests();
    p25test::run_lfsr_mi_tests();
    p25test::run_frame_tests();
    p25test::run_lla_tests();
    p25test::run_integration_tests();

    std::printf("p25_security tests: %d checks, %d failures\n",
                p25test::check_count(), p25test::failure_count());
    return p25test::failure_count() == 0 ? 0 : 1;
}
