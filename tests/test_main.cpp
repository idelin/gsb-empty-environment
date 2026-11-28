#include "test_framework.hpp"

#include <iostream>

int main() {
    std::size_t passed = 0;
    for (const tf::TestCase& test : tf::registry()) {
        const int before = tf::failures();
        test.function();
        if (tf::failures() == before) {
            ++passed;
            std::cout << "[PASS] " << test.name << "\n";
        } else {
            std::cout << "[FAIL] " << test.name << "\n";
        }
    }

    std::cout << "\n" << passed << "/" << tf::registry().size() << " tests passed\n";
    return tf::failures() == 0 ? 0 : 1;
}
