#include "test_support.hpp"

#include <iostream>

void run_crypto_varint_tests();
void run_parser_tests();
void run_security_tests();

int main() {
    run_crypto_varint_tests();
    run_parser_tests();
    run_security_tests();

    const int failures = test_support::failures;
    if (failures != 0) {
        std::cerr << failures << " check(s) failed\n";
        return 1;
    }
    std::cout << "all QUIC gateway tests passed\n";
    return 0;
}
