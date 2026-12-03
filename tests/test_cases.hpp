#pragma once

namespace scep_test {

void test_sha256_and_der_primitives();
void test_pki_message_parsing_and_strictness();
void test_challenge_password_single_use();
void test_pending_poll_flow();
void test_transaction_id_binding();
void test_dual_nonce_replay();
void test_renewal_happy_path();
void test_renewal_san_tamper();
void test_renewal_security_negatives();

}  // namespace scep_test
