#include "test_framework.hpp"

#include <vector>

namespace mioty_test {

std::vector<TestCase>& cases() {
    static std::vector<TestCase> registry;
    return registry;
}

} // namespace mioty_test

int main(int argc, char** argv) {
    return mioty_test::runAll(argc, argv);
}
