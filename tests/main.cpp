#include "test_framework.hpp"

#include <exception>

namespace gpon_test {

std::vector<TestCase>& registry() {
    static std::vector<TestCase> instances;
    return instances;
}

Registrar::Registrar(const char* name, void (*function)()) {
    registry().push_back(TestCase{name, std::function<void()>(function)});
}

int totalChecks = 0;
int totalFailures = 0;
int suiteChecks = 0;
int suiteFailures = 0;
const char* currentSuite = "";

void reportFailure(const char* file, int line, const std::string& message) {
    ++totalFailures;
    ++suiteFailures;
    std::printf("  FAIL %s:%d  %s\n", file, line, message.c_str());
}

} // namespace gpon_test

int main() {
    using namespace gpon_test;
    int failedSuites = 0;

    for (const TestCase& testCase : registry()) {
        currentSuite = testCase.name;
        suiteChecks = 0;
        suiteFailures = 0;
        std::printf("[ RUN  ] %s\n", testCase.name);
        try {
            testCase.function();
        } catch (const std::exception& exception) {
            reportFailure(__FILE__, __LINE__,
                          std::string("uncaught exception: ") + exception.what());
        } catch (...) {
            reportFailure(__FILE__, __LINE__, "uncaught unknown exception");
        }

        if (suiteFailures != 0) {
            ++failedSuites;
            std::printf("[ FAIL ] %s (%d failed checks / %d checks)\n",
                        testCase.name, suiteFailures, suiteChecks);
        } else {
            std::printf("[ PASS ] %s (%d checks)\n", testCase.name, suiteChecks);
        }
    }

    std::printf("\n================================================================\n");
    std::printf("%zu test suites, %d failed suites, %d checks, %d failed checks\n",
                registry().size(), failedSuites, totalChecks, totalFailures);
    return failedSuites == 0 && totalFailures == 0 ? 0 : 1;
}
