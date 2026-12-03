// Test runner: executes every scepauth unit test group and returns nonzero
// when any assertion group failed (consumed by CTest).

#include "test_framework.hpp"

#include "test_cases.hpp"

int main() {
  using namespace scep_test;
  std::printf("scepauth unit tests (C++17, zero third-party deps)\n");

  SCEP_RUN(test_sha256_and_der_primitives);
  SCEP_RUN(test_pki_message_parsing_and_strictness);
  SCEP_RUN(test_challenge_password_single_use);
  SCEP_RUN(test_pending_poll_flow);
  SCEP_RUN(test_transaction_id_binding);
  SCEP_RUN(test_dual_nonce_replay);
  SCEP_RUN(test_renewal_happy_path);
  SCEP_RUN(test_renewal_san_tamper);
  SCEP_RUN(test_renewal_security_negatives);

  std::printf("\n==== %d assertions, %d failed test groups ====\n",
              totalChecks(), totalFailures());
  return totalFailures() == 0 ? 0 : 1;
}
