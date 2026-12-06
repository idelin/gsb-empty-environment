#include <array>
#include <cstddef>
#include <cstdint>
#include <iostream>
#include <string>
#include <vector>

#include "ciplus/apdu.h"
#include "ciplus/channel.h"
#include "ciplus/crypto.h"
#include "ciplus/error.h"
#include "ciplus/sac.h"

namespace {

int failures = 0;

void check_true(bool condition, const char* expression, int line) {
  if (!condition) {
    ++failures;
    std::cout << "FAIL line " << line << ": " << expression << '\n';
  }
}

void check_status(ciplus::Status status, ciplus::Error expected,
                  const char* expression, int line) {
  if (status.code != expected) {
    ++failures;
    std::cout << "FAIL line " << line << ": " << expression << " returned "
              << ciplus::error_name(status.code) << ", expected "
              << ciplus::error_name(expected) << '\n';
  }
}

void check_bytes(const std::vector<std::uint8_t>& actual,
                 const std::vector<std::uint8_t>& expected,
                 const char* expression, int line) {
  if (actual != expected) {
    ++failures;
    std::cout << "FAIL line " << line << ": " << expression
              << " byte mismatch\n";
  }
}

void check_block(const ciplus::crypto::Block& actual,
                 const ciplus::crypto::Block& expected,
                 const char* expression, int line) {
  if (actual != expected) {
    ++failures;
    std::cout << "FAIL line " << line << ": " << expression
              << " block mismatch\n";
  }
}

void check_digest(const ciplus::crypto::Digest256& actual,
                  const ciplus::crypto::Digest256& expected,
                  const char* expression, int line) {
  if (actual != expected) {
    ++failures;
    std::cout << "FAIL line " << line << ": " << expression
              << " digest mismatch\n";
  }
}

void check_apdu(const ciplus::apdu::Apdu& actual,
                const ciplus::apdu::Apdu& expected, const char* expression,
                int line) {
  if (actual.tag != expected.tag ||
      actual.datatypes.size() != expected.datatypes.size()) {
    ++failures;
    std::cout << "FAIL line " << line << ": " << expression
              << " APDU shape mismatch\n";
    return;
  }
  for (std::size_t index = 0; index < actual.datatypes.size(); ++index) {
    if (actual.datatypes[index].id != expected.datatypes[index].id ||
        actual.datatypes[index].value != expected.datatypes[index].value) {
      ++failures;
      std::cout << "FAIL line " << line << ": " << expression
                << " APDU datatype mismatch\n";
      return;
    }
  }
}

#define CHECK_TRUE(expression) \
  check_true((expression), #expression, __LINE__)
#define CHECK_STATUS(expression, expected) \
  check_status((expression), (expected), #expression, __LINE__)
#define CHECK_BYTES(actual, expected) \
  check_bytes((actual), (expected), #actual, __LINE__)
#define CHECK_BLOCK(actual, expected) \
  check_block((actual), (expected), #actual, __LINE__)
#define CHECK_DIGEST(actual, expected) \
  check_digest((actual), (expected), #actual, __LINE__)
#define CHECK_APDU(actual, expected) \
  check_apdu((actual), (expected), #actual, __LINE__)

std::uint8_t hex_nibble(char value) {
  if (value >= '0' && value <= '9') {
    return static_cast<std::uint8_t>(value - '0');
  }
  if (value >= 'a' && value <= 'f') {
    return static_cast<std::uint8_t>(value - 'a' + 10);
  }
  if (value >= 'A' && value <= 'F') {
    return static_cast<std::uint8_t>(value - 'A' + 10);
  }
  return 0;
}

std::vector<std::uint8_t> from_hex(const std::string& text) {
  std::vector<std::uint8_t> result;
  for (std::size_t index = 0; index < text.size();) {
    if (text[index] == ' ') {
      ++index;
      continue;
    }
    if (index + 1 >= text.size()) {
      break;
    }
    const std::uint8_t high = hex_nibble(text[index]);
    const std::uint8_t low = hex_nibble(text[index + 1]);
    result.push_back(static_cast<std::uint8_t>((high << 4U) | low));
    index += 2;
  }
  return result;
}

ciplus::crypto::Block block_from_hex(const std::string& text) {
  const auto bytes = from_hex(text);
  ciplus::crypto::Block block{};
  for (std::size_t index = 0; index < block.size() && index < bytes.size();
       ++index) {
    block[index] = bytes[index];
  }
  return block;
}

void test_crypto_vectors() {
  const auto key = block_from_hex("2b7e151628aed2a6abf7158809cf4f3c");
  const auto plain = block_from_hex("6bc1bee22e409f96e93d7e117393172a");
  ciplus::crypto::Block encrypted{};
  ciplus::crypto::aes128_encrypt_block(key, plain, encrypted);
  CHECK_BLOCK(encrypted,
              block_from_hex("3ad77bb40d7a3660a89ecaf32466ef97"));

  ciplus::crypto::Block decrypted{};
  ciplus::crypto::aes128_decrypt_block(key, encrypted, decrypted);
  CHECK_BLOCK(decrypted, plain);

  const auto iv = block_from_hex("000102030405060708090a0b0c0d0e0f");
  const auto cbc_plain = from_hex(
      "6bc1bee22e409f96e93d7e117393172a"
      "ae2d8a571e03ac9c9eb76fac45af8e51"
      "30c81c46a35ce411e5fbc1191a0a52ef"
      "f69f2445df4f9b17ad2b417be66c3710");
  std::vector<std::uint8_t> encrypted_cbc;
  CHECK_STATUS(ciplus::crypto::aes128_cbc_encrypt(
                   key, iv, cbc_plain.data(), cbc_plain.size(), encrypted_cbc),
               ciplus::Error::none);
  CHECK_BYTES(encrypted_cbc,
              from_hex("7649abac8119b246cee98e9b12e9197d"
                       "5086cb9b507219ee95db113a917678b2"
                       "73bed6b8e3c1743b7116e69e22229516"
                       "3ff1caa1681fac09120eca307586e1a7"));
  std::vector<std::uint8_t> decrypted_cbc;
  CHECK_STATUS(ciplus::crypto::aes128_cbc_decrypt(
                   key, iv, encrypted_cbc.data(), encrypted_cbc.size(),
                   decrypted_cbc),
               ciplus::Error::none);
  CHECK_BYTES(decrypted_cbc, cbc_plain);

  CHECK_BLOCK(ciplus::crypto::aes128_cmac(key, nullptr, 0),
              block_from_hex("bb1d6929e95937287fa37d129b756746"));
  const auto cmac16 = from_hex("6bc1bee22e409f96e93d7e117393172a");
  CHECK_BLOCK(ciplus::crypto::aes128_cmac(key, cmac16.data(), cmac16.size()),
              block_from_hex("070a16b46b4d4144f79bdd9dd04a287c"));
  const auto cmac40 = from_hex(
      "6bc1bee22e409f96e93d7e117393172a"
      "ae2d8a571e03ac9c9eb76fac45af8e51"
      "30c81c46a35ce411");
  CHECK_BLOCK(ciplus::crypto::aes128_cmac(key, cmac40.data(), cmac40.size()),
              block_from_hex("dfa66747de9ae63030ca32611497c827"));
  const auto cmac64 = from_hex(
      "6bc1bee22e409f96e93d7e117393172a"
      "ae2d8a571e03ac9c9eb76fac45af8e51"
      "30c81c46a35ce411e5fbc1191a0a52ef"
      "f69f2445df4f9b17ad2b417be66c3710");
  CHECK_BLOCK(ciplus::crypto::aes128_cmac(key, cmac64.data(), cmac64.size()),
              block_from_hex("51f0bebf7e3b9d92fc49741779363cfe"));

  const std::string abc = "abc";
  ciplus::crypto::Digest256 expected_abc{};
  const auto expected_abc_bytes =
      from_hex("ba7816bf8f01cfea414140de5dae2223"
               "b00361a396177a9cb410ff61f20015ad");
  for (std::size_t index = 0; index < expected_abc.size(); ++index) {
    expected_abc[index] = expected_abc_bytes[index];
  }
  CHECK_DIGEST(
      ciplus::crypto::sha256(reinterpret_cast<const std::uint8_t*>(abc.data()),
                             abc.size()),
      expected_abc);
  const ciplus::crypto::Digest256 empty_digest =
      ciplus::crypto::sha256(nullptr, 0);
  ciplus::crypto::Digest256 expected_empty{};
  const auto expected_empty_bytes =
      from_hex("e3b0c44298fc1c149afbf4c8996fb924"
               "27ae41e4649b934ca495991b7852b855");
  for (std::size_t index = 0; index < expected_empty.size(); ++index) {
    expected_empty[index] = expected_empty_bytes[index];
  }
  CHECK_DIGEST(empty_digest, expected_empty);

  const auto constant_a = from_hex("00112233445566778899aabbccddeeff");
  const auto constant_b = constant_a;
  CHECK_TRUE(ciplus::crypto::constant_time_equal(
      constant_a.data(), constant_b.data(), constant_a.size()));
  auto changed = constant_b;
  changed[15] = static_cast<std::uint8_t>(changed[15] ^ 0x01U);
  CHECK_TRUE(!ciplus::crypto::constant_time_equal(
      constant_a.data(), changed.data(), constant_a.size()));
}

void test_key_derivation() {
  const auto ks = from_hex("000102030405060708090a0b0c0d0e0f");
  const auto akh = from_hex("a0a1a2a3a4a5a6a7a8a9aaabacadaeaf");
  const auto n_host = block_from_hex("101112131415161718191a1b1c1d1e1f");
  const auto n_cicam = block_from_hex("202122232425262728292a2b2c2d2e2f");

  ciplus::crypto::DerivedKeys keys;
  CHECK_STATUS(
      ciplus::sac::derive_keys(ks, akh, n_host, n_cicam, keys),
      ciplus::Error::none);

  const auto key_block = block_from_hex("000102030405060708090a0b0c0d0e0f");
  std::vector<std::uint8_t> material = from_hex("4349504c55532d53454b");
  material.insert(material.end(), akh.begin(), akh.end());
  material.insert(material.end(), n_host.begin(), n_host.end());
  material.insert(material.end(), n_cicam.begin(), n_cicam.end());
  const auto expected_sek = ciplus::crypto::aes128_cmac(
      key_block, material.data(), material.size());
  material[8] = 'A';
  const auto expected_sak = ciplus::crypto::aes128_cmac(
      key_block, material.data(), material.size());
  CHECK_BLOCK(keys.sek, expected_sek);
  CHECK_BLOCK(keys.sak, expected_sak);

  ciplus::crypto::DerivedKeys again;
  CHECK_STATUS(
      ciplus::sac::derive_keys(ks, akh, n_host, n_cicam, again),
      ciplus::Error::none);
  CHECK_BLOCK(again.sek, keys.sek);
  CHECK_BLOCK(again.sak, keys.sak);

  auto changed_nonce = n_host;
  changed_nonce[0] = static_cast<std::uint8_t>(changed_nonce[0] ^ 0x80U);
  ciplus::crypto::DerivedKeys changed;
  CHECK_STATUS(
      ciplus::sac::derive_keys(ks, akh, changed_nonce, n_cicam, changed),
      ciplus::Error::none);
  CHECK_TRUE(changed.sek != keys.sek);
}

void test_apdu_codec() {
  const ciplus::apdu::Apdu short_apdu{
      ciplus::apdu::Tag::cc_data_req,
      {{0x01, {0x61, 0x62, 0x63}}}};
  std::vector<std::uint8_t> encoded;
  CHECK_STATUS(ciplus::apdu::encode_apdu(short_apdu, encoded),
               ciplus::Error::none);
  CHECK_BYTES(encoded, from_hex("9f90030701010003616263"));

  ciplus::apdu::Apdu decoded;
  CHECK_STATUS(ciplus::apdu::decode_apdu(encoded, decoded),
               ciplus::Error::none);
  CHECK_APDU(decoded, short_apdu);

  const std::array<ciplus::apdu::Tag, 10> tags = {
      ciplus::apdu::Tag::cc_open_req,
      ciplus::apdu::Tag::cc_open_cnf,
      ciplus::apdu::Tag::cc_data_req,
      ciplus::apdu::Tag::cc_data_cnf,
      ciplus::apdu::Tag::cc_sync_req,
      ciplus::apdu::Tag::cc_sync_cnf,
      ciplus::apdu::Tag::cc_sac_data_req,
      ciplus::apdu::Tag::cc_sac_data_cnf,
      ciplus::apdu::Tag::cc_sac_sync_req,
      ciplus::apdu::Tag::cc_sac_sync_cnf};
  for (const auto tag : tags) {
    const ciplus::apdu::Apdu input{tag, {{0x20, {0x01, 0x02, 0x03}}}};
    std::vector<std::uint8_t> wire;
    CHECK_STATUS(ciplus::apdu::encode_apdu(input, wire),
                 ciplus::Error::none);
    ciplus::apdu::Apdu output;
    CHECK_STATUS(ciplus::apdu::decode_apdu(wire, output),
                 ciplus::Error::none);
    CHECK_APDU(output, input);
  }

  const ciplus::apdu::Apdu empty_input{ciplus::apdu::Tag::cc_open_req, {}};
  std::vector<std::uint8_t> empty_wire;
  CHECK_STATUS(ciplus::apdu::encode_apdu(empty_input, empty_wire),
               ciplus::Error::none);
  CHECK_BYTES(empty_wire, from_hex("9f90010100"));

  const ciplus::apdu::Apdu large_apdu{
      ciplus::apdu::Tag::cc_data_req,
      {{0x20, std::vector<std::uint8_t>(130, 0x5A)}}};
  std::vector<std::uint8_t> large_wire;
  CHECK_STATUS(ciplus::apdu::encode_apdu(large_apdu, large_wire),
               ciplus::Error::none);
  CHECK_TRUE(large_wire[3] == 0x81U);
  CHECK_TRUE(large_wire[4] == 134U);
  ciplus::apdu::Apdu large_decoded;
  CHECK_STATUS(ciplus::apdu::decode_apdu(large_wire, large_decoded),
               ciplus::Error::none);
  CHECK_APDU(large_decoded, large_apdu);

  const ciplus::apdu::Apdu very_large_apdu{
      ciplus::apdu::Tag::cc_data_req,
      {{0x20, std::vector<std::uint8_t>(300, 0x33)}}};
  std::vector<std::uint8_t> very_large_wire;
  CHECK_STATUS(ciplus::apdu::encode_apdu(very_large_apdu, very_large_wire),
               ciplus::Error::none);
  CHECK_TRUE(very_large_wire[3] == 0x82U);
  CHECK_TRUE(very_large_wire[4] == 0x01U);
  CHECK_TRUE(very_large_wire[5] == 0x30U);
  ciplus::apdu::Apdu very_large_decoded;
  CHECK_STATUS(
      ciplus::apdu::decode_apdu(very_large_wire, very_large_decoded),
      ciplus::Error::none);
  CHECK_APDU(very_large_decoded, very_large_apdu);

  std::vector<std::uint8_t> non_short(encoded.begin(), encoded.begin() + 3);
  non_short.push_back(0x81U);
  non_short.push_back(0x07U);
  non_short.insert(non_short.end(), encoded.begin() + 4, encoded.end());
  ciplus::apdu::Apdu rejected;
  CHECK_STATUS(ciplus::apdu::decode_apdu(non_short, rejected),
               ciplus::Error::invalid_length_encoding);

  std::vector<std::uint8_t> non_short_82(encoded.begin(),
                                         encoded.begin() + 3);
  non_short_82.push_back(0x82U);
  non_short_82.push_back(0x00U);
  non_short_82.push_back(0x07U);
  non_short_82.insert(non_short_82.end(), encoded.begin() + 4, encoded.end());
  CHECK_STATUS(ciplus::apdu::decode_apdu(non_short_82, rejected),
               ciplus::Error::invalid_length_encoding);

  std::vector<std::uint8_t> indefinite(encoded.begin(), encoded.begin() + 3);
  indefinite.push_back(0x80U);
  indefinite.push_back(0x07U);
  indefinite.insert(indefinite.end(), encoded.begin() + 4, encoded.end());
  CHECK_STATUS(ciplus::apdu::decode_apdu(indefinite, rejected),
               ciplus::Error::invalid_length_encoding);

  auto trailing = encoded;
  trailing.push_back(0x00U);
  CHECK_STATUS(ciplus::apdu::decode_apdu(trailing, rejected),
               ciplus::Error::trailing_bytes);

  CHECK_STATUS(ciplus::apdu::decode_apdu(
                   from_hex("9f90030601010004aabb"), rejected),
               ciplus::Error::length_overflow);
  CHECK_STATUS(
      ciplus::apdu::decode_apdu(from_hex("9f90030101"), rejected),
      ciplus::Error::truncated_datatype);
  CHECK_STATUS(ciplus::apdu::decode_apdu(
                   from_hex("9f90030901010001aa020001bb"), rejected),
               ciplus::Error::trailing_bytes);
  CHECK_STATUS(ciplus::apdu::decode_apdu(from_hex("9f900100"), rejected),
               ciplus::Error::invalid_datatype_count);
  CHECK_STATUS(ciplus::apdu::decode_apdu(from_hex("9f910100"), rejected),
               ciplus::Error::invalid_tag);

  const auto sensitive_ids = ciplus::apdu::default_sensitive_datatype_ids();
  CHECK_TRUE(ciplus::apdu::contains_sensitive_datatype(
      short_apdu, sensitive_ids));
  const ciplus::apdu::Apdu benign{
      ciplus::apdu::Tag::cc_data_req, {{0x20, {0x01}}}};
  CHECK_TRUE(!ciplus::apdu::contains_sensitive_datatype(benign, sensitive_ids));
}

struct Fixture {
  ciplus::channel::Policy policy;
  ciplus::channel::OpenContext context;
  ciplus::channel::AuthResponse response;
  ciplus::crypto::DerivedKeys keys;
};

Fixture make_fixture() {
  Fixture fixture;
  fixture.policy.minimum_protocol_version = 2;
  fixture.policy.required_cc_system_id_bitmask = 0x0003;

  fixture.context.host_id = from_hex("01020304");
  fixture.context.cicam_id = from_hex("a1a2a3a4");
  fixture.context.ks = from_hex("000102030405060708090a0b0c0d0e0f");
  fixture.context.akh = from_hex("a0a1a2a3a4a5a6a7a8a9aaabacadaeaf");
  fixture.context.n_host =
      block_from_hex("101112131415161718191a1b1c1d1e1f");
  fixture.context.n_cicam =
      block_from_hex("202122232425262728292a2b2c2d2e2f");
  fixture.context.local_protocol_version = 2;
  fixture.context.local_cc_system_id_bitmask = 0x000F;

  fixture.response.host_id = fixture.context.host_id;
  fixture.response.cicam_id = fixture.context.cicam_id;
  fixture.response.akh = fixture.context.akh;
  fixture.response.n_host = fixture.context.n_host;
  fixture.response.n_cicam = fixture.context.n_cicam;
  fixture.response.protocol_version = 2;
  fixture.response.cc_system_id_bitmask = 0x000F;

  CHECK_STATUS(ciplus::sac::derive_keys(
                   fixture.context.ks, fixture.context.akh,
                   fixture.context.n_host, fixture.context.n_cicam,
                   fixture.keys),
               ciplus::Error::none);
  return fixture;
}

void establish_pair(ciplus::channel::SacSession& host,
                    ciplus::channel::SacSession& cicam,
                    const Fixture& fixture) {
  CHECK_STATUS(host.open(fixture.context), ciplus::Error::none);
  CHECK_STATUS(cicam.open(fixture.context), ciplus::Error::none);
  CHECK_TRUE(host.state() == ciplus::channel::State::opened);
  CHECK_TRUE(cicam.state() == ciplus::channel::State::opened);

  CHECK_STATUS(host.begin_authentication(fixture.response),
               ciplus::Error::none);
  CHECK_STATUS(cicam.begin_authentication(fixture.response),
               ciplus::Error::none);
  CHECK_TRUE(host.state() == ciplus::channel::State::auth_exchange);
  CHECK_TRUE(cicam.state() == ciplus::channel::State::auth_exchange);

  ciplus::crypto::Block host_proof{};
  ciplus::crypto::Block cicam_proof{};
  CHECK_STATUS(host.authentication_proof(host_proof), ciplus::Error::none);
  CHECK_STATUS(cicam.authentication_proof(cicam_proof), ciplus::Error::none);
  CHECK_TRUE(host_proof == cicam_proof);

  CHECK_STATUS(host.complete_authentication(cicam_proof),
               ciplus::Error::none);
  CHECK_STATUS(cicam.complete_authentication(host_proof),
               ciplus::Error::none);
  CHECK_TRUE(host.state() == ciplus::channel::State::sac_established);
  CHECK_TRUE(cicam.state() == ciplus::channel::State::sac_established);
  CHECK_TRUE(!host.key_material_cleared());
  CHECK_TRUE(!cicam.key_material_cleared());
}

std::vector<std::uint8_t> wrap_outer_frame(
    const std::vector<std::uint8_t>& frame,
    ciplus::apdu::Tag tag = ciplus::apdu::Tag::cc_sac_data_req) {
  ciplus::apdu::Apdu outer;
  outer.tag = tag;
  outer.datatypes.push_back(
      ciplus::apdu::Datatype{static_cast<std::uint8_t>(
                                 ciplus::apdu::DatatypeId::sac_frame),
                             frame});
  std::vector<std::uint8_t> wire;
  CHECK_STATUS(ciplus::apdu::encode_apdu(outer, wire), ciplus::Error::none);
  return wire;
}

std::vector<std::uint8_t> authenticate_raw_plaintext(
    const ciplus::crypto::DerivedKeys& keys,
    const std::vector<std::uint8_t>& plaintext) {
  ciplus::sac::Header header;
  header.message_counter = 0;
  header.protocol_version = 2;
  header.payload_len =
      static_cast<std::uint16_t>(plaintext.size() - 7);
  std::vector<std::uint8_t> header_wire;
  CHECK_STATUS(ciplus::sac::encode_header(header, header_wire),
               ciplus::Error::none);
  std::vector<std::uint8_t> ciphertext;
  const ciplus::crypto::Block zero_iv{};
  CHECK_STATUS(ciplus::crypto::aes128_cbc_encrypt(
                   keys.sek, zero_iv, plaintext.data(), plaintext.size(),
                   ciphertext),
               ciplus::Error::none);
  std::vector<std::uint8_t> authenticated = header_wire;
  authenticated.insert(authenticated.end(), ciphertext.begin(),
                       ciphertext.end());
  const auto tag = ciplus::crypto::aes128_cmac(
      keys.sak, authenticated.data(), authenticated.size());
  authenticated.insert(authenticated.end(), tag.begin(), tag.end());
  return authenticated;
}

void test_sac_codec() {
  const auto fixture = make_fixture();
  const std::vector<std::uint8_t> payload =
      from_hex("9f90030701010003616263");
  std::vector<std::uint8_t> frame;
  CHECK_STATUS(ciplus::sac::seal_frame(fixture.keys, 1, 2, payload, frame),
               ciplus::Error::none);
  CHECK_TRUE((frame.size() - 7 - 16) % 16 == 0);

  std::uint32_t counter = 0;
  std::uint8_t protocol = 0;
  std::vector<std::uint8_t> recovered;
  CHECK_STATUS(ciplus::sac::open_frame(fixture.keys, frame, 2, counter,
                                       protocol, recovered),
               ciplus::Error::none);
  CHECK_TRUE(counter == 1);
  CHECK_TRUE(protocol == 2);
  CHECK_BYTES(recovered, payload);

  auto tampered = frame;
  tampered.back() = static_cast<std::uint8_t>(tampered.back() ^ 0x01U);
  recovered = from_hex("deadbeef");
  CHECK_STATUS(ciplus::sac::open_frame(fixture.keys, tampered, 2, counter,
                                       protocol, recovered),
               ciplus::Error::authentication_failed);
  CHECK_TRUE(recovered.empty());

  std::vector<std::uint8_t> downgrade_frame;
  CHECK_STATUS(
      ciplus::sac::seal_frame(fixture.keys, 2, 1, payload, downgrade_frame),
      ciplus::Error::none);
  recovered = from_hex("deadbeef");
  CHECK_STATUS(ciplus::sac::open_frame(fixture.keys, downgrade_frame, 2,
                                       counter, protocol, recovered),
               ciplus::Error::protocol_downgrade);
  CHECK_TRUE(recovered.empty());

  ciplus::sac::Header header;
  header.message_counter = 0;
  header.protocol_version = 2;
  header.payload_len = 3;
  std::vector<std::uint8_t> header_wire;
  CHECK_STATUS(ciplus::sac::encode_header(header, header_wire),
               ciplus::Error::none);
  std::vector<std::uint8_t> plaintext = header_wire;
  plaintext.insert(plaintext.end(), {0x61U, 0x62U, 0x63U});
  while (plaintext.size() % 16 != 0) {
    plaintext.push_back(0x00U);
  }
  const auto no_marker = authenticate_raw_plaintext(fixture.keys, plaintext);
  recovered = from_hex("deadbeef");
  CHECK_STATUS(ciplus::sac::open_frame(fixture.keys, no_marker, 2, counter,
                                       protocol, recovered),
               ciplus::Error::invalid_padding);
  CHECK_TRUE(recovered.empty());

  header.payload_len = 1;
  CHECK_STATUS(ciplus::sac::encode_header(header, header_wire),
               ciplus::Error::none);
  plaintext = header_wire;
  plaintext.push_back(0x41U);
  plaintext.push_back(0x80U);
  plaintext.push_back(0x01U);
  while (plaintext.size() % 16 != 0) {
    plaintext.push_back(0x00U);
  }
  const auto marker_not_last =
      authenticate_raw_plaintext(fixture.keys, plaintext);
  recovered = from_hex("deadbeef");
  CHECK_STATUS(ciplus::sac::open_frame(fixture.keys, marker_not_last, 2,
                                       counter, protocol, recovered),
               ciplus::Error::invalid_padding);
  CHECK_TRUE(recovered.empty());

  std::vector<std::uint8_t> zeros_payload{0x00U, 0x00U, 0x00U};
  std::vector<std::uint8_t> zeros_frame;
  CHECK_STATUS(ciplus::sac::seal_frame(fixture.keys, 3, 2, zeros_payload,
                                       zeros_frame),
               ciplus::Error::none);
  CHECK_STATUS(ciplus::sac::open_frame(fixture.keys, zeros_frame, 2, counter,
                                       protocol, recovered),
               ciplus::Error::none);
  CHECK_BYTES(recovered, zeros_payload);
}

void test_full_session_round_trip() {
  const auto fixture = make_fixture();
  ciplus::channel::SacSession host(fixture.policy);
  ciplus::channel::SacSession cicam(fixture.policy);
  establish_pair(host, cicam, fixture);
  CHECK_TRUE(host.negotiated_protocol_version() == 2);

  const ciplus::apdu::Apdu secret{
      ciplus::apdu::Tag::cc_data_req,
      {{static_cast<std::uint8_t>(
            ciplus::apdu::DatatypeId::uri_copy_control),
        {0x01, 0x02, 0x03}}}};
  std::vector<std::uint8_t> wire;
  CHECK_STATUS(host.send_protected(ciplus::apdu::Tag::cc_sac_data_req, secret,
                                   wire),
               ciplus::Error::none);
  CHECK_TRUE(host.transmit_counter() == 1);

  ciplus::apdu::Apdu received;
  CHECK_STATUS(cicam.receive_protected(wire, received), ciplus::Error::none);
  CHECK_APDU(received, secret);
  CHECK_TRUE(cicam.has_received_frame());
  CHECK_TRUE(cicam.receive_counter() == 0);

  const ciplus::apdu::Apdu sync{
      ciplus::apdu::Tag::cc_sync_req,
      {{static_cast<std::uint8_t>(
            ciplus::apdu::DatatypeId::analog_protection_bitmap),
        {0x01}}}};
  CHECK_STATUS(host.send_protected(ciplus::apdu::Tag::cc_sac_sync_req, sync,
                                   wire),
               ciplus::Error::none);
  CHECK_STATUS(cicam.receive_protected(wire, received), ciplus::Error::none);
  CHECK_APDU(received, sync);

  const ciplus::apdu::Apdu reply{
      ciplus::apdu::Tag::cc_data_cnf,
      {{static_cast<std::uint8_t>(
            ciplus::apdu::DatatypeId::content_key_update),
        {0x11, 0x22}}}};
  CHECK_STATUS(cicam.send_protected(ciplus::apdu::Tag::cc_sac_data_cnf, reply,
                                    wire),
               ciplus::Error::none);
  CHECK_STATUS(host.receive_protected(wire, received), ciplus::Error::none);
  CHECK_APDU(received, reply);

  const ciplus::apdu::Apdu sync_reply{
      ciplus::apdu::Tag::cc_sync_cnf,
      {{static_cast<std::uint8_t>(
            ciplus::apdu::DatatypeId::uri_copy_control),
        {0x00}}}};
  CHECK_STATUS(
      cicam.send_protected(ciplus::apdu::Tag::cc_sac_sync_cnf, sync_reply,
                           wire),
      ciplus::Error::none);
  CHECK_STATUS(host.receive_protected(wire, received), ciplus::Error::none);
  CHECK_APDU(received, sync_reply);

  CHECK_TRUE(host.transmit_counter() == 2);
  CHECK_TRUE(cicam.transmit_counter() == 2);
  CHECK_TRUE(host.receive_counter() == 1);
  CHECK_TRUE(cicam.receive_counter() == 1);

  const ciplus::apdu::Apdu benign{
      ciplus::apdu::Tag::cc_data_req, {{0x20, {0x55}}}};
  CHECK_STATUS(host.send_plain(benign, wire), ciplus::Error::none);
  CHECK_STATUS(cicam.receive_plain(wire, received), ciplus::Error::none);
  CHECK_APDU(received, benign);
}

void test_protocol_negotiation_uses_local_capability() {
  auto fixture = make_fixture();
  fixture.policy.minimum_protocol_version = 1;
  fixture.context.local_protocol_version = 0;
  fixture.response.protocol_version = 2;

  ciplus::channel::SacSession host(fixture.policy);
  ciplus::channel::SacSession cicam(fixture.policy);
  establish_pair(host, cicam, fixture);
  CHECK_TRUE(host.negotiated_protocol_version() == 1);
  CHECK_TRUE(cicam.negotiated_protocol_version() == 1);

  const ciplus::apdu::Apdu message{
      ciplus::apdu::Tag::cc_data_req, {{0x20, {0x01}}}};
  std::vector<std::uint8_t> wire;
  CHECK_STATUS(host.send_protected(ciplus::apdu::Tag::cc_sac_data_req,
                                   message, wire),
               ciplus::Error::none);
  ciplus::apdu::Apdu received;
  CHECK_STATUS(cicam.receive_protected(wire, received), ciplus::Error::none);
  CHECK_APDU(received, message);
}

void test_plaintext_injection_rejected() {
  const auto fixture = make_fixture();
  ciplus::channel::SacSession host(fixture.policy);
  ciplus::channel::SacSession cicam(fixture.policy);
  establish_pair(host, cicam, fixture);

  const ciplus::apdu::Apdu secret{
      ciplus::apdu::Tag::cc_data_req,
      {{static_cast<std::uint8_t>(
            ciplus::apdu::DatatypeId::uri_copy_control),
        {0x01, 0x02, 0x03}}}};
  std::vector<std::uint8_t> wire = from_hex("deadbeef");
  CHECK_STATUS(host.send_plain(secret, wire), ciplus::Error::sensitive_plaintext);
  CHECK_TRUE(wire.empty());
  CHECK_TRUE(host.state() == ciplus::channel::State::terminated);
  CHECK_TRUE(host.key_material_cleared());

  std::vector<std::uint8_t> raw;
  CHECK_STATUS(ciplus::apdu::encode_apdu(secret, raw), ciplus::Error::none);
  ciplus::apdu::Apdu received = secret;
  CHECK_STATUS(cicam.receive_plain(raw, received),
               ciplus::Error::sensitive_plaintext);
  CHECK_TRUE(received.datatypes.empty());
  CHECK_TRUE(cicam.state() == ciplus::channel::State::terminated);
  CHECK_TRUE(cicam.key_material_cleared());
}

void test_counter_replay_rejected() {
  const auto fixture = make_fixture();
  ciplus::channel::SacSession host(fixture.policy);
  ciplus::channel::SacSession cicam(fixture.policy);
  establish_pair(host, cicam, fixture);

  const ciplus::apdu::Apdu message{
      ciplus::apdu::Tag::cc_data_req, {{0x20, {0x01}}}};
  std::vector<std::uint8_t> wire;
  CHECK_STATUS(host.send_protected(ciplus::apdu::Tag::cc_sac_data_req,
                                   message, wire),
               ciplus::Error::none);
  ciplus::apdu::Apdu received;
  CHECK_STATUS(cicam.receive_protected(wire, received), ciplus::Error::none);
  CHECK_TRUE(cicam.receive_counter() == 0);

  received = message;
  CHECK_STATUS(cicam.receive_protected(wire, received),
               ciplus::Error::counter_replay);
  CHECK_TRUE(received.datatypes.empty());
  CHECK_TRUE(cicam.state() == ciplus::channel::State::terminated);
  CHECK_TRUE(cicam.key_material_cleared());
}

void test_counter_exhaustion_blocks_send() {
  const auto fixture = make_fixture();
  ciplus::channel::SessionOptions options;
  options.initial_transmit_counter = 0xFFFFFFFEU;
  ciplus::channel::SacSession host(fixture.policy, options);
  ciplus::channel::SacSession cicam(fixture.policy);
  establish_pair(host, cicam, fixture);

  const ciplus::apdu::Apdu message{
      ciplus::apdu::Tag::cc_data_req, {{0x20, {0x01}}}};
  std::vector<std::uint8_t> wire;
  CHECK_STATUS(host.send_protected(ciplus::apdu::Tag::cc_sac_data_req,
                                   message, wire),
               ciplus::Error::none);
  CHECK_TRUE(host.transmit_counter() == 0xFFFFFFFFU);
  ciplus::apdu::Apdu received;
  CHECK_STATUS(cicam.receive_protected(wire, received), ciplus::Error::none);

  wire = from_hex("deadbeef");
  CHECK_STATUS(host.send_protected(ciplus::apdu::Tag::cc_sac_data_req,
                                   message, wire),
               ciplus::Error::counter_exhausted);
  CHECK_TRUE(wire.empty());
  CHECK_TRUE(host.state() == ciplus::channel::State::terminated);
  CHECK_TRUE(host.key_material_cleared());
}

void test_authenticated_bad_padding_terminates() {
  const auto fixture = make_fixture();
  ciplus::channel::SacSession host(fixture.policy);
  ciplus::channel::SacSession cicam(fixture.policy);
  establish_pair(host, cicam, fixture);

  ciplus::sac::Header header;
  header.message_counter = 0;
  header.protocol_version = 2;
  header.payload_len = 3;
  std::vector<std::uint8_t> header_wire;
  CHECK_STATUS(ciplus::sac::encode_header(header, header_wire),
               ciplus::Error::none);
  std::vector<std::uint8_t> plaintext = header_wire;
  plaintext.insert(plaintext.end(), {0x61U, 0x62U, 0x63U});
  while (plaintext.size() % 16 != 0) {
    plaintext.push_back(0x00U);
  }
  const auto frame = authenticate_raw_plaintext(fixture.keys, plaintext);
  const auto wire =
      wrap_outer_frame(frame, ciplus::apdu::Tag::cc_sac_data_req);

  ciplus::apdu::Apdu received = {
      ciplus::apdu::Tag::cc_data_req, {{0x20, {0x01}}}};
  CHECK_STATUS(cicam.receive_protected(wire, received),
               ciplus::Error::invalid_padding);
  CHECK_TRUE(received.datatypes.empty());
  CHECK_TRUE(cicam.state() == ciplus::channel::State::terminated);
  CHECK_TRUE(cicam.key_material_cleared());
}

void test_cmac_failure_terminates_without_plaintext() {
  const auto fixture = make_fixture();
  ciplus::channel::SacSession host(fixture.policy);
  ciplus::channel::SacSession cicam(fixture.policy);
  establish_pair(host, cicam, fixture);

  const ciplus::apdu::Apdu message{
      ciplus::apdu::Tag::cc_data_req, {{0x20, {0xAA}}}};
  std::vector<std::uint8_t> wire;
  CHECK_STATUS(host.send_protected(ciplus::apdu::Tag::cc_sac_data_req,
                                   message, wire),
               ciplus::Error::none);
  wire.back() = static_cast<std::uint8_t>(wire.back() ^ 0x80U);

  ciplus::apdu::Apdu received = message;
  CHECK_STATUS(cicam.receive_protected(wire, received),
               ciplus::Error::authentication_failed);
  CHECK_TRUE(received.datatypes.empty());
  CHECK_TRUE(cicam.state() == ciplus::channel::State::terminated);
  CHECK_TRUE(cicam.key_material_cleared());
}

void test_sac_protocol_downgrade_frame_rejected() {
  const auto fixture = make_fixture();
  ciplus::channel::SacSession host(fixture.policy);
  ciplus::channel::SacSession cicam(fixture.policy);
  establish_pair(host, cicam, fixture);

  const ciplus::apdu::Apdu inner{
      ciplus::apdu::Tag::cc_data_req, {{0x20, {0x01}}}};
  std::vector<std::uint8_t> inner_wire;
  CHECK_STATUS(ciplus::apdu::encode_apdu(inner, inner_wire),
               ciplus::Error::none);
  std::vector<std::uint8_t> frame;
  CHECK_STATUS(ciplus::sac::seal_frame(fixture.keys, 0, 1, inner_wire, frame),
               ciplus::Error::none);
  const auto wire = wrap_outer_frame(frame);

  ciplus::apdu::Apdu received;
  CHECK_STATUS(cicam.receive_protected(wire, received),
               ciplus::Error::protocol_downgrade);
  CHECK_TRUE(received.datatypes.empty());
  CHECK_TRUE(cicam.state() == ciplus::channel::State::terminated);
  CHECK_TRUE(cicam.key_material_cleared());
}

void test_handshake_downgrade_and_replay_rejected() {
  const auto fixture = make_fixture();
  {
    ciplus::channel::SacSession session(fixture.policy);
    CHECK_STATUS(session.open(fixture.context), ciplus::Error::none);
    auto downgraded = fixture.response;
    downgraded.protocol_version = 1;
    CHECK_STATUS(session.begin_authentication(downgraded),
                 ciplus::Error::protocol_downgrade);
    CHECK_TRUE(session.state() == ciplus::channel::State::terminated);
    CHECK_TRUE(session.key_material_cleared());
  }
  {
    ciplus::channel::SacSession session(fixture.policy);
    CHECK_STATUS(session.open(fixture.context), ciplus::Error::none);
    auto downgraded = fixture.response;
    downgraded.cc_system_id_bitmask = 0x0002;
    CHECK_STATUS(session.begin_authentication(downgraded),
                 ciplus::Error::protocol_downgrade);
    CHECK_TRUE(session.state() == ciplus::channel::State::terminated);
    CHECK_TRUE(session.key_material_cleared());
  }
  {
    ciplus::channel::SacSession session(fixture.policy);
    CHECK_STATUS(session.open(fixture.context), ciplus::Error::none);
    auto replayed = fixture.response;
    replayed.n_host =
        block_from_hex("303132333435363738393a3b3c3d3e3f");
    CHECK_STATUS(session.begin_authentication(replayed),
                 ciplus::Error::nonce_mismatch);
    CHECK_TRUE(session.state() == ciplus::channel::State::terminated);
    CHECK_TRUE(session.key_material_cleared());
  }
  {
    ciplus::channel::SacSession session(fixture.policy);
    CHECK_STATUS(session.open(fixture.context), ciplus::Error::none);
    auto wrong_akh = fixture.response;
    wrong_akh.akh[0] =
        static_cast<std::uint8_t>(wrong_akh.akh[0] ^ 0x01U);
    CHECK_STATUS(session.begin_authentication(wrong_akh),
                 ciplus::Error::akh_mismatch);
    CHECK_TRUE(session.state() == ciplus::channel::State::terminated);
    CHECK_TRUE(session.key_material_cleared());
  }
  {
    ciplus::channel::SacSession session(fixture.policy);
    CHECK_STATUS(session.open(fixture.context), ciplus::Error::none);
    auto wrong_identity = fixture.response;
    wrong_identity.host_id[0] =
        static_cast<std::uint8_t>(wrong_identity.host_id[0] ^ 0x01U);
    CHECK_STATUS(session.begin_authentication(wrong_identity),
                 ciplus::Error::identity_mismatch);
    CHECK_TRUE(session.state() == ciplus::channel::State::terminated);
    CHECK_TRUE(session.key_material_cleared());
  }
}

void test_state_machine_rejects_skips_and_bad_proof() {
  const auto fixture = make_fixture();
  {
    ciplus::channel::SacSession session(fixture.policy);
    const ciplus::apdu::Apdu benign{
        ciplus::apdu::Tag::cc_data_req, {{0x20, {0x01}}}};
    std::vector<std::uint8_t> wire;
    CHECK_STATUS(session.send_plain(benign, wire),
                 ciplus::Error::invalid_state);
    CHECK_TRUE(session.state() == ciplus::channel::State::terminated);
    CHECK_TRUE(session.key_material_cleared());
  }
  {
    ciplus::channel::SacSession session(fixture.policy);
    CHECK_STATUS(session.open(fixture.context), ciplus::Error::none);
    const ciplus::apdu::Apdu benign{
        ciplus::apdu::Tag::cc_data_req, {{0x20, {0x01}}}};
    std::vector<std::uint8_t> wire;
    CHECK_STATUS(session.send_plain(benign, wire),
                 ciplus::Error::invalid_state);
    CHECK_TRUE(session.state() == ciplus::channel::State::terminated);
    CHECK_TRUE(session.key_material_cleared());
  }
  {
    ciplus::channel::SacSession session(fixture.policy);
    CHECK_STATUS(session.open(fixture.context), ciplus::Error::none);
    CHECK_STATUS(session.begin_authentication(fixture.response),
                 ciplus::Error::none);
    const ciplus::crypto::Block bad_proof{};
    CHECK_STATUS(session.complete_authentication(bad_proof),
                 ciplus::Error::handshake_proof_invalid);
    CHECK_TRUE(session.state() == ciplus::channel::State::terminated);
    CHECK_TRUE(session.key_material_cleared());
  }
}

}  // namespace

int main() {
  test_crypto_vectors();
  test_key_derivation();
  test_apdu_codec();
  test_sac_codec();
  test_full_session_round_trip();
  test_protocol_negotiation_uses_local_capability();
  test_plaintext_injection_rejected();
  test_counter_replay_rejected();
  test_counter_exhaustion_blocks_send();
  test_authenticated_bad_padding_terminates();
  test_cmac_failure_terminates_without_plaintext();
  test_sac_protocol_downgrade_frame_rejected();
  test_handshake_downgrade_and_replay_rejected();
  test_state_machine_rejects_skips_and_bad_proof();

  if (failures == 0) {
    std::cout << "All CI+ SAC tests passed.\n";
    return 0;
  }
  std::cout << failures << " test check(s) failed.\n";
  return 1;
}
