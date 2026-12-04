#include <cstdio>

int run_crypto_tests();
int run_network_transport_tests();
int run_monitor_scenarios_tests();

int main() {
    int result = 0;
    result |= run_crypto_tests();
    result |= run_network_transport_tests();
    result |= run_monitor_scenarios_tests();

    if (result == 0) {
        std::printf("All GSB Mesh tests passed.\n");
    } else {
        std::fprintf(stderr, "GSB Mesh tests failed with %d suite error(s).\n",
                     result);
    }
    return result == 0 ? 0 : 1;
}
