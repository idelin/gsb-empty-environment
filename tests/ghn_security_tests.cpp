#include "ghn/security.hpp"

#include <algorithm>
#include <array>
#include <cctype>
#include <cstdio>
#include <cstdint>
#include <iostream>
#include <optional>
#include <string>
#include <vector>

namespace {

using ghn::security::Byte;
using ghn::security::EncryptionMode;
using ghn::security::Key128;
using ghn::security::SecurityHeader;
using ghn::security::SecurityNode;
using ghn::security::Status;

int checks = 0;
int failures = 0;

std::string hexString(const std::vector<Byte>& bytes) {
  std::string result;
  result.reserve(bytes.size() * 3);
  for (Byte value : bytes) {
    char text[4]{};
    std::snprintf(text, sizeof(text), "%02x ",
                  static_cast<unsigned int>(value));
    result += text;
  }
  return result;
}

void check(bool condition, const char* expression, const char* file, int line) {
  ++checks;
  if (!condition) {
    ++failures;
    std::cerr << file << ":" << line << ": check failed: " << expression
              << '\n';
  }
}

void checkStatus(Status actual, Status expected, const char* expression,
                 const char* file, int line) {
  ++checks;
  if (actual != expected) {
    ++failures;
    std::cerr << file << ":" << line << ": " << expression << " returned '"
              << ghn::security::statusToString(actual) << "', expected '"
              << ghn::security::statusToString(expected) << "'\n";
  }
}

void checkBytes(const std::vector<Byte>& actual,
                const std::vector<Byte>& expected, const char* expression,
                const char* file, int line) {
  ++checks;
  if (actual != expected) {
    ++failures;
    std::cerr << file << ":" << line << ": " << expression << " mismatch\n"
              << "  actual:   " << hexString(actual) << '\n'
              << "  expected: " << hexString(expected) << '\n';
  }
}

#define CHECK(expression) check((expression), #expression, __FILE__, __LINE__)
#define CHECK_STATUS(actual, expected) \
  checkStatus((actual), (expected), #actual, __FILE__, __LINE__)
#define CHECK_BYTES(actual, expected) \
  checkBytes((actual), (expected), #actual, __FILE__, __LINE__)

std::vector<Byte> hexBytes(const std::string& text) {
  std::vector<Byte> result;
  std::string digits;
  for (char character : text) {
    if (!std::isspace(static_cast<unsigned char>(character))) {
      digits.push_back(character);
    }
  }
  if ((digits.size() % 2U) != 0U) {
    return {};
  }
  for (std::size_t i = 0; i < digits.size(); i += 2U) {
    const auto high = static_cast<Byte>(std::stoul(digits.substr(i, 1), nullptr, 16));
    const auto low = static_cast<Byte>(std::stoul(digits.substr(i + 1U, 1),
                                                  nullptr, 16));
    result.push_back(static_cast<Byte>((high << 4U) | low));
  }
  return result;
}

Key128 keyFromHex(const std::string& text) {
  const std::vector<Byte> bytes = hexBytes(text);
  if (bytes.size() != 16U) {
    return {};
  }
  Key128 key{};
  std::copy(bytes.begin(), bytes.end(), key.begin());
  return key;
}

std::vector<Byte> payload(std::initializer_list<Byte> values) {
  return std::vector<Byte>(values);
}

std::vector<Byte> makeProtectedFrame(
    const Key128& key, std::uint32_t dod, Byte source_did, Byte dest_did,
    Byte kid, std::uint64_t fc, const std::vector<Byte>& plaintext,
    EncryptionMode em = EncryptionMode::Encrypted) {
  SecurityHeader header{};
  header.dod = dod;
  header.source_did = source_did;
  header.dest_did = dest_did;
  header.em = em;
  header.kid = kid;
  header.fc = fc;

  if (em == EncryptionMode::Encrypted) {
    std::vector<Byte> frame;
    if (ghn::security::encryptFrame(key, header, plaintext, frame) !=
        Status::Ok) {
      return {};
    }
    return frame;
  }

  const auto nonce = ghn::security::makeCcmNonce(header);
  const auto aad = ghn::security::makeCcmAad(header);
  const std::vector<Byte> aad_bytes(aad.begin(), aad.end());
  std::vector<Byte> ciphertext;
  std::array<Byte, ghn::security::kAuthenticationTagSize> tag{};
  if (!ghn::security::aes128CcmEncrypt(key, nonce, aad_bytes, plaintext,
                                     ciphertext, tag,
                                     ghn::security::kAuthenticationTagSize)) {
    return {};
  }
  header.tag = tag;
  std::vector<Byte> frame;
  if (ghn::security::encodeSecurityHeader(header, frame) != Status::Ok) {
    return {};
  }
  frame.insert(frame.end(), ciphertext.begin(), ciphertext.end());
  return frame;
}

void testAes() {
  const Key128 key =
      keyFromHex("000102030405060708090a0b0c0d0e0f");
  const std::vector<Byte> plain =
      hexBytes("00112233445566778899aabbccddeeff");
  const std::vector<Byte> expected =
      hexBytes("69c4e0d86a7b0430d8cdb78070b4c55a");
  ghn::security::Block128 block{};
  std::copy(plain.begin(), plain.end(), block.begin());
  const auto encrypted = ghn::security::aes128EncryptBlock(key, block);
  CHECK_BYTES(std::vector<Byte>(encrypted.begin(), encrypted.end()), expected);
  const auto decrypted = ghn::security::aes128DecryptBlock(key, encrypted);
  CHECK_BYTES(std::vector<Byte>(decrypted.begin(), decrypted.end()), plain);
}

void testShaAndHmac() {
  const std::vector<Byte> abc{'a', 'b', 'c'};
  const auto digest = ghn::security::sha256(abc);
  CHECK_BYTES(std::vector<Byte>(digest.begin(), digest.end()),
              hexBytes("ba7816bf8f01cfea414140de5dae2223"
                       "b00361a396177a9cb410ff61f20015ad"));

  std::vector<Byte> key(20, static_cast<Byte>(0x0b));
  const std::vector<Byte> data{'H', 'i', ' ', 'T', 'h', 'e', 'r', 'e'};
  const auto mac = ghn::security::hmacSha256(key, data);
  CHECK_BYTES(std::vector<Byte>(mac.begin(), mac.end()),
              hexBytes("b0344c61d8db38535ca8afceaf0bf12b"
                       "881dc200c9833da726e9376c2e32cff7"));
}

void testCcmRfc3610Vector1() {
  const Key128 key =
      keyFromHex("c0c1c2c3c4c5c6c7c8c9cacbcccdcecf");
  const std::vector<Byte> nonce_bytes =
      hexBytes("00000003020100a0a1a2a3a4a5");
  ghn::security::Nonce13 nonce{};
  std::copy(nonce_bytes.begin(), nonce_bytes.end(), nonce.begin());
  const std::vector<Byte> aad = hexBytes("0001020304050607");
  const std::vector<Byte> plaintext =
      hexBytes("08090a0b0c0d0e0f101112131415161718191a1b1c1d1e");
  const std::vector<Byte> expected_ciphertext =
      hexBytes("588c979a61c663d2f066d0c2c0f98980"
               "6d5f6b61dac384");
  const std::vector<Byte> expected_tag = hexBytes("17e8d12cfdf926e0");

  std::vector<Byte> ciphertext;
  std::array<Byte, ghn::security::kAuthenticationTagSize> tag{};
  CHECK(ghn::security::aes128CcmEncrypt(key, nonce, aad, plaintext, ciphertext,
                                       tag, 8));
  CHECK_BYTES(ciphertext, expected_ciphertext);
  CHECK_BYTES(std::vector<Byte>(tag.begin(), tag.begin() + 8), expected_tag);

  std::vector<Byte> recovered;
  CHECK(ghn::security::aes128CcmDecrypt(key, nonce, aad, ciphertext, tag, 8,
                                       recovered));
  CHECK_BYTES(recovered, plaintext);

  auto bad_tag = tag;
  bad_tag[0] ^= 0x01;
  CHECK(!ghn::security::aes128CcmDecrypt(key, nonce, aad, ciphertext, bad_tag,
                                        8, recovered));
  CHECK(recovered.empty());
}

void testCcmRoundTripAndTamper() {
  const Key128 key = keyFromHex("00112233445566778899aabbccddeeff");
  const auto nonce = ghn::security::makeCcmNonce(
      0x01020304, 0x11, 0x000102030405, EncryptionMode::Encrypted);
  const std::vector<Byte> aad = hexBytes("0102030411220001a0");
  const std::vector<Byte> plaintext =
      hexBytes("000102030405060708090a0b0c0d0e0f1011121314151617");

  std::vector<Byte> ciphertext;
  std::array<Byte, ghn::security::kAuthenticationTagSize> tag{};
  CHECK(ghn::security::aes128CcmEncrypt(key, nonce, aad, plaintext, ciphertext,
                                       tag));
  CHECK(ciphertext != plaintext);

  std::vector<Byte> recovered;
  CHECK(ghn::security::aes128CcmDecrypt(key, nonce, aad, ciphertext, tag, 16,
                                       recovered));
  CHECK_BYTES(recovered, plaintext);

  ciphertext[0] ^= 0x01;
  CHECK(!ghn::security::aes128CcmDecrypt(key, nonce, aad, ciphertext, tag, 16,
                                        recovered));
  CHECK(recovered.empty());
}

void testHeaderCodec() {
  SecurityHeader header{};
  header.dod = 0x01020304;
  header.source_did = 0x11;
  header.dest_did = 0x22;
  header.em = EncryptionMode::Encrypted;
  header.kid = 0x0a;
  header.fc = 0x010203040506ULL;
  for (std::size_t i = 0; i < header.tag.size(); ++i) {
    header.tag[i] = static_cast<Byte>(0xa0U + i);
  }

  std::vector<Byte> encoded;
  CHECK_STATUS(ghn::security::encodeSecurityHeader(header, encoded),
               Status::Ok);
  CHECK(encoded.size() == ghn::security::kSecurityHeaderSize);
  CHECK_BYTES(std::vector<Byte>(encoded.begin(), encoded.begin() + 15),
              hexBytes("0102030411220001a0010203040506"));

  SecurityHeader decoded{};
  CHECK_STATUS(ghn::security::decodeSecurityHeader(encoded, decoded),
               Status::Ok);
  CHECK(decoded.dod == header.dod);
  CHECK(decoded.source_did == header.source_did);
  CHECK(decoded.dest_did == header.dest_did);
  CHECK(decoded.em == header.em);
  CHECK(decoded.kid == header.kid);
  CHECK(decoded.fc == header.fc);
  CHECK(decoded.tag == header.tag);

  const auto nonce = ghn::security::makeCcmNonce(header);
  CHECK_BYTES(std::vector<Byte>(nonce.begin(), nonce.end()),
              hexBytes("01020304110102030405060001"));
  const auto aad = ghn::security::makeCcmAad(header);
  CHECK_BYTES(std::vector<Byte>(aad.begin(), aad.end()),
              hexBytes("0102030411220001a0"));

  auto reserved = encoded;
  reserved[8] |= 0x01;
  SecurityHeader invalid{};
  CHECK_STATUS(ghn::security::decodeSecurityHeader(reserved, invalid),
               Status::ReservedBitsSet);

  auto invalid_kid = header;
  invalid_kid.kid = 16;
  CHECK_STATUS(ghn::security::encodeSecurityHeader(invalid_kid, encoded),
               Status::InvalidKeyIndex);
  auto invalid_fc = header;
  invalid_fc.fc = ghn::security::kMaxFrameCounter + 1U;
  CHECK_STATUS(ghn::security::encodeSecurityHeader(invalid_fc, encoded),
               Status::InvalidFrameCounter);
}

void testKeyRotation() {
  const std::uint32_t dod = 0x0a0b0c0d;
  const Key128 key1 = keyFromHex("000102030405060708090a0b0c0d0e0f");
  const Key128 key2 = keyFromHex("101112131415161718191a1b1c1d1e1f");
  SecurityNode sender(dod, 0x21);
  SecurityNode receiver(dod, 0x41);
  CHECK_STATUS(sender.installActiveTek(0x41, 1, key1), Status::Ok);
  CHECK_STATUS(receiver.installActiveTek(0x21, 1, key1), Status::Ok);
  CHECK_STATUS(sender.preloadNextTek(0x41, 2, key2), Status::Ok);
  CHECK_STATUS(receiver.preloadNextTek(0x21, 2, key2), Status::Ok);

  const auto first = sender.protect(0x41, payload({0x01, 0x02, 0x03}));
  CHECK_STATUS(first.status, Status::Ok);
  CHECK(first.header.kid == 1);
  CHECK(first.header.fc == 0);
  const auto first_rx = receiver.unprotect(first.frame);
  CHECK_STATUS(first_rx.status, Status::Ok);
  CHECK_BYTES(first_rx.plaintext, payload({0x01, 0x02, 0x03}));
  CHECK(!first_rx.key_rotated);
  CHECK(receiver.activeKid(0x21).value_or(0xff) == 1);
  CHECK(receiver.nextKid(0x21).value_or(0xff) == 2);

  CHECK_STATUS(sender.promoteNextForTransmit(0x41), Status::Ok);
  CHECK(sender.activeKid(0x41).value_or(0xff) == 2);
  CHECK(!sender.nextKid(0x41).has_value());

  const auto second = sender.protect(0x41, payload({0x04, 0x05, 0x06}));
  CHECK_STATUS(second.status, Status::Ok);
  CHECK(second.header.kid == 2);
  CHECK(second.header.fc == 0);
  const auto second_rx = receiver.unprotect(second.frame);
  CHECK_STATUS(second_rx.status, Status::Ok);
  CHECK(second_rx.key_rotated);
  CHECK(receiver.activeKid(0x21).value_or(0xff) == 2);
  CHECK(!receiver.nextKid(0x21).has_value());

  CHECK_STATUS(receiver.unprotect(first.frame).status, Status::UnknownKey);
  CHECK_STATUS(receiver.unprotect(second.frame).status, Status::ReplayDetected);
}

void testNextKeyOnlyPromotesAfterAuthentication() {
  const std::uint32_t dod = 0x11223344;
  const Key128 key = keyFromHex("202122232425262728292a2b2c2d2e2f");
  SecurityNode receiver(dod, 0x55);
  CHECK_STATUS(receiver.installActiveTek(0x66, 5, key), Status::Ok);
  CHECK_STATUS(receiver.preloadNextTek(0x66, 6, key), Status::Ok);

  auto bad_frame =
      makeProtectedFrame(key, dod, 0x66, 0x55, 6, 0, payload({0xaa}));
  CHECK(!bad_frame.empty());
  bad_frame[15] ^= 0x80;
  const auto bad = receiver.unprotect(bad_frame);
  CHECK_STATUS(bad.status, Status::AuthenticationFailed);
  CHECK(receiver.activeKid(0x66).value_or(0xff) == 5);
  CHECK(receiver.nextKid(0x66).value_or(0xff) == 6);

  const auto good_frame =
      makeProtectedFrame(key, dod, 0x66, 0x55, 6, 0, payload({0xaa}));
  const auto good = receiver.unprotect(good_frame);
  CHECK_STATUS(good.status, Status::Ok);
  CHECK(good.key_rotated);
  CHECK(receiver.activeKid(0x66).value_or(0xff) == 6);
  CHECK(!receiver.nextKid(0x66).has_value());
}

void testReplayWindow() {
  const std::uint32_t dod = 0x55667788;
  const Key128 key = keyFromHex("303132333435363738393a3b3c3d3e3f");
  SecurityNode receiver(dod, 0x99);
  CHECK_STATUS(receiver.installActiveTek(0x33, 7, key), Status::Ok);

  const auto frame100 =
      makeProtectedFrame(key, dod, 0x33, 0x99, 7, 100, payload({0x64}));
  const auto frame105 =
      makeProtectedFrame(key, dod, 0x33, 0x99, 7, 105, payload({0x69}));
  const auto frame99 =
      makeProtectedFrame(key, dod, 0x33, 0x99, 7, 99, payload({0x63}));
  const auto frame98 =
      makeProtectedFrame(key, dod, 0x33, 0x99, 7, 98, payload({0x62}));
  const auto frame37 =
      makeProtectedFrame(key, dod, 0x33, 0x99, 7, 37, payload({0x25}));
  const auto frame42 =
      makeProtectedFrame(key, dod, 0x33, 0x99, 7, 42, payload({0x2a}));
  const auto frame41 =
      makeProtectedFrame(key, dod, 0x33, 0x99, 7, 41, payload({0x29}));

  CHECK_STATUS(receiver.unprotect(frame100).status, Status::Ok);
  CHECK_STATUS(receiver.unprotect(frame105).status, Status::Ok);
  CHECK_STATUS(receiver.unprotect(frame99).status, Status::Ok);
  CHECK_STATUS(receiver.unprotect(frame98).status, Status::Ok);
  CHECK_STATUS(receiver.unprotect(frame37).status,
               Status::ReplayOutOfWindow);
  CHECK_STATUS(receiver.unprotect(frame100).status, Status::ReplayDetected);
  CHECK_STATUS(receiver.unprotect(frame42).status, Status::Ok);
  CHECK_STATUS(receiver.unprotect(frame41).status, Status::ReplayOutOfWindow);
  CHECK(receiver.replayWindow(0x33, 7)->highest == 105);

  const auto frame200 =
      makeProtectedFrame(key, dod, 0x33, 0x99, 7, 200, payload({0xc8}));
  auto tampered = frame200;
  tampered[15] ^= 0x01;
  CHECK_STATUS(receiver.unprotect(tampered).status,
               Status::AuthenticationFailed);
  CHECK(receiver.replayWindow(0x33, 7)->highest == 105);
  CHECK_STATUS(receiver.unprotect(frame200).status, Status::Ok);
  CHECK(receiver.replayWindow(0x33, 7)->highest == 200);

  CHECK_STATUS(receiver.installActiveTek(0x44, 7, key), Status::Ok);
  const auto other_source =
      makeProtectedFrame(key, dod, 0x44, 0x99, 7, 1, payload({0x01}));
  CHECK_STATUS(receiver.unprotect(other_source).status, Status::Ok);
  CHECK(receiver.replayWindow(0x44, 7)->highest == 1);
  CHECK(receiver.replayWindow(0x33, 7)->highest == 200);
}

void testReinstallationPreservesCountersAndWindows() {
  const std::uint32_t dod = 0x88776655;
  const Key128 key = keyFromHex("606162636465666768696a6b6c6d6e6f");
  SecurityNode sender(dod, 0x12);
  SecurityNode receiver(dod, 0x34);
  CHECK_STATUS(sender.installActiveTek(0x34, 4, key), Status::Ok);
  CHECK_STATUS(receiver.installActiveTek(0x12, 4, key), Status::Ok);

  const auto first = sender.protect(0x34, payload({0x01}));
  CHECK_STATUS(first.status, Status::Ok);
  CHECK_STATUS(receiver.unprotect(first.frame).status, Status::Ok);

  CHECK_STATUS(sender.installActiveTek(0x34, 4, key), Status::Ok);
  const auto second = sender.protect(0x34, payload({0x02}));
  CHECK_STATUS(second.status, Status::Ok);
  CHECK(second.header.fc == 1);

  CHECK_STATUS(receiver.installActiveTek(0x12, 4, key), Status::Ok);
  CHECK_STATUS(receiver.unprotect(first.frame).status, Status::ReplayDetected);
  CHECK_STATUS(receiver.unprotect(second.frame).status, Status::Ok);
}

void testAnomalyBlocking() {
  const std::uint32_t dod = 0x66778899;
  const Key128 key = keyFromHex("404142434445464748494a4b4c4d4e4f");

  {
    SecurityNode receiver(dod, 0x77);
    CHECK_STATUS(receiver.installActiveTek(0x55, 3, key), Status::Ok);
    const auto cross_domain =
        makeProtectedFrame(key, dod + 1U, 0x55, 0x77, 3, 10, payload({0x01}));
    CHECK_STATUS(receiver.unprotect(cross_domain).status,
                 Status::DomainMismatch);
  }

  {
    SecurityNode receiver(dod, 0x77);
    CHECK_STATUS(receiver.installActiveTek(0x55, 3, key), Status::Ok);
    const auto wrong_destination =
        makeProtectedFrame(key, dod, 0x55, 0x78, 3, 10, payload({0x01}));
    CHECK_STATUS(receiver.unprotect(wrong_destination).status,
                 Status::DestinationMismatch);
  }

  {
    SecurityNode receiver(dod, 0x77);
    CHECK_STATUS(receiver.installActiveTek(0x55, 3, key), Status::Ok);
    const auto downgraded = makeProtectedFrame(
        key, dod, 0x55, 0x77, 3, 10, payload({0x01}),
        EncryptionMode::Unencrypted);
    CHECK_STATUS(receiver.unprotect(downgraded).status,
                 Status::EncryptionDowngrade);
  }

  {
    SecurityNode receiver(dod, 0x77);
    CHECK_STATUS(receiver.installActiveTek(0x55, 3, key), Status::Ok);
    auto reserved = makeProtectedFrame(key, dod, 0x55, 0x77, 3, 10,
                                       payload({0x01}));
    reserved[8] |= 0x01;
    CHECK_STATUS(receiver.unprotect(reserved).status, Status::ReservedBitsSet);
  }

  {
    SecurityNode receiver(dod, 0x77);
    CHECK_STATUS(receiver.installActiveTek(0x55, 3, key), Status::Ok);
    auto bad_tag =
        makeProtectedFrame(key, dod, 0x55, 0x77, 3, 10, payload({0x01}));
    bad_tag[15] ^= 0x01;
    CHECK_STATUS(receiver.unprotect(bad_tag).status,
                 Status::AuthenticationFailed);
  }
}

void testFrameCounterExhaustion() {
  const std::uint32_t dod = 0x778899aa;
  const Key128 key = keyFromHex("505152535455565758595a5b5c5d5e5f");
  SecurityNode sender(dod, 0x77);
  SecurityNode receiver(dod, 0x88);
  CHECK_STATUS(sender.installActiveTek(0x88, 9, key), Status::Ok);
  CHECK_STATUS(receiver.installActiveTek(0x77, 9, key), Status::Ok);

  const auto explicit_frame =
      sender.protectWithCounter(0x88, 10, payload({0x0a}));
  CHECK_STATUS(explicit_frame.status, Status::Ok);
  CHECK(explicit_frame.header.fc == 10);
  CHECK_STATUS(sender.protectWithCounter(0x88, 9, payload({0x09})).status,
               Status::CounterRegression);

  const auto automatic = sender.protect(0x88, payload({0x0b}));
  CHECK_STATUS(automatic.status, Status::Ok);
  CHECK(automatic.header.fc == 11);

  const auto maximum =
      sender.protectWithCounter(0x88, ghn::security::kMaxFrameCounter,
                                payload({0xff}));
  CHECK_STATUS(maximum.status, Status::Ok);
  CHECK(maximum.header.fc == ghn::security::kMaxFrameCounter);
  CHECK_STATUS(receiver.unprotect(maximum.frame).status, Status::Ok);

  CHECK_STATUS(sender.protect(0x88, payload({0x00})).status,
               Status::CounterExhausted);
  CHECK_STATUS(
      sender.protectWithCounter(0x88, ghn::security::kMaxFrameCounter,
                                payload({0x00}))
          .status,
      Status::CounterExhausted);
}

}  // namespace

int main() {
  testAes();
  testShaAndHmac();
  testCcmRfc3610Vector1();
  testCcmRoundTripAndTamper();
  testHeaderCodec();
  testKeyRotation();
  testNextKeyOnlyPromotesAfterAuthentication();
  testReplayWindow();
  testReinstallationPreservesCountersAndWindows();
  testAnomalyBlocking();
  testFrameCounterExhaustion();

  std::cout << (checks - failures) << "/" << checks << " checks passed\n";
  return failures == 0 ? 0 : 1;
}
