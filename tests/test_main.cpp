#include "test_framework.hpp"

#include <cstdlib>
#include <iostream>

namespace u2ftest {

std::vector<TestCase>& test_registry() {
    static std::vector<TestCase> registry;
    return registry;
}

void report_failure(const char* expression, const char* file, int line,
                    const std::string& message) {
    std::ostringstream stream;
    stream << file << ':' << line << ": failure in " << expression << ": " << message;
    throw TestFailure(stream.str());
}

int run_all_tests() {
    int passed = 0;
    int failed = 0;
    for (const TestCase& test : test_registry()) {
        try {
            test.function();
            ++passed;
            std::cout << "[PASS] " << test.name << '\n';
        } catch (const TestFailure& failure) {
            ++failed;
            std::cout << "[FAIL] " << test.name << " -- " << failure.what() << '\n';
        } catch (const std::exception& exception) {
            ++failed;
            std::cout << "[ERROR] " << test.name << " -- unexpected exception: "
                      << exception.what() << '\n';
        }
    }
    std::cout << "\n" << passed << " passed, " << failed << " failed, "
              << test_registry().size() << " total\n";
    return failed == 0 ? EXIT_SUCCESS : EXIT_FAILURE;
}

} // namespace u2ftest

int main() {
    return u2ftest::run_all_tests();
}
