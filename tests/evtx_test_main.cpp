#include <cstdio>

#include "evtx_test_framework.h"

int main() {
    int passed = 0;
    for (const auto& testCase : evtxtest::registry().cases()) {
        std::printf("[ RUN      ] %s\n", testCase.name);
        try {
            testCase.fn();
        } catch (const evtxtest::CheckFailure& failure) {
            std::printf("[  FAILED  ] %s: %s\n", testCase.name,
                        failure.message.c_str());
            ++evtxtest::registry().failures;
            continue;
        } catch (const std::exception& exception) {
            std::printf("[  FAILED  ] %s: unexpected exception %s\n",
                        testCase.name, exception.what());
            ++evtxtest::registry().failures;
            continue;
        }
        std::printf("[       OK ] %s\n", testCase.name);
        ++passed;
    }

    const int total = static_cast<int>(evtxtest::registry().cases().size());
    std::printf("\n%d/%d tests passed, %d failures\n", passed, total,
                evtxtest::registry().failures);
    return evtxtest::registry().failures == 0 ? 0 : 1;
}
