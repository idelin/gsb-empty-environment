// SPDX-License-Identifier: MIT
#include "test_util.hpp"

#include <algorithm>
#include <chrono>
#include <iomanip>
#include <string>

namespace kmip_test {

std::vector<TestCase>& registry() {
    static std::vector<TestCase> tests;
    return tests;
}

void registerTest(const char* suite, const char* name, std::function<void()> fn) {
    TestCase tc;
    tc.suite = suite;
    tc.name = name;
    tc.qualified = std::string(suite) + "." + name;
    tc.fn = std::move(fn);
    registry().push_back(std::move(tc));
}

int runAll(int argc, char** argv) {
    std::string filter;
    if (argc > 1) filter = argv[1];

    auto& tests = registry();
    size_t total = 0;
    size_t passed = 0;

    std::cout << "kmip_guard test suite (" << tests.size() << " registered tests)\n";
    for (const TestCase& tc : tests) {
        if (!filter.empty() && tc.suite.find(filter) == std::string::npos &&
            tc.name.find(filter) == std::string::npos &&
            tc.qualified.find(filter) == std::string::npos) {
            continue;
        }
        ++total;
        const auto start = std::chrono::steady_clock::now();
        std::cout << "[ RUN  ] " << tc.qualified << std::flush;
        try {
            tc.fn();
            const auto ms = std::chrono::duration_cast<std::chrono::milliseconds>(
                                std::chrono::steady_clock::now() - start)
                                .count();
            std::cout << " [ PASS ] (" << ms << " ms)\n";
            ++passed;
        } catch (const std::exception& ex) {
            std::cout << " [ FAIL ]\n         " << ex.what() << '\n';
        } catch (...) {
            std::cout << " [ FAIL ] (unknown exception)\n";
        }
    }

    std::cout << "\n" << passed << "/" << total << " tests passed";
    if (!filter.empty()) std::cout << " (filter='" << filter << "')";
    std::cout << "\n";
    return passed == total ? EXIT_SUCCESS : EXIT_FAILURE;
}

} // namespace kmip_test

int main(int argc, char** argv) {
    return kmip_test::runAll(argc, argv);
}
