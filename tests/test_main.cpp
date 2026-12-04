#include <cstdio>
#include "test_framework.hpp"

int main() {
    auto& reg = wapi_test::TestRegistry::instance();
    int run = 0;
    for (const auto& tc : reg.cases()) {
        reg.current = tc.name;
        const int before = reg.failures;
        std::printf("[ RUN  ] %s\n", tc.name);
        tc.fn();
        ++run;
        if (reg.failures == before)
            std::printf("[ PASS ] %s\n", tc.name);
        else
            std::printf("[ FAIL ] %s\n", tc.name);
    }
    std::printf("\n%d test(s), %d failure(s)\n", run, reg.failures);
    return reg.failures == 0 ? 0 : 1;
}
