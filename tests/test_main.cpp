#include "test_framework.hpp"

#include <cstdlib>
#include <iostream>

namespace ogtest {

std::vector<TestCase>& testCases() {
    static std::vector<TestCase> cases;
    return cases;
}

int registerTestCase(const char* name, std::function<void()> function) {
    testCases().push_back(TestCase{name, std::move(function)});
    return 0;
}

int g_checkCount = 0;
int g_failureCount = 0;

void reportFailure(const char* file, int line, const std::string& detail) {
    ++g_failureCount;
    std::cerr << "  FAIL " << file << ":" << line << " " << detail << "\n";
}

} // namespace ogtest

int main(int argc, char** argv) {
    const std::string filter = argc > 1 ? argv[1] : "";
    int passed = 0;
    int failed = 0;

    for (const ogtest::TestCase& test : ogtest::testCases()) {
        if (!filter.empty() && test.name.find(filter) == std::string::npos) {
            continue;
        }
        std::cout << "[ RUN  ] " << test.name << "\n";
        const int before = ogtest::g_failureCount;
        try {
            test.function();
        } catch (const ogtest::TestFailure&) {
            // Fatal assertion already reported.
        } catch (const std::exception& error) {
            ++ogtest::g_failureCount;
            std::cerr << "  FAIL uncaught exception: " << error.what() << "\n";
        }
        if (ogtest::g_failureCount == before) {
            std::cout << "[  OK  ] " << test.name << "\n";
            ++passed;
        } else {
            std::cout << "[ FAIL ] " << test.name << "\n";
            ++failed;
        }
    }

    std::cout << "\n" << ogtest::g_checkCount << " checks, "
              << ogtest::g_failureCount << " failed assertions, " << passed
              << " test(s) passed, " << failed << " test(s) failed\n";
    return failed == 0 && ogtest::g_failureCount == 0 ? 0 : 1;
}
