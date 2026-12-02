#include "mini_test.hpp"

#include <cstdio>
#include <iostream>

int main() {
    int failures = 0;
    int passed = 0;
    const auto& cases = gsb::pkinit::test::testRegistry();
    std::cout << "GSB PKINIT verification library: " << cases.size()
              << " test case(s)\n";
    for (const auto& testCase : cases) {
        try {
            testCase.function();
            ++passed;
            std::cout << "[PASS] " << testCase.name << '\n';
        } catch (const std::exception& error) {
            ++failures;
            std::cout << "[FAIL] " << testCase.name << " -> " << error.what() << '\n';
        }
    }
    std::cout << "------------------------------------------------------------\n";
    std::cout << passed << " passed, " << failures << " failed\n";
    return failures == 0 ? 0 : 1;
}
