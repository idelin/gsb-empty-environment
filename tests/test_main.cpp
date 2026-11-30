#include <cstdio>

#include "test_framework.hpp"

int main() {
    auto& registry = rdma_sim::test::Registry::instance();
    int ran = 0;
    for (const auto& tc : registry.cases) {
        int before = registry.failures;
        std::printf("[ RUN      ] %s\n", tc.first.c_str());
        tc.second();
        ++ran;
        if (registry.failures == before) {
            std::printf("[       OK ] %s\n", tc.first.c_str());
        } else {
            std::printf("[  FAILED  ] %s\n", tc.first.c_str());
        }
    }
    std::printf("Ran %d test cases, %d failure(s)\n", ran,
                registry.failures);
    return registry.failures == 0 ? 0 : 1;
}
