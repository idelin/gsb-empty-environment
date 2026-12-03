#include "test_framework.hpp"

#include <iostream>

namespace eapaka_test {
void run_codec_tests(TestRunner& runner);
void run_kdf_tests(TestRunner& runner);
void run_sqn_tests(TestRunner& runner);
void run_gateway_flow_tests(TestRunner& runner);
}  // namespace eapaka_test

int main() {
    eapaka_test::TestRunner runner;

    std::cout << "== codec ==\n";
    eapaka_test::run_codec_tests(runner);
    std::cout << "== kdf ==\n";
    eapaka_test::run_kdf_tests(runner);
    std::cout << "== sqn ==\n";
    eapaka_test::run_sqn_tests(runner);
    std::cout << "== gateway flow ==\n";
    eapaka_test::run_gateway_flow_tests(runner);

    std::cout << "checks=" << runner.checks() << " failures=" << runner.failures() << '\n';
    return runner.failures() == 0 ? 0 : 1;
}
