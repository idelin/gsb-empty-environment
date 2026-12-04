#include <exception>
#include <cstdio>

#include "test_framework.hpp"

int main() {
    auto& cases = rpc_test::test_cases();
    std::printf("gsb_rpc_audit unit tests: %zu registered case(s)\n", cases.size());

    int ran = 0;
    for (const auto& test_case : cases) {
        std::printf("[ RUN  ] %s\n", test_case.name.c_str());
        try {
            test_case.fn();
        } catch (const std::exception& ex) {
            rpc_test::report_failure("<test>", 0,
                                     std::string("uncaught std::exception: ") + ex.what());
        } catch (...) {
            rpc_test::report_failure("<test>", 0, "uncaught unknown exception");
        }
        ++ran;
        std::printf("[ DONE ] %s\n", test_case.name.c_str());
    }

    std::printf("\n%d assertion check(s), %d failure(s) across %d test(s)\n",
                rpc_test::check_count(), rpc_test::failure_count(), ran);
    return rpc_test::failure_count() == 0 ? 0 : 1;
}
