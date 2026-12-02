#include "minitest.hpp"

#include <iostream>

namespace minitest {

std::vector<TestCase>& registry() {
    static std::vector<TestCase> cases;
    return cases;
}

int registerCase(const char* name, std::function<void()> body) {
    registry().push_back(TestCase{name, std::move(body)});
    return 0;
}

}  // namespace minitest

int main() {
    int passed = 0;
    int failed = 0;

    for (const minitest::TestCase& test : minitest::registry()) {
        try {
            test.body();
            ++passed;
            std::cout << "[PASS] " << test.name << '\n';
        } catch (const std::exception& error) {
            ++failed;
            std::cout << "[FAIL] " << test.name << "\n       " << error.what() << '\n';
        }
    }

    std::cout << "\n========================================\n";
    std::cout << passed << " passed, " << failed << " failed, "
              << minitest::registry().size() << " total\n";
    return failed == 0 ? 0 : 1;
}
