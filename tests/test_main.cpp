#include "test_framework.hpp"

#include <exception>
#include <iostream>

namespace isa100_test {

std::vector<TestCase>& registry() {
    static std::vector<TestCase> cases;
    return cases;
}

int& failure_count() {
    static int failures = 0;
    return failures;
}

void report_failure(const char* file, int line, const std::string& expression) {
    ++failure_count();
    std::cerr << "  CHECK FAILED " << file << ':' << line << " : " << expression << '\n';
}

} // namespace isa100_test

int main() {
    std::cout << "ISA100.11a security engine unit tests\n";
    std::cout << "======================================\n";

    int failed_cases = 0;
    for (const isa100_test::TestCase& test_case : isa100_test::registry()) {
        const int failures_before = isa100_test::failure_count();
        std::cout << "[ RUN  ] " << test_case.name << '\n';
        try {
            test_case.function();
        } catch (const std::exception& exception) {
            ++isa100_test::failure_count();
            std::cerr << "  UNCAUGHT EXCEPTION: " << exception.what() << '\n';
        } catch (...) {
            ++isa100_test::failure_count();
            std::cerr << "  UNKNOWN EXCEPTION\n";
        }
        if (isa100_test::failure_count() > failures_before) {
            ++failed_cases;
            std::cout << "[ FAIL ] " << test_case.name << '\n';
        } else {
            std::cout << "[  OK  ] " << test_case.name << '\n';
        }
    }

    std::cout << "--------------------------------------\n";
    std::cout << isa100_test::registry().size() << " cases, "
              << isa100_test::failure_count() << " failed checks, " << failed_cases
              << " failed cases\n";
    return isa100_test::failure_count() == 0 ? 0 : 1;
}
