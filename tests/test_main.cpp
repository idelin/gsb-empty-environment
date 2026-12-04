#include "pana_test.hpp"

#include <cstring>
#include <typeinfo>

int main(int argc, char** argv) {
    const char* filter = argc > 1 ? argv[1] : nullptr;
    int total = 0;
    int failed = 0;

    for (const auto& test : panatest::registry()) {
        if (filter != nullptr && std::strstr(test.name.c_str(), filter) == nullptr) {
            continue;
        }
        ++total;
        std::printf("[ RUN  ] %s\n", test.name.c_str());
        try {
            test.fn();
            std::printf("[  OK  ] %s\n", test.name.c_str());
        } catch (const panatest::AssertionFailure& e) {
            ++failed;
            std::printf("[ FAIL ] %s\n         %s\n", test.name.c_str(), e.what());
        } catch (const std::exception& e) {
            ++failed;
            std::printf("[ FAIL ] %s (uncaught %s: %s)\n", test.name.c_str(),
                        typeid(e).name(), e.what());
        }
    }

    std::printf("\nPANA unit tests: %d run, %d passed, %d failed\n", total,
                total - failed, failed);
    return failed == 0 ? 0 : 1;
}
