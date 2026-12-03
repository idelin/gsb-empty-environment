#include "TestLite.hpp"

#include <exception>

namespace testlite {

std::vector<TestCase>& cases() {
    static std::vector<TestCase> registry;
    return registry;
}

int& checkCount() {
    static int count = 0;
    return count;
}

int& failureCount() {
    static int count = 0;
    return count;
}

} // namespace testlite

int main() {
    return testlite::runAll();
}
