#include "test_framework.hpp"

#include <cstdio>
#include <cstdlib>
#include <string>

namespace aries_test {

std::vector<TestCase>& testRegistry() {
    static std::vector<TestCase> registry;
    return registry;
}

int registerTestCase(const std::string& suite, const std::string& name,
                     void (*fn)()) {
    testRegistry().push_back(TestCase{suite, name, fn});
    return 0;
}

void failAssertion(const std::string& expression, const char* file,
                   int line) {
    throw TestAssertion(expression + "  [" + file + ":" +
                        std::to_string(line) + "]");
}

}  // namespace aries_test

int main(int argc, char** argv) {
    using namespace aries_test;

    int run = 0;
    int failed = 0;
    for (const TestCase& tc : testRegistry()) {
        std::string filter_error;
        if (!shouldRunSuite(tc.suite, argc, argv, &filter_error)) {
            if (!filter_error.empty()) {
                std::cerr << filter_error << '\n';
                return 2;
            }
            continue;
        }
        ++run;
        std::cout << "[ RUN  ] " << tc.suite << " / " << tc.name << '\n';
        try {
            tc.fn();
            std::cout << "[  OK  ] " << tc.suite << " / " << tc.name << '\n';
        } catch (const std::exception& ex) {
            ++failed;
            std::cerr << "[ FAIL ] " << tc.suite << " / " << tc.name
                      << " : " << ex.what() << '\n';
        } catch (...) {
            ++failed;
            std::cerr << "[ FAIL ] " << tc.suite << " / " << tc.name
                      << " : unknown exception\n";
        }
    }

    std::cout << "----------------------------------------\n";
    std::cout << run - failed << " passed, " << failed
              << " failed, " << run << " run\n";
    return failed == 0 ? 0 : 1;
}
