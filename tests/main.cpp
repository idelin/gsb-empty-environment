#include <algorithm>
#include <cstdlib>
#include <iostream>
#include <string>

#include "test_framework.hpp"

namespace ddp_test {

std::vector<TestCase>& registry() {
    static std::vector<TestCase> cases;
    return cases;
}

int registerCase(const char* name, std::function<void()> function) {
    registry().push_back(TestCase{name != nullptr ? name : "<unnamed>", std::move(function)});
    return 0;
}

int runAll(int argc, char** argv) {
    std::vector<TestCase> cases = registry();
    std::sort(cases.begin(), cases.end(),
              [](const TestCase& lhs, const TestCase& rhs) { return lhs.name < rhs.name; });

    std::string filter;
    if (argc > 1) {
        filter = argv[1];
    }

    int passed = 0;
    int failed = 0;
    for (const TestCase& testCase : cases) {
        if (!filter.empty() && testCase.name.find(filter) == std::string::npos) {
            continue;
        }
        std::cout << "[ RUN      ] " << testCase.name << std::endl;
        try {
            testCase.function();
            ++passed;
            std::cout << "[       OK ] " << testCase.name << std::endl;
        } catch (const TestFailure& failure) {
            ++failed;
            std::cout << "[  FAILED  ] " << testCase.name << " - " << failure.what() << std::endl;
        } catch (const std::exception& exception) {
            ++failed;
            std::cout << "[  FAILED  ] " << testCase.name << " - unexpected exception: "
                      << exception.what() << std::endl;
        } catch (...) {
            ++failed;
            std::cout << "[  FAILED  ] " << testCase.name << " - unknown exception" << std::endl;
        }
    }

    std::cout << "========================================" << std::endl;
    std::cout << "tests passed: " << passed << ", failed: " << failed << std::endl;
    return failed == 0 ? EXIT_SUCCESS : EXIT_FAILURE;
}

}  // namespace ddp_test

int main(int argc, char** argv) {
    return ddp_test::runAll(argc, argv);
}
