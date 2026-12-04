#include <cstdio>
#include <exception>
#include <utility>

#include "ldacs_test.hpp"

namespace ldacs::test {

std::vector<TestCase>& testRegistry() {
    static std::vector<TestCase> registry;
    return registry;
}

void registerTestCase(const char* name, std::function<void()> function) {
    testRegistry().push_back(TestCase{name, std::move(function)});
}

} // namespace ldacs::test

int main() {
    int failed = 0;
    const auto& cases = ldacs::test::testRegistry();

    for (const auto& testCase : cases) {
        try {
            testCase.function();
            std::printf("[PASS] %s\n", testCase.name.c_str());
        } catch (const std::exception& error) {
            ++failed;
            std::printf("[FAIL] %s\n  %s\n", testCase.name.c_str(), error.what());
        }
    }

    std::printf("\n%zu test cases run, %d failed.\n", cases.size(), failed);
    return failed == 0 ? 0 : 1;
}
