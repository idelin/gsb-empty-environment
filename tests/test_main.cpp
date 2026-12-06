#include <cstdio>

#include "amf3/amf3.hpp"
#include "test_framework.hpp"

int main() {
    using namespace amf3_test;

    std::size_t passed = 0;
    std::size_t failed = 0;

    for (const TestCase& test : registry()) {
        try {
            test.run();
            std::printf("[PASS] %s\n", test.name.c_str());
            ++passed;
        } catch (const AssertionFailure& failure) {
            std::printf("[FAIL] %s\n       %s\n", test.name.c_str(), failure.what());
            ++failed;
        } catch (const amf3::Amf3Error& error) {
            std::printf("[FAIL] %s\n       unexpected Amf3Error [%s] offset=%zu: %s\n",
                        test.name.c_str(), amf3::errorCodeName(error.code()), error.offset(),
                        error.what());
            ++failed;
        } catch (const std::exception& exception) {
            std::printf("[FAIL] %s\n       unexpected std::exception: %s\n",
                        test.name.c_str(), exception.what());
            ++failed;
        }
    }

    std::printf("\nAMF3 secure suite: %zu passed, %zu failed, %zu total\n", passed, failed,
                passed + failed);
    return failed == 0 ? 0 : 1;
}
