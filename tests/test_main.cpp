#include "felica/card.hpp"
#include "felica/crypto.hpp"
#include "felica/frames.hpp"
#include "felica/reader.hpp"
#include "felica/service_code.hpp"

#include <cctype>
#include <cstdlib>
#include <exception>
#include <iostream>
#include <map>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

namespace {

class TestFailure : public std::runtime_error {
public:
    using std::runtime_error::runtime_error;
};

void check(bool condition, const char* expression, const char* file, int line) {
    if (!condition) {
        throw TestFailure(std::string(file) + ":" + std::to_string(line) +
                          ": check failed: " + expression);
    }
}

#define CHECK(expression) check((expression), #expression, __FILE__, __LINE__)

template <std::size_t N>
std::array<felica::Byte, N> hexArray(const std::string& text) {
    std::string compact;
    for (char ch : text) {
        if (std::isxdigit(static_cast<unsigned char>(ch)) != 0) {
            compact.push_back(ch);
        }
    }
    if (compact.size() != N * 2) {
        throw TestFailure("invalid hex length");
    }

    std::array<felica::Byte, N> out{};
    for (std::size_t i = 0; i < N; ++i) {
        out[i] = static_cast<felica::Byte>(
            std::stoul(compact.substr(i * 2, 2), nullptr, 16));
    }
    return out;
}

std::vector<felica::Byte> hexVector(const std::string& text) {
    std::string compact;
    for (char ch : text) {
        if (std::isxdigit(static_cast<unsigned char>(ch)) != 0) {
            compact.push_back(ch);
        }
    }
    if (compact.size() % 2 != 0) {
        throw TestFailure("invalid hex length");
    }

    std::vector<felica::Byte> out;
    out.reserve(compact.size() / 2);
    for (std::size_t i = 0; i < compact.size(); i += 2) {
        out.push_back(static_cast<felica::Byte>(
            std::stoul(compact.substr(i, 2), nullptr, 16)));
    }
    return out;
}

felica::Key testKey() {
    return hexArray<16>("2b7e151628aed2a6abf7158809cf4f3c");
}

felica::Idm testIdm() {
    return hexArray<8>("0102030405060708");
}

felica::Challenge challenge(std::uint8_t seed) {
    felica::Challenge value{};
    for (std::size_t i = 0; i < value.size(); ++i) {
        value[i] = static_cast<felica::Byte>(seed + i);
    }
    return value;
}

felica::Block dataBlock(std::uint8_t seed) {
    felica::Block value{};
    for (std::size_t i = 0; i < value.size(); ++i) {
        value[i] = static_cast<felica::Byte>(seed + i * 3);
    }
    return value;
}

felica::CardEmulator::ServiceRecord service(
    std::uint16_t code,
    std::uint8_t seed,
    std::initializer_list<std::uint16_t> blocks) {
    felica::CardEmulator::ServiceRecord record;
    record.service_code = code;
    for (std::uint16_t block : blocks) {
        record.blocks.emplace(block, dataBlock(static_cast<std::uint8_t>(seed + block)));
    }
    return record;
}

felica::CardEmulator makeCard(std::uint32_t initial_wcnt = 0) {
    felica::CardEmulator::Config config;
    config.idm = testIdm();
    config.master_key = testKey();
    config.initial_wcnt = initial_wcnt;
    config.failure_threshold = 3;
    config.timeout_ms = 1000;
    config.services.push_back(service(0x0008, 0x10, {0x0000, 0x0001}));
    config.services.push_back(service(0x000A, 0x20, {0x0000}));
    config.services.push_back(service(0x000C, 0x30, {0x0000}));
    config.services.push_back(service(0x0014, 0x40, {0x0000}));
    return felica::CardEmulator(std::move(config));
}

felica::ReaderSecurityModule makeReader(std::uint32_t initial_wcnt = 0) {
    felica::ReaderSecurityModule::Config config;
    config.master_key = testKey();
    config.initial_wcnt = initial_wcnt;
    config.failure_threshold = 3;
    config.timeout_ms = 1000;
    return felica::ReaderSecurityModule(config);
}

template <typename Frame>
Frame wireRoundTrip(const Frame& frame) {
    const std::vector<felica::Byte> bytes = frame.encode();
    CHECK(!bytes.empty());
    Frame decoded{};
    CHECK(Frame::decode(bytes, decoded));
    return decoded;
}

struct HandshakeTranscript {
    felica::Authentication1 auth1;
    felica::Authentication1Response auth1_response;
    felica::Authentication2 auth2;
    felica::Authentication2Response auth2_response;
};

HandshakeTranscript handshake(felica::ReaderSecurityModule& reader,
                              felica::CardEmulator& card,
                              const std::vector<std::uint16_t>& services,
                              std::uint64_t now_ms,
                              std::uint8_t challenge_seed = 1) {
    HandshakeTranscript transcript;
    CHECK(reader.beginAuthentication(testIdm(),
                                     {0x0001},
                                     services,
                                     challenge(challenge_seed),
                                     challenge(static_cast<std::uint8_t>(
                                         challenge_seed + 32)),
                                     now_ms,
                                     transcript.auth1)
              .ok());
    transcript.auth1 = wireRoundTrip(transcript.auth1);

    auto card_auth1 = card.processAuthentication1(transcript.auth1, now_ms);
    CHECK(card_auth1.ok());
    transcript.auth1_response = wireRoundTrip(card_auth1.frame);

    CHECK(reader.processAuthentication1Response(transcript.auth1_response, now_ms).ok());
    CHECK(reader.state() == felica::ReaderSecurityModule::State::Auth1Sent);
    CHECK(!reader.isAuthenticated());

    CHECK(reader.buildAuthentication2(now_ms, transcript.auth2).ok());
    transcript.auth2 = wireRoundTrip(transcript.auth2);

    auto card_auth2 = card.processAuthentication2(transcript.auth2, now_ms);
    CHECK(card_auth2.ok());
    transcript.auth2_response = wireRoundTrip(card_auth2.frame);

    CHECK(reader.processAuthentication2Response(transcript.auth2_response, now_ms).ok());
    CHECK(reader.isAuthenticated());
    CHECK(card.isAuthenticated());
    return transcript;
}

void testAesAndCbc() {
    const felica::Key key =
        hexArray<16>("000102030405060708090a0b0c0d0e0f");
    const felica::Block plaintext = hexArray<16>("00112233445566778899aabbccddeeff");
    const felica::Block expected_cipher =
        hexArray<16>("69c4e0d86a7b0430d8cdb78070b4c55a");

    felica::Aes128 aes(key);
    CHECK(felica::constantTimeEqual(aes.encryptBlock(plaintext), expected_cipher));
    CHECK(felica::constantTimeEqual(aes.decryptBlock(expected_cipher), plaintext));

    const felica::Key cbc_key = testKey();
    const felica::Block iv = hexArray<16>("000102030405060708090a0b0c0d0e0f");
    const std::vector<felica::Byte> cbc_plain = hexVector(
        "6bc1bee22e409f96e93d7e117393172a"
        "ae2d8a571e03ac9c9eb76fac45af8e51"
        "30c81c46a35ce411e5fbc1191a0a52ef"
        "f69f2445df4f9b17ad2b417be66c3710");
    const std::vector<felica::Byte> cbc_cipher = hexVector(
        "7649abac8119b246cee98e9b12e9197d"
        "5086cb9b507219ee95db113a917678b2"
        "73bed6b8e3c1743b7116e69e22229516"
        "3ff1caa1681fac09120eca307586e1a7");

    CHECK(felica::aes128CbcEncryptExact(cbc_key, iv, cbc_plain) == cbc_cipher);
    CHECK(felica::aes128CbcDecryptExact(cbc_key, iv, cbc_cipher) == cbc_plain);

    const auto padded = felica::aes128CbcEncryptPkcs7(cbc_key, iv, {0x01, 0x02, 0x03});
    CHECK(felica::aes128CbcDecryptPkcs7(cbc_key, iv, padded) ==
          std::vector<felica::Byte>({0x01, 0x02, 0x03}));
}

void testCmacVectors() {
    const felica::Key key = testKey();
    CHECK(felica::constantTimeEqual(
        felica::aes128Cmac(key, std::vector<felica::Byte>{}),
        hexArray<16>("bb1d6929e95937287fa37d129b756746")));

    const auto message16 = hexVector("6bc1bee22e409f96e93d7e117393172a");
    CHECK(felica::constantTimeEqual(
        felica::aes128Cmac(key, message16),
        hexArray<16>("070a16b46b4d4144f79bdd9dd04a287c")));
    CHECK(felica::constantTimeEqual(
        felica::aes128CmacTruncated8(key, message16),
        hexArray<8>("070a16b46b4d4144")));

    const auto message40 = hexVector(
        "6bc1bee22e409f96e93d7e117393172a"
        "ae2d8a571e03ac9c9eb76fac45af8e51"
        "30c81c46a35ce411");
    CHECK(felica::constantTimeEqual(
        felica::aes128Cmac(key, message40),
        hexArray<16>("dfa66747de9ae63030ca32611497c827")));

    const auto message64 = hexVector(
        "6bc1bee22e409f96e93d7e117393172a"
        "ae2d8a571e03ac9c9eb76fac45af8e51"
        "30c81c46a35ce411e5fbc1191a0a52ef"
        "f69f2445df4f9b17ad2b417be66c3710");
    CHECK(felica::constantTimeEqual(
        felica::aes128Cmac(key, message64),
        hexArray<16>("51f0bebf7e3b9d92fc49741779363cfe")));
}

void testServiceCodePolicy() {
    CHECK(felica::ServiceCode{0x0008}.kind() == felica::ServiceKind::ReadWrite);
    CHECK(felica::ServiceCode{0x0008}.canRead());
    CHECK(felica::ServiceCode{0x0008}.canWrite());
    CHECK(felica::ServiceCode{0x0009}.kind() == felica::ServiceKind::ReadWrite);
    CHECK(felica::ServiceCode{0x000A}.kind() == felica::ServiceKind::ReadOnly);
    CHECK(felica::ServiceCode{0x000A}.canRead());
    CHECK(!felica::ServiceCode{0x000A}.canWrite());
    CHECK(felica::ServiceCode{0x000C}.kind() ==
          felica::ServiceKind::AuthenticatedWrite);
    CHECK(felica::ServiceCode{0x000C}.canWrite());
    CHECK(felica::ServiceCode{0x0014}.kind() == felica::ServiceKind::Decrement);
    CHECK(felica::ServiceCode{0x0014}.canDecrement());
    CHECK(felica::ServiceCode{0x0000}.kind() == felica::ServiceKind::Invalid);
    CHECK(felica::ServiceCode{0xFFFF}.kind() == felica::ServiceKind::Invalid);
}

void testFrameCodec() {
    felica::PollingRequest polling;
    polling.system_code = 0x1234;
    polling.request_code = 0x01;
    polling.time_slot = 0x08;
    const auto polling_bytes = polling.encode();
    CHECK(polling_bytes.size() == 5);
    CHECK(polling_bytes[1] == 0x12 && polling_bytes[2] == 0x34);
    CHECK(wireRoundTrip(polling).system_code == 0x1234);

    felica::PollingResponse polling_response;
    polling_response.idm = testIdm();
    polling_response.pmm = hexArray<8>("505356595c5f6265");
    polling_response.request_data = 0xAABB;
    const auto response_bytes = polling_response.encode();
    CHECK(response_bytes.size() == 19);
    CHECK(response_bytes[17] == 0xAA && response_bytes[18] == 0xBB);
    CHECK(wireRoundTrip(polling_response).request_data == 0xAABB);

    felica::Authentication1 auth1;
    auth1.idm = testIdm();
    auth1.node_codes = {0x0001, 0x0002};
    auth1.service_codes = {0x0008, 0x000A};
    auth1.m1c = challenge(1);
    auth1.m2c = challenge(101);
    const auto auth1_bytes = auth1.encode();
    CHECK(auth1_bytes.size() == 43 + 2 * 2 + 2 * 2);
    CHECK(auth1_bytes[9] == 0x02 && auth1_bytes[10] == 0x02);
    CHECK(auth1_bytes[11] == 0x00 && auth1_bytes[12] == 0x01);
    const auto auth1_decoded = wireRoundTrip(auth1);
    CHECK(auth1_decoded.service_codes == auth1.service_codes);
    CHECK(felica::constantTimeEqual(auth1_decoded.m1c, auth1.m1c));

    felica::ReadWithMAC read;
    read.idm = testIdm();
    read.service_code = 0x0008;
    read.block_numbers = {0x0000, 0x0001};
    read.wcnt = 0x010203;
    read.mac = hexArray<8>("0102030405060708");
    CHECK(wireRoundTrip(read).wcnt == 0x010203);

    felica::WriteWithMAC write;
    write.idm = testIdm();
    write.service_code = 0x0008;
    write.block_number = 0x0001;
    write.wcnt = 0x112233;
    write.data = dataBlock(7);
    write.mac = hexArray<8>("1112131415161718");
    CHECK(wireRoundTrip(write).block_number == 0x0001);

    felica::ReadWithMACResponse read_response;
    read_response.status = 0;
    read_response.idm = testIdm();
    read_response.service_code = 0x0008;
    read_response.block_numbers = {0x0000};
    read_response.wcnt = 4;
    read_response.data = {dataBlock(10)};
    read_response.mac = hexArray<8>("0102030405060708");
    CHECK(wireRoundTrip(read_response).data.size() == 1);

    felica::WriteWithMACResponse write_response;
    write_response.status = 0;
    write_response.idm = testIdm();
    write_response.service_code = 0x0008;
    write_response.block_number = 0x0001;
    write_response.wcnt = 5;
    write_response.mac = hexArray<8>("0102030405060708");
    CHECK(wireRoundTrip(write_response).wcnt == 5);

    std::vector<felica::Byte> malformed = write.encode();
    malformed.pop_back();
    felica::WriteWithMAC parsed_write{};
    CHECK(!felica::WriteWithMAC::decode(malformed, parsed_write));
    malformed = read.encode();
    malformed[0] = 0xFF;
    felica::ReadWithMAC parsed_read{};
    CHECK(!felica::ReadWithMAC::decode(malformed, parsed_read));
}

void testTwoStepHandshakeAndReadWrite() {
    felica::ReaderSecurityModule reader = makeReader();
    felica::CardEmulator card = makeCard();

    CHECK(reader.state() == felica::ReaderSecurityModule::State::Idle);
    felica::ReadWithMAC unavailable;
    CHECK(reader.buildReadWithMAC(0x0008, {0x0000}, 10, unavailable).code ==
          felica::ErrorCode::NotAuthenticated);

    handshake(reader, card, {0x0008, 0x000A, 0x000C, 0x0014}, 10);

    std::vector<felica::Block> read_data;
    felica::ReadWithMAC read;
    CHECK(reader.buildReadWithMAC(0x0008, {0x0000, 0x0001}, 11, read).ok());
    read = wireRoundTrip(read);
    auto card_read = card.processReadWithMAC(read, 11);
    CHECK(card_read.ok());
    CHECK(reader.processReadWithMACResponse(wireRoundTrip(card_read.frame),
                                            11,
                                            read_data)
              .ok());
    CHECK(read_data.size() == 2);
    CHECK(felica::constantTimeEqual(read_data[0], dataBlock(0x10)));
    CHECK(felica::constantTimeEqual(read_data[1], dataBlock(0x11)));

    const felica::Block new_data = dataBlock(0x77);
    felica::WriteWithMAC write;
    CHECK(reader.buildWriteWithMAC(0x0008, 0x0001, new_data, 12, write).ok());
    write = wireRoundTrip(write);
    auto card_write = card.processWriteWithMAC(write, 12);
    CHECK(card_write.ok());
    CHECK(reader.processWriteWithMACResponse(wireRoundTrip(card_write.frame), 12).ok());
    CHECK(card.writeCounter() == 1);
    CHECK(reader.localWriteCounter() == 1);
    CHECK(felica::constantTimeEqual(*card.findBlock(0x0008, 0x0001), new_data));
}

void testReflectionIsRejected() {
    felica::ReaderSecurityModule reader = makeReader();
    felica::CardEmulator card = makeCard();
    const HandshakeTranscript first = handshake(reader, card, {0x0008}, 20, 3);

    felica::ReaderSecurityModule replay_reader = makeReader();
    felica::Authentication1 fresh_auth1;
    CHECK(replay_reader.beginAuthentication(testIdm(),
                                            {0x0001},
                                            {0x0008},
                                            challenge(90),
                                            challenge(120),
                                            20,
                                            fresh_auth1)
              .ok());
    CHECK(replay_reader.processAuthentication1Response(first.auth1_response, 20).code !=
          felica::ErrorCode::Ok);
    CHECK(!replay_reader.isAuthenticated());

    card.reset();
    felica::ReaderSecurityModule tamper_reader = makeReader();
    felica::Authentication1 tamper_auth1;
    CHECK(tamper_reader.beginAuthentication(testIdm(),
                                            first.auth1.node_codes,
                                            first.auth1.service_codes,
                                            first.auth1.m1c,
                                            first.auth1.m2c,
                                            21,
                                            tamper_auth1)
              .ok());
    auto fresh_card_auth1 = card.processAuthentication1(tamper_auth1, 21);
    CHECK(fresh_card_auth1.ok());
    auto tampered_m3r = fresh_card_auth1.frame;
    tampered_m3r.m3r_encrypted[0] ^= 0x01;
    CHECK(tamper_reader.processAuthentication1Response(tampered_m3r, 21).code !=
          felica::ErrorCode::Ok);
    CHECK(!tamper_reader.isAuthenticated());

    card.reset();
    auto reflected_auth1 = card.processAuthentication1(fresh_auth1, 21);
    CHECK(reflected_auth1.ok());
    felica::Authentication2 reflected;
    reflected.m3c_encrypted = first.auth1_response.m2r_encrypted;
    const auto reflected_status = card.processAuthentication2(reflected, 21);
    CHECK(reflected_status.status.code != felica::ErrorCode::Ok);
    CHECK(!card.isAuthenticated());
}

void testServiceAuthorizationAndWritePolicy() {
    felica::ReaderSecurityModule reader = makeReader();
    felica::CardEmulator card = makeCard();
    handshake(reader, card, {0x0008, 0x000A, 0x000C, 0x0014}, 30);

    felica::ReadWithMAC read;
    CHECK(reader.buildReadWithMAC(0x0009, {0x0000}, 31, read).code ==
          felica::ErrorCode::ServiceNotAuthorized);
    CHECK(reader.buildReadWithMAC(0x000C, {0x0000}, 31, read).code ==
          felica::ErrorCode::ServiceNotReadable);

    felica::WriteWithMAC write;
    CHECK(reader.buildWriteWithMAC(0x000A, 0x0000, dataBlock(1), 31, write).code ==
          felica::ErrorCode::ServiceReadOnly);
    CHECK(reader.buildWriteWithMAC(0x0014, 0x0000, dataBlock(1), 31, write).code ==
          felica::ErrorCode::DecrementOnly);
    CHECK(reader.buildWriteWithMAC(0x0009, 0x0000, dataBlock(1), 31, write).code ==
          felica::ErrorCode::ServiceNotAuthorized);
    CHECK(reader.buildWriteWithMAC(0x000C, 0x0000, dataBlock(1), 31, write).ok());
    CHECK(reader.hasPendingOperation());
}

void testWcntReplaySkipAndMacBinding() {
    {
        felica::ReaderSecurityModule reader = makeReader();
        felica::CardEmulator card = makeCard();
        handshake(reader, card, {0x0008}, 40);

        felica::WriteWithMAC first;
        CHECK(reader.buildWriteWithMAC(0x0008, 0x0000, dataBlock(1), 41, first).ok());
        auto accepted = card.processWriteWithMAC(first, 41);
        CHECK(accepted.ok());
        CHECK(reader.processWriteWithMACResponse(accepted.frame, 41).ok());

        auto replayed = card.processWriteWithMAC(first, 42);
        CHECK(replayed.status.code == felica::ErrorCode::WcntReplay);
        CHECK(replayed.frame.status ==
              felica::cardStatusByte(felica::CardStatus::WcntReplay));
        CHECK(card.writeCounter() == 1);
    }

    {
        felica::ReaderSecurityModule reader = makeReader(0);
        felica::CardEmulator card = makeCard(1);
        handshake(reader, card, {0x0008}, 50);

        felica::WriteWithMAC replay;
        CHECK(reader.buildWriteWithMAC(0x0008, 0x0000, dataBlock(2), 51, replay).ok());
        auto replay_result = card.processWriteWithMAC(replay, 51);
        CHECK(replay_result.status.code == felica::ErrorCode::WcntReplay);
        CHECK(card.writeCounter() == 1);
    }

    {
        felica::ReaderSecurityModule reader = makeReader(2);
        felica::CardEmulator card = makeCard(1);
        handshake(reader, card, {0x0008}, 60);

        felica::WriteWithMAC skip;
        CHECK(reader.buildWriteWithMAC(0x0008, 0x0000, dataBlock(3), 61, skip).ok());
        auto skip_result = card.processWriteWithMAC(skip, 61);
        CHECK(skip_result.status.code == felica::ErrorCode::WcntSkip);
        CHECK(card.writeCounter() == 1);
    }

    {
        felica::ReaderSecurityModule reader = makeReader();
        felica::CardEmulator card = makeCard();
        handshake(reader, card, {0x0008}, 70);

        felica::WriteWithMAC tampered;
        CHECK(reader.buildWriteWithMAC(0x0008, 0x0000, dataBlock(4), 71, tampered).ok());
        tampered.data[15] ^= 0x01;
        const auto result = card.processWriteWithMAC(tampered, 71);
        CHECK(result.status.code == felica::ErrorCode::MacMismatch);
        CHECK(card.writeCounter() == 0);
        CHECK(felica::constantTimeEqual(*card.findBlock(0x0008, 0x0000),
                                        dataBlock(0x10)));
    }
}

void testWcntExhaustion() {
    {
        felica::ReaderSecurityModule reader =
            makeReader(felica::kWcntExhausted);
        felica::CardEmulator card = makeCard(felica::kWcntExhausted);
        handshake(reader, card, {0x0008}, 80);

        felica::WriteWithMAC write;
        CHECK(reader.buildWriteWithMAC(0x0008, 0x0000, dataBlock(1), 81, write).code ==
              felica::ErrorCode::WcntExhausted);
        CHECK(reader.writeCounterExhausted());
        CHECK(card.writeCounterExhausted());
        CHECK(card.writeCounter() == felica::kWcntExhausted);
    }

    {
        felica::ReaderSecurityModule reader =
            makeReader(felica::kWcntExhausted - 1);
        felica::CardEmulator card = makeCard(felica::kWcntExhausted - 1);
        handshake(reader, card, {0x0008}, 90);

        felica::WriteWithMAC last;
        CHECK(reader.buildWriteWithMAC(0x0008, 0x0000, dataBlock(9), 91, last).ok());
        const auto result = card.processWriteWithMAC(last, 91);
        CHECK(result.ok());
        CHECK(card.writeCounter() == felica::kWcntExhausted);
        CHECK(card.writeCounterExhausted());
        CHECK(reader.processWriteWithMACResponse(result.frame, 91).ok());

        felica::WriteWithMAC after;
        CHECK(reader.buildWriteWithMAC(0x0008, 0x0000, dataBlock(10), 92, after).code ==
              felica::ErrorCode::WcntExhausted);
    }
}

void testConsecutiveFailuresAndTimeouts() {
    {
        felica::ReaderSecurityModule reader = makeReader();
        felica::Authentication1 auth1;
        CHECK(reader.beginAuthentication(testIdm(),
                                          {0x0001},
                                          {0x0008},
                                          challenge(1),
                                          challenge(2),
                                          100,
                                          auth1)
                  .ok());

        felica::Authentication1Response bad;
        for (unsigned attempt = 0; attempt < 3; ++attempt) {
            CHECK(reader.processAuthentication1Response(bad, 101).code !=
                  felica::ErrorCode::Ok);
        }
        CHECK(reader.state() == felica::ReaderSecurityModule::State::Idle);
        CHECK(!reader.sessionKeysPresent());
        CHECK(reader.sessionKeysZeroed());
    }

    {
        felica::ReaderSecurityModule reader = makeReader();
        felica::Authentication1 auth1;
        CHECK(reader.beginAuthentication(testIdm(),
                                          {0x0001},
                                          {0x0008},
                                          challenge(3),
                                          challenge(4),
                                          200,
                                          auth1)
                  .ok());
        CHECK(reader.tick(1201).code == felica::ErrorCode::Timeout);
        CHECK(reader.state() == felica::ReaderSecurityModule::State::Idle);
        CHECK(reader.sessionKeysZeroed());
    }

    {
        felica::ReaderSecurityModule reader = makeReader();
        felica::CardEmulator card = makeCard();
        handshake(reader, card, {0x0008}, 300);
        CHECK(reader.isAuthenticated());

        felica::Authentication1 other;
        CHECK(reader.beginAuthentication(hexArray<8>("1112131415161718"),
                                          {0x0001},
                                          {0x0008},
                                          301,
                                          other)
                  .code == felica::ErrorCode::IdmMismatch);
        CHECK(reader.state() == felica::ReaderSecurityModule::State::Idle);
        CHECK(reader.sessionKeysZeroed());
    }
}

void testMacFailure() {
    felica::ReaderSecurityModule reader = makeReader();
    felica::CardEmulator card = makeCard();
    handshake(reader, card, {0x0008}, 400);

    felica::ReadWithMAC read;
    CHECK(reader.buildReadWithMAC(0x0008, {0x0000}, 401, read).ok());
    auto card_result = card.processReadWithMAC(read, 401);
    CHECK(card_result.ok());
    auto tampered = card_result.frame;
    tampered.mac[0] ^= 0x01;
    std::vector<felica::Block> data;
    CHECK(reader.processReadWithMACResponse(tampered, 401, data).code ==
          felica::ErrorCode::MacMismatch);

    felica::WriteWithMAC write;
    CHECK(reader.buildWriteWithMAC(0x0008, 0x0000, dataBlock(2), 402, write).ok());
    write.mac[7] ^= 0x80;
    const auto rejected = card.processWriteWithMAC(write, 402);
    CHECK(rejected.status.code == felica::ErrorCode::MacMismatch);
    CHECK(card.writeCounter() == 0);
}

void runTest(const std::string& name, void (*test)()) {
    try {
        test();
        std::cout << "[PASS] " << name << '\n';
    } catch (const std::exception& exception) {
        std::cout << "[FAIL] " << name << ": " << exception.what() << '\n';
        std::exit(1);
    }
}

}  // namespace

int main() {
    runTest("AES-128 CBC", testAesAndCbc);
    runTest("AES-128 CMAC", testCmacVectors);
    runTest("ServiceCode policy", testServiceCodePolicy);
    runTest("Big-endian frame codec", testFrameCodec);
    runTest("Two-step handshake and MAC I/O", testTwoStepHandshakeAndReadWrite);
    runTest("Reflection rejection", testReflectionIsRejected);
    runTest("Service authorization and write policy",
            testServiceAuthorizationAndWritePolicy);
    runTest("WCNT replay, skip and MAC binding", testWcntReplaySkipAndMacBinding);
    runTest("WCNT exhaustion lock", testWcntExhaustion);
    runTest("Consecutive failures, timeout and IDm change",
            testConsecutiveFailuresAndTimeouts);
    runTest("MAC failures", testMacFailure);
    std::cout << "All tests passed\n";
    return 0;
}
