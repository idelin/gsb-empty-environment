#include "dukpt_aes/auth.hpp"
#include "dukpt_aes/aes.hpp"
#include "dukpt_aes/cmac.hpp"
#include "dukpt_aes/dukpt.hpp"

#include <iostream>
#include <string>
#include <vector>

namespace {

int g_check_count = 0;
int g_failure_count = 0;

#define CHECK(condition)                                                                         \
  do {                                                                                           \
    ++g_check_count;                                                                             \
    if (!(condition)) {                                                                          \
      ++g_failure_count;                                                                         \
      std::cerr << "CHECK failed at " << __FILE__ << ':' << __LINE__ << ": " #condition << '\n';  \
    }                                                                                            \
  } while (0)

void check_hex(const dukpt::Bytes& actual, const std::string& expected,
               const char* label, int line) {
  ++g_check_count;
  const std::string actual_hex = dukpt::hex_encode(actual, false);
  if (actual_hex != expected) {
    ++g_failure_count;
    std::cerr << "HEX check failed at line " << line << " for " << label << '\n'
              << "  expected: " << expected << '\n'
              << "  actual:   " << actual_hex << '\n';
  }
}

#define CHECK_HEX(actual, expected) check_hex((actual), (expected), #actual, __LINE__)

template <typename Function>
bool throws_error_code(Function&& function, dukpt::ErrorCode expected) {
  try {
    function();
  } catch (const dukpt::DukptError& error) {
    return error.code() == expected;
  } catch (...) {
    return false;
  }
  return false;
}

dukpt::Bytes bytes_from_hex(const std::string& hex) { return dukpt::hex_decode(hex); }

dukpt::Bytes ascii_bytes(const std::string& value) {
  return dukpt::Bytes(value.begin(), value.end());
}

void test_hex_and_ksn() {
  const dukpt::Bytes value = bytes_from_hex("00112233aabbccdd");
  CHECK(dukpt::hex_encode(value, true) == "00112233AABBCCDD");
  CHECK(dukpt::hex_decode(dukpt::hex_encode(value, false)) == value);
  CHECK(throws_error_code([] { dukpt::hex_decode("abc"); }, dukpt::ErrorCode::InvalidHex));
  CHECK(throws_error_code([] { dukpt::hex_decode("gg"); }, dukpt::ErrorCode::InvalidHex));

  const dukpt::Ksn ksn = dukpt::Ksn::parse_hex("010203041020304000000001");
  CHECK(ksn.bdk_id == 0x01020304U);
  CHECK(ksn.derivation_id == 0x10203040U);
  CHECK(ksn.counter == 1U);
  CHECK(ksn.to_hex() == "010203041020304000000001");
  CHECK_HEX(ksn.encode(), "010203041020304000000001");

  CHECK(throws_error_code(
      [] { dukpt::Ksn::parse_hex("0102030410203040000000"); },
      dukpt::ErrorCode::InvalidKsnLength));
  CHECK(dukpt::hamming_weight(0x0000FFFFU) == 16U);
  CHECK(dukpt::hamming_weight(0x0001FFFFU) == 17U);
}

void test_aes_known_vectors() {
  {
    dukpt::Aes cipher(bytes_from_hex("000102030405060708090a0b0c0d0e0f"));
    const dukpt::Bytes plain = bytes_from_hex("00112233445566778899aabbccddeeff");
    dukpt::Bytes ciphertext(16);
    cipher.encrypt_block(plain.data(), ciphertext.data());
    CHECK_HEX(ciphertext, "69c4e0d86a7b0430d8cdb78070b4c55a");

    dukpt::Bytes recovered(16);
    cipher.decrypt_block(ciphertext.data(), recovered.data());
    CHECK_HEX(recovered, "00112233445566778899aabbccddeeff");
  }

  {
    dukpt::Aes cipher(bytes_from_hex("000102030405060708090a0b0c0d0e0f1011121314151617"));
    const dukpt::Bytes plain = bytes_from_hex("00112233445566778899aabbccddeeff");
    dukpt::Bytes ciphertext(16);
    cipher.encrypt_block(plain.data(), ciphertext.data());
    CHECK_HEX(ciphertext, "dda97ca4864cdfe06eaf70a0ec0d7191");
  }

  {
    dukpt::Aes cipher(
        bytes_from_hex("000102030405060708090a0b0c0d0e0f101112131415161718191a1b1c1d1e1f"));
    const dukpt::Bytes plain = bytes_from_hex("00112233445566778899aabbccddeeff");
    dukpt::Bytes ciphertext(16);
    cipher.encrypt_block(plain.data(), ciphertext.data());
    CHECK_HEX(ciphertext, "8ea2b7ca516745bfeafc49904b496089");

    dukpt::Bytes recovered(16);
    cipher.decrypt_block(ciphertext.data(), recovered.data());
    CHECK_HEX(recovered, "00112233445566778899aabbccddeeff");
  }

  const dukpt::Bytes key = bytes_from_hex("000102030405060708090a0b0c0d0e0f");
  const dukpt::Bytes iv = bytes_from_hex("00112233445566778899aabbccddeeff");
  const dukpt::Bytes plaintext = ascii_bytes("AES-CBC round trip through PKCS#7");
  const dukpt::Bytes ciphertext = dukpt::aes_cbc_encrypt(key, iv, plaintext);
  const dukpt::Bytes recovered = dukpt::aes_cbc_decrypt(key, iv, ciphertext);
  CHECK(recovered == plaintext);
  CHECK(ciphertext.size() == ((plaintext.size() / 16) + 1) * 16);

  CHECK(throws_error_code(
      [&] { dukpt::aes_cbc_encrypt(key, dukpt::Bytes(15), plaintext); },
      dukpt::ErrorCode::InvalidArgument));
}

void test_cmac_rfc4493_vectors() {
  const dukpt::Bytes key = bytes_from_hex("2b7e151628aed2a6abf7158809cf4f3c");

  CHECK_HEX(dukpt::aes_cmac(key, dukpt::Bytes{}),
            "bb1d6929e95937287fa37d129b756746");

  const dukpt::Bytes block16 = bytes_from_hex("6bc1bee22e409f96e93d7e117393172a");
  CHECK_HEX(dukpt::aes_cmac(key, block16), "070a16b46b4d4144f79bdd9dd04a287c");

  const dukpt::Bytes message40 = bytes_from_hex(
      "6bc1bee22e409f96e93d7e117393172a"
      "ae2d8a571e03ac9c9eb76fac45af8e51"
      "30c81c46a35ce411");
  const dukpt::Bytes tag40 = dukpt::aes_cmac(key, message40);
  CHECK_HEX(tag40, "dfa66747de9ae63030ca32611497c827");
  CHECK(dukpt::aes_cmac_verify(key, message40, tag40));

  const dukpt::Bytes truncated = dukpt::aes_cmac(key, message40, 8);
  CHECK_HEX(truncated, "dfa66747de9ae630");
  CHECK(dukpt::aes_cmac_verify(key, message40, truncated));

  dukpt::Bytes bad_tag = tag40;
  bad_tag[0] ^= 0x01;
  CHECK(!dukpt::aes_cmac_verify(key, message40, bad_tag));
  CHECK(!dukpt::aes_cmac_verify(key, message40, dukpt::Bytes{}));
}

void test_single_layer_aes128_vectors() {
  const dukpt::Bytes bdk = bytes_from_hex("000102030405060708090a0b0c0d0e0f");
  const dukpt::Ksn ksn = dukpt::Ksn::parse_hex("010203041020304000000001");
  const dukpt::DukptAes dukpt(bdk);

  CHECK_HEX(dukpt::build_derivation_data(dukpt::KeyUsage::KeyDerivationInitial,
                                         dukpt::AesKeySize::Bits128, ksn, 0),
            "01018001000200800102030410203040");
  CHECK_HEX(dukpt::build_derivation_data(dukpt::KeyUsage::KeyDerivation,
                                         dukpt::AesKeySize::Bits128, ksn, 1),
            "01018000000200801020304000000001");
  CHECK_HEX(dukpt::build_derivation_data(dukpt::KeyUsage::MacGeneration,
                                         dukpt::AesKeySize::Bits128, ksn, 1),
            "01012000000200801020304000000001");

  CHECK_HEX(dukpt.derive_initial_key(ksn), "46480e65a0e0c9dba7932dc7122cda84");

  const dukpt::TreeTrace trace = dukpt.derive_tree_trace(ksn);
  CHECK(trace.steps.size() == 1U);
  CHECK(trace.steps[0].mask == 0x00000001U);
  CHECK(trace.steps[0].accumulated_counter == 0x00000001U);
  CHECK_HEX(trace.initial_key, "46480e65a0e0c9dba7932dc7122cda84");
  CHECK_HEX(trace.steps[0].intermediate_key,
            "32606610ed2bf6e09d71c76d36c804ab");
  CHECK_HEX(dukpt.derive_current_derivation_key(ksn),
             "32606610ed2bf6e09d71c76d36c804ab");

  CHECK_HEX(dukpt.derive_working_key(ksn, dukpt::KeyUsage::PinEncryption).material,
             "b5138439c5dd8e6f98d2665ec66b2a7e");
  CHECK_HEX(dukpt.derive_working_key(ksn, dukpt::KeyUsage::MacGeneration).material,
             "d4c6075b924b94ac507492d319ba6380");
  CHECK_HEX(dukpt.derive_working_key(ksn, dukpt::KeyUsage::MacVerification).material,
             "97b337dd5100e60f2ea963e5378b77dd");
  CHECK_HEX(dukpt.derive_working_key(ksn, dukpt::KeyUsage::DataEncryption).material,
             "89d63f1cca1bbd7532748137f8a65f1f");
  CHECK_HEX(dukpt.derive_working_key(ksn, dukpt::KeyUsage::DataDecryption).material,
             "248831e785db8127d5fc7263070d23c4");

  const dukpt::DerivedKey request_key =
      dukpt.derive_working_key(ksn, dukpt::KeyUsage::MacGeneration);
  CHECK(request_key.algorithm == dukpt::AlgorithmIndicator::Aes128);
  CHECK(request_key.key_length_bits == 128U);

  const dukpt::Bytes pin_key =
      dukpt.derive_working_key(ksn, dukpt::KeyUsage::PinEncryption).material;
  const dukpt::Bytes request_mac_key =
      dukpt.derive_working_key(ksn, dukpt::KeyUsage::MacGeneration).material;
  const dukpt::Bytes response_mac_key =
      dukpt.derive_working_key(ksn, dukpt::KeyUsage::MacVerification).material;
  const dukpt::Bytes request_data_key =
      dukpt.derive_working_key(ksn, dukpt::KeyUsage::DataEncryption).material;
  const dukpt::Bytes response_data_key =
      dukpt.derive_working_key(ksn, dukpt::KeyUsage::DataDecryption).material;
  CHECK(pin_key != request_mac_key);
  CHECK(request_mac_key != response_mac_key);
  CHECK(request_data_key != response_data_key);
  CHECK(request_mac_key != request_data_key);
  CHECK(response_mac_key != response_data_key);
}

void test_multi_layer_tree_and_counter_limits() {
  const dukpt::Bytes bdk = bytes_from_hex("000102030405060708090a0b0c0d0e0f");
  const dukpt::DukptAes dukpt(bdk);

  const dukpt::Ksn two_bit = dukpt::Ksn::parse_hex("01020304102030400000000a");
  const dukpt::TreeTrace trace = dukpt.derive_tree_trace(two_bit);
  CHECK(trace.steps.size() == 2U);
  CHECK(trace.steps[0].mask == 0x00000008U);
  CHECK(trace.steps[0].accumulated_counter == 0x00000008U);
  CHECK_HEX(trace.steps[0].intermediate_key,
            "e1f2d19039dbe2e673769c35bf035915");
  CHECK(trace.steps[1].mask == 0x00000002U);
  CHECK(trace.steps[1].accumulated_counter == 0x0000000aU);
  CHECK_HEX(trace.steps[1].intermediate_key,
            "6b240e22fe48eb64734083195463bcfa");

  CHECK_HEX(dukpt.derive_working_key(two_bit, dukpt::KeyUsage::MacGeneration).material,
             "5cbad6f562f282b45c71ab06bdeccc66");
  CHECK_HEX(dukpt.derive_working_key(two_bit, dukpt::KeyUsage::MacVerification).material,
             "4953b44b6904a31295778f6998cb5392");
  CHECK_HEX(dukpt.derive_working_key(two_bit, dukpt::KeyUsage::DataEncryption).material,
             "4e61ae7b26ff630a82fcd040ad1dcd6a");
  CHECK_HEX(dukpt.derive_working_key(two_bit, dukpt::KeyUsage::DataDecryption).material,
             "d460a1166af4059185a2fa08b6a4b871");

  const dukpt::Ksn sixteen_bits = dukpt::Ksn::parse_hex("01020304102030400000ffff");
  const dukpt::TreeTrace full_low_tree = dukpt.derive_tree_trace(sixteen_bits);
  CHECK(full_low_tree.steps.size() == 16U);
  CHECK(full_low_tree.steps[0].mask == 0x00008000U);
  CHECK(full_low_tree.steps[0].accumulated_counter == 0x00008000U);
  CHECK(full_low_tree.steps[15].mask == 0x00000001U);
  CHECK(full_low_tree.steps[15].accumulated_counter == 0x0000FFFFU);

  const dukpt::Ksn zero_counter = dukpt::Ksn::parse_hex("010203041020304000000000");
  CHECK(throws_error_code(
      [&] { dukpt.derive_tree_trace(zero_counter); },
      dukpt::ErrorCode::CounterZero));

  const dukpt::Ksn seventeen_bits = dukpt::Ksn::parse_hex("01020304102030400001ffff");
  CHECK(throws_error_code(
      [&] { dukpt.derive_tree_trace(seventeen_bits); },
      dukpt::ErrorCode::CounterHammingLimit));

  const dukpt::Ksn all_bits = dukpt::Ksn::parse_hex("0102030410203040ffffffff");
  CHECK(throws_error_code(
      [&] { dukpt.derive_tree_trace(all_bits); },
      dukpt::ErrorCode::CounterHammingLimit));
}

void test_aes256_derivation() {
  const dukpt::Bytes bdk = bytes_from_hex(
      "000102030405060708090a0b0c0d0e0f101112131415161718191a1b1c1d1e1f");
  const dukpt::Ksn ksn = dukpt::Ksn::parse_hex("010203041020304000000001");
  const dukpt::DukptAes dukpt(bdk);

  CHECK(dukpt.bdk_key_size() == dukpt::AesKeySize::Bits256);
  CHECK_HEX(dukpt.derive_initial_key(ksn),
            "e946b1c456cb8ee5553e50bb45af1fa681f3823ee95f02920eff0318c7b10bd5");
  CHECK_HEX(dukpt.derive_current_derivation_key(ksn),
            "460510d942c91317c49793468983071da20cd6be0230c2d6db2edce2d77747cb");
  CHECK_HEX(dukpt.derive_working_key(ksn, dukpt::KeyUsage::PinEncryption).material,
            "355180fd7770371dcfb84f17fb79ac7b58f40bc6bff028f218ccc77d98a58464");
  CHECK_HEX(dukpt.derive_working_key(ksn, dukpt::KeyUsage::MacGeneration).material,
            "b50ce9aaf9c3af3da096ec136cc1b2b374e1acdf70a840464e3557afeecdbb8a");
  CHECK_HEX(dukpt.derive_working_key(ksn, dukpt::KeyUsage::MacVerification).material,
            "26787bd6339786f178b85eb595fed7ae327daa9595ef05d2666c14bda00d330e");

  const dukpt::TypedKey request_key =
      dukpt::derive_typed_key(dukpt, ksn, dukpt::KeyPurpose::RequestMac);
  CHECK(request_key.material.size() == 32U);
  CHECK(request_key.algorithm == dukpt::AesKeySize::Bits256);

  const dukpt::Bytes message = ascii_bytes("AES-256 DUKPT bidirectional authentication");
  const dukpt::Bytes mac = dukpt::generate_mac(request_key, dukpt::KeyPurpose::RequestMac,
                                               message);
  CHECK(mac.size() == 16U);
  CHECK(dukpt::verify_mac(request_key, dukpt::KeyPurpose::RequestMac, message, mac));
}

void test_counter_tracker_namespaces_and_replay() {
  dukpt::CounterIncrementer incrementer(std::numeric_limits<std::uint32_t>::max() - 1U);
  CHECK(incrementer.next() == std::numeric_limits<std::uint32_t>::max());
  CHECK(incrementer.exhausted());
  CHECK(throws_error_code([&] { incrementer.next(); }, dukpt::ErrorCode::CounterExhausted));

  dukpt::CounterTracker tracker;
  const dukpt::Ksn first = dukpt::Ksn::parse_hex("010203041020304000000001");
  const dukpt::Ksn second = dukpt::Ksn::parse_hex("010203041020304000000002");
  const dukpt::Ksn same_counter_other_derivation =
      dukpt::Ksn::parse_hex("010203041020304100000001");
  const dukpt::Ksn same_counter_other_bdk =
      dukpt::Ksn::parse_hex("010203051020304000000001");
  const dukpt::Ksn lower = dukpt::Ksn::parse_hex("010203041020304000000001");

  tracker.commit(first);
  CHECK(tracker.last_counter(0x01020304U, 0x10203040U) == std::optional<std::uint32_t>{1});
  CHECK(throws_error_code([&] { tracker.commit(first); }, dukpt::ErrorCode::CounterReplay));
  CHECK(throws_error_code([&] { tracker.check(lower); }, dukpt::ErrorCode::CounterReplay));

  tracker.commit(second);
  CHECK(throws_error_code([&] { tracker.commit(first); },
                          dukpt::ErrorCode::CounterOutOfOrder));

  tracker.commit(same_counter_other_derivation);
  tracker.commit(same_counter_other_bdk);
  CHECK(tracker.last_counter(0x01020304U, 0x10203041U) == std::optional<std::uint32_t>{1});
  CHECK(tracker.last_counter(0x01020305U, 0x10203040U) == std::optional<std::uint32_t>{1});
  CHECK(tracker.last_counter(0x99999999U, 0x88888888U) == std::nullopt);

  const dukpt::Ksn zero = dukpt::Ksn::parse_hex("010203041020304000000000");
  CHECK(throws_error_code([&] { tracker.commit(zero); }, dukpt::ErrorCode::CounterZero));
}

void test_bidirectional_protocol_known_vectors() {
  const dukpt::Bytes bdk = bytes_from_hex("000102030405060708090a0b0c0d0e0f");
  const dukpt::Ksn ksn = dukpt::Ksn::parse_hex("010203041020304000000001");
  const dukpt::Bytes request_payload = bytes_from_hex(
      "504f535f524551554553545f434f554e5445525f3030303030303031");
  const dukpt::Bytes response_payload = bytes_from_hex(
      "484f53545f524553504f4e53455f4f4b5f434f554e5445525f3030303030303031");
  const dukpt::Bytes iv = bytes_from_hex("00112233445566778899aabbccddeeff");

  dukpt::PosTerminal terminal(bdk);
  dukpt::AcquiringHost host(bdk);

  const dukpt::Bytes request_mac = terminal.sign_request(ksn, request_payload);
  CHECK_HEX(request_mac, "852f88d0aa6a0992a122ac76869de283");

  dukpt::SignedRequest request{ksn, request_payload, request_mac};
  const dukpt::SignedResponse response = host.process_request(request, response_payload);
  CHECK_HEX(response.mac, "02a3904daccb9a5b9d7b0dcab650951b");
  CHECK(response.payload == response_payload);
  CHECK(terminal.verify_response(ksn, response.payload, response.mac));

  CHECK(throws_error_code(
      [&] { host.process_request(request, response_payload); },
      dukpt::ErrorCode::CounterReplay));

  const dukpt::Bytes persisted_counters = host.counters().serialize();
  dukpt::AcquiringHost restarted_host(bdk);
  restarted_host.counters().deserialize(persisted_counters);
  CHECK(throws_error_code(
      [&] { restarted_host.process_request(request, response_payload); },
      dukpt::ErrorCode::CounterReplay));

  const dukpt::Ksn second_ksn = dukpt::Ksn::parse_hex("010203041020304000000002");
  const dukpt::Bytes small_payload = ascii_bytes("abc");
  const dukpt::Bytes valid_mac_for_small = terminal.sign_request(second_ksn, small_payload);

  dukpt::SignedRequest tampered{second_ksn, small_payload, valid_mac_for_small};
  tampered.payload[0] ^= 0xFF;
  CHECK(throws_error_code(
      [&] { host.process_request(tampered, response_payload); },
      dukpt::ErrorCode::MacVerificationFailed));

  dukpt::SignedRequest correct_second{second_ksn, small_payload, valid_mac_for_small};
  const dukpt::SignedResponse second_response =
      host.process_request(correct_second, response_payload);
  CHECK(terminal.verify_response(second_ksn, second_response.payload, second_response.mac));
  CHECK(throws_error_code(
      [&] { host.process_request(correct_second, response_payload); },
      dukpt::ErrorCode::CounterReplay));

  const dukpt::TypedKey request_mac_key = terminal.request_mac_key(ksn);
  const dukpt::TypedKey response_mac_key = terminal.response_mac_key(ksn);
  const dukpt::TypedKey pin_key = terminal.pin_key(ksn);
  const dukpt::TypedKey request_data_key = terminal.request_data_key(ksn);
  const dukpt::TypedKey response_data_key = terminal.response_data_key(ksn);

  CHECK(throws_error_code(
      [&] { dukpt::verify_mac(request_data_key, dukpt::KeyPurpose::RequestMac,
                              request_payload, request_mac); },
      dukpt::ErrorCode::KeyPurposeMismatch));
  CHECK(throws_error_code(
      [&] { dukpt::generate_mac(pin_key, dukpt::KeyPurpose::RequestMac, request_payload); },
      dukpt::ErrorCode::KeyPurposeMismatch));
  CHECK(throws_error_code(
      [&] { dukpt::encrypt_data(request_mac_key, dukpt::KeyPurpose::RequestData, iv,
                                request_payload); },
      dukpt::ErrorCode::KeyPurposeMismatch));
  CHECK(!dukpt::verify_mac(response_mac_key, dukpt::KeyPurpose::ResponseMac,
                          response_payload, request_mac));

  const dukpt::Bytes request_ciphertext =
      terminal.encrypt_request_data(ksn, iv, request_payload);
  CHECK_HEX(request_ciphertext,
            "48560e9ca3bbe0aa0389f375155e0a193022c0ac025a760f91ec14da1a46a572");
  const dukpt::Bytes decrypted_request = dukpt::decrypt_data(
      request_data_key, dukpt::KeyPurpose::RequestData, iv, request_ciphertext);
  CHECK(decrypted_request == request_payload);

  const dukpt::Bytes response_ciphertext = dukpt::encrypt_data(
      response_data_key, dukpt::KeyPurpose::ResponseData, iv, response_payload);
  CHECK_HEX(response_ciphertext,
            "30c83fe6bc4531aa9ab4fad3da0f4a417cf7f8485c870cd7442b07e76ed57b8d70"
            "617c0a291852ab324f5dc85277d853");
  const dukpt::Bytes decrypted_response =
      terminal.decrypt_response_data(ksn, iv, response_ciphertext);
  CHECK(decrypted_response == response_payload);

  const dukpt::Bytes expected_response_ciphertext = bytes_from_hex(
      "30c83fe6bc4531aa9ab4fad3da0f4a417cf7f8485c870cd7442b07e76ed57b8d70"
      "617c0a291852ab324f5dc85277d853");
  CHECK(throws_error_code(
      [&] {
        dukpt::decrypt_data(request_data_key, dukpt::KeyPurpose::ResponseData, iv,
                            expected_response_ciphertext);
      },
      dukpt::ErrorCode::KeyPurposeMismatch));
}

void test_host_rejects_bad_mac_without_state_commit() {
  const dukpt::Bytes bdk = bytes_from_hex("f2f2f2f2f2f2f2f2f2f2f2f2f2f2f2f2");
  dukpt::AcquiringHost host(bdk);
  const dukpt::Ksn ksn = dukpt::Ksn::parse_hex("ffffffff1234567800000001");
  const dukpt::Bytes message = ascii_bytes("payment authorization");
  const dukpt::TypedKey request_key = host.key_for(ksn, dukpt::KeyPurpose::RequestMac);
  const dukpt::Bytes mac = dukpt::generate_mac(request_key, dukpt::KeyPurpose::RequestMac,
                                               message);

  dukpt::SignedRequest request{ksn, message, mac};
  CHECK(host.verify_request_mac(request));
  CHECK(!host.counters().last_counter(0xffffffffU, 0x12345678U).has_value());

  request.mac[0] ^= 0x01;
  CHECK(!host.verify_request_mac(request));
  CHECK(throws_error_code(
      [&] { host.process_request(request, message); },
      dukpt::ErrorCode::MacVerificationFailed));
  CHECK(!host.counters().last_counter(0xffffffffU, 0x12345678U).has_value());
}

}  // namespace

int main() {
  test_hex_and_ksn();
  test_aes_known_vectors();
  test_cmac_rfc4493_vectors();
  test_single_layer_aes128_vectors();
  test_multi_layer_tree_and_counter_limits();
  test_aes256_derivation();
  test_counter_tracker_namespaces_and_replay();
  test_bidirectional_protocol_known_vectors();
  test_host_rejects_bad_mac_without_state_commit();

  std::cout << "DUKPT-AES tests: " << g_check_count << " checks, " << g_failure_count
            << " failures\n";
  return g_failure_count == 0 ? 0 : 1;
}
