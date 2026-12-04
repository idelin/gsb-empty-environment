#include "test_framework.hpp"

#include <cstdio>
#include <exception>
#include <string>

int main() {
    int failures = 0;
    const auto& tests = testfw::registry();
    std::printf("cramfs_guard unit tests: %zu registered\n", tests.size());

    for (const testfw::TestCase& test : tests) {
        std::printf("[ RUN  ] %s\n", test.name.c_str());
        try {
            test.fn();
            std::printf("[ PASS ] %s\n", test.name.c_str());
        } catch (const testfw::AssertionError& error) {
            ++failures;
            std::printf("[ FAIL ] %s\n        %s\n", test.name.c_str(),
                        error.what());
        } catch (const std::exception& error) {
            ++failures;
            std::printf("[ ERROR] %s\n        uncaught exception: %s\n",
                        test.name.c_str(), error.what());
        } catch (...) {
            ++failures;
            std::printf("[ ERROR] %s\n        unknown exception\n",
                        test.name.c_str());
        }
    }

    const int passed = static_cast<int>(tests.size()) - failures;
    std::printf("\n==== %d/%zu tests passed, %d failed ====\n", passed,
                tests.size(), failures);
    return failures == 0 ? 0 : 1;
}
