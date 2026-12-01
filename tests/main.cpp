#include "test_helpers.hpp"
#include "test_suites.hpp"

int main() {
    zns_test::runCrc32cTests();
    zns_test::runStateMachineTests();
    zns_test::runContentionTests();
    zns_test::runEvictionPolicyTests();
    zns_test::runResetReclaimTests();
    zns_test::runTornWriteRecoveryTests();
    zns_test::runRandomEquivalenceTests();

    std::cout << "zns tests: " << zns_test::checkCount() << " checks, "
              << zns_test::failureCount() << " failures\n";
    return zns_test::failureCount() == 0 ? 0 : 1;
}
