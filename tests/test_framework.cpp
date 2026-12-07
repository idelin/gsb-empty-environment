#include "test_framework.hpp"

#include <typeinfo>
#include <utility>

namespace bissca_test {

std::vector<TestCase>& registry() {
    static std::vector<TestCase> cases;
    return cases;
}

void registerCase(const char* name, std::function<void()> fn) {
    registry().push_back(TestCase{name, std::move(fn)});
}

int runAll() {
    int passed = 0;
    int failed = 0;
    for (const TestCase& tc : registry()) {
        std::printf("[ RUN  ] %s\n", tc.name.c_str());
        try {
            tc.fn();
            std::printf("[  OK  ] %s\n", tc.name.c_str());
            ++passed;
        } catch (const TestFailure& ex) {
            std::printf("[ FAIL ] %s\n        %s\n", tc.name.c_str(), ex.what());
            ++failed;
        } catch (const bissca::BissCaError& ex) {
            std::printf("[ FAIL ] %s\n        uncaught BissCaError %s: %s\n", tc.name.c_str(),
                        bissca::errorCodeName(ex.code()), ex.what());
            ++failed;
        } catch (const std::exception& ex) {
            std::printf("[ FAIL ] %s\n        uncaught %s: %s\n", tc.name.c_str(),
                        typeid(ex).name(), ex.what());
            ++failed;
        }
    }
    std::printf("\n==== %d tests passed, %d failed ====\n", passed, failed);
    return failed == 0 ? 0 : 1;
}

} // namespace bissca_test
