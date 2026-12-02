#include <exception>
#include <iostream>
#include <stdexcept>

#include "test_common.h"

int main() {
    unsigned passed = 0;
    unsigned failed = 0;
    for (const hdmt::TestCase& tc : hdmt::registry()) {
        try {
            tc.fn();
            ++passed;
            std::cout << "[ PASS ] " << tc.name << "\n";
        } catch (const std::exception& ex) {
            ++failed;
            std::cout << "[ FAIL ] " << tc.name << ": " << ex.what()
                      << "\n";
        } catch (...) {
            ++failed;
            std::cout << "[ FAIL ] " << tc.name
                      << ": unknown exception\n";
        }
    }
    std::cout << passed << " passed, " << failed << " failed, "
              << hdmt::registry().size() << " total\n";
    return failed == 0 ? 0 : 1;
}
