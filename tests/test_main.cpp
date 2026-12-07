#include <cstdlib>
#include <iostream>

#include "test_framework.hpp"

int main(int argc, char** argv) {
    const std::string filter = argc > 1 ? argv[1] : std::string{};
    int failed = 0;
    int selected = 0;
    for (const calypso_test::TestCase& test : calypso_test::TestRegistry::instance().tests) {
        if (!filter.empty() && test.name.find(filter) == std::string::npos) continue;
        ++selected;
        std::cout << "[ RUN      ] " << test.name << '\n';
        try {
            test.function();
            std::cout << "[       OK ] " << test.name << '\n';
        } catch (const std::exception& error) {
            ++failed;
            std::cerr << "[  FAILED  ] " << test.name << ": " << error.what() << '\n';
        }
    }
    std::cout << "\n" << (selected - failed) << " / " << selected << " tests passed\n";
    return failed == 0 ? EXIT_SUCCESS : EXIT_FAILURE;
}
