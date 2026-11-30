#include "tests.hpp"
#include "test_harness.hpp"

#include <exception>
#include <iostream>

int main() {
    try {
        test::run_codec_tests();
        test::run_cmd_sn_tests();
        test::run_write_tests();
        test::run_read_tests();
        test::run_session_tests();
    } catch (const std::exception& error) {
        std::cerr << "unexpected exception: " << error.what() << '\n';
        return 1;
    }

    std::cout << test::checks << " checks, " << test::failures << " failures\n";
    return test::failures == 0 ? 0 : 1;
}
