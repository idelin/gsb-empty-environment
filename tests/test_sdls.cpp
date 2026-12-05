#include "sdls/crypto.hpp"
#include "sdls/secure_frame.hpp"

#include <algorithm>
#include <array>
#include <cctype>
#include <cstdint>
#include <cstring>
#include <iostream>
#include <string>
#include <string_view>
#include <vector>

namespace {

int failures = 0;
int checks = 0;

void check(bool condition, const char* expression, const char* test, int line) {
    ++checks;
    if (!condition) {
        ++failures;
        std::cerr << "[FAIL] " << test << ":" << line << "  " << expression << '\n';
    }
}

#define CHECK(expression) check((expression), #expression, __func__, __LINE__)

std::vector<std::uint8_t> bytes(std::string_view hex_text) {
    std::vector<std::uint8_t> output;
    std::uint8_t high = 0;
    bool have_high = false;
    for (char raw : hex_text) {
        const unsigned char character = static_cast<unsigned char>(raw);
        if (std::isspace(character) != 0) {
            continue;
        }
        const int value = std::isdigit(character) != 0
                              ? character - '0'
                              : std::tolower(character) - 'a' + 10;
        if (value < 0 || value > 15) {
            std::cerr << "[FAIL] invalid hex input\n";
            ++failures;
            return {};
        }
        if (!have_high) {
            high = static_cast<std::uint8_t>(value);
            have_high = true;
        } else {
            output.push_back(static_cast<std::uint8_t>((high << 4U) | static_cast<std::uint8_t>(value)));
            have_high = false;
        }
    }
    if (have_high) {
        std::cerr << "[FAIL] odd number of hex digits\n";
        ++failures;
    }
    return output;
}

std::array<std::uint8_t, 16> keyFromHex(std::string_view text) {
    const auto parsed = bytes(text);
    std::array<std::uint8_t, 16> key{};
    if (parsed.size() != key.size()) {
        std::cerr << "[FAIL] key must contain 16 bytes\n";
        ++failures;
        return key;
    }
    std::copy(parsed.begin(), parsed.end(), key.begin());
    return key;
}

sdls::GcmIv ivFromHex(std::string_view text) {
    const auto parsed = bytes(text);
    sdls::GcmIv iv{};
    if (parsed.size() != iv.size()) {
        std::cerr << "[FAIL] IV must contain 12 bytes\n";
        ++failures;
        return iv;
    }
    std::copy(parsed.begin(), parsed.end(), iv.begin());
    return iv;
}

bool sameHex(const std::vector<std::uint8_t>& actual, std::string_view expected_hex) {
    return actual == bytes(expected_hex);
}

bool sameHex(const std::array<std::uint8_t, 16>& actual, std::string_view expected_hex) {
    const auto expected = bytes(expected_hex);
    return expected.size() == actual.size() &&
           std::equal(actual.begin(), actual.end(), expected.begin());
}

void testAes128() {
    const auto key = keyFromHex("000102030405060708090a0b0c0d0e0f");
    const auto plaintext = bytes("00112233445566778899aabbccddeeff");
    std::uint8_t input[16]{};
    std::uint8_t encrypted[16]{};
    std::uint8_t decrypted[16]{};
    std::copy(plaintext.begin(), plaintext.end(), input);

    sdls::Aes128 aes(key);
    aes.encryptBlock(input, encrypted);
    std::vector<std::uint8_t> ciphertext(encrypted, encrypted + 16);
    CHECK(sameHex(ciphertext, "69c4e0d86a7b0430d8cdb78070b4c55a"));

    aes.decryptBlock(encrypted, decrypted);
    std::vector<std::uint8_t> roundtrip(decrypted, decrypted + 16);
    CHECK(sameHex(roundtrip, "00112233445566778899aabbccddeeff"));
}

void testGcmStandardVectors() {
    const auto zero_key = keyFromHex("00000000000000000000000000000000");
    const sdls::GcmIv zero_iv{};
    std::vector<std::uint8_t> ciphertext;
    sdls::AuthTag tag{};

    CHECK(sdls::Aes128Gcm::encrypt(zero_key, zero_iv, nullptr, 0, nullptr, 0,
                                   ciphertext, tag));
    CHECK(ciphertext.empty());
    CHECK(sameHex(tag, "58e2fccefa7e3061367f1d57a4e7455a"));

    const auto plaintext = bytes("00000000000000000000000000000000");
    CHECK(sdls::Aes128Gcm::encrypt(zero_key, zero_iv, nullptr, 0,
                                   plaintext.data(), plaintext.size(), ciphertext, tag));
    CHECK(sameHex(ciphertext, "0388dace60b6a392f328c2b971b2fe78"));
    CHECK(sameHex(tag, "ab6e47d42cec13bdf53a67b21257bddf"));

    std::vector<std::uint8_t> decrypted;
    CHECK(sdls::Aes128Gcm::decrypt(zero_key, zero_iv, nullptr, 0, ciphertext.data(),
                                   ciphertext.size(), tag, decrypted));
    CHECK(decrypted == plaintext);

    const auto key = keyFromHex("feffe9928665731c6d6a8f9467308308");
    const sdls::GcmIv iv = ivFromHex("cafebabefacedbaddecaf888");
    const auto message = bytes(
        "d9313225f88406e5a55909c5aff5269a"
        "86a7a9531534f7da2e4c303d8a318a72"
        "1c3c0c95956809532fcf0e2449a6b525"
        "b16aedf5aa0de657ba637b391aafd255");
    CHECK(sdls::Aes128Gcm::encrypt(key, iv, nullptr, 0, message.data(), message.size(),
                                   ciphertext, tag));
    CHECK(sameHex(ciphertext,
                  "42831ec2217774244b7221b784d0d49c"
                  "e3aa212f2c02a4e035c17e2329aca12e"
                  "21d514b25466931c7d8f6a5aac84aa05"
                  "1ba30b396a0aac973d58e091473f5985"));
    CHECK(sameHex(tag, "4d5c2af327cd64a62cf35abd2ba6fab4"));

    const auto aad = bytes("feedfacedeadbeeffeedfacedeadbeefabaddad2");
    const auto message_with_aad = bytes(
        "d9313225f88406e5a55909c5aff5269a"
        "86a7a9531534f7da2e4c303d8a318a72"
        "1c3c0c95956809532fcf0e2449a6b525"
        "b16aedf5aa0de657ba637b39");
    CHECK(sdls::Aes128Gcm::encrypt(key, iv, aad.data(), aad.size(),
                                   message_with_aad.data(), message_with_aad.size(),
                                   ciphertext, tag));
    CHECK(sameHex(ciphertext,
                  "42831ec2217774244b7221b784d0d49c"
                  "e3aa212f2c02a4e035c17e2329aca12e"
                  "21d514b25466931c7d8f6a5aac84aa05"
                  "1ba30b396a0aac973d58e091"));
    CHECK(sameHex(tag, "5bc94fbc3221a5db94fae95ae7121a47"));
    CHECK(sdls::Aes128Gcm::decrypt(key, iv, aad.data(), aad.size(),
                                   ciphertext.data(), ciphertext.size(), tag,
                                   decrypted));
    CHECK(decrypted == message_with_aad);
}

void testGcmAuthenticationFailureClearsOutput() {
    const auto key = keyFromHex("feffe9928665731c6d6a8f9467308308");
    const auto iv_bytes = bytes("cafebabefacedbaddecaf888");
    sdls::GcmIv iv{};
    std::copy(iv_bytes.begin(), iv_bytes.end(), iv.begin());
    const auto aad = bytes("feedfacedeadbeeffeedfacedeadbeefabaddad2");
    const auto plaintext = bytes("74657374207061796c6f616420666f722047434d");
    std::vector<std::uint8_t> ciphertext;
    sdls::AuthTag tag{};
    CHECK(sdls::Aes128Gcm::encrypt(key, iv, aad.data(), aad.size(),
                                   plaintext.data(), plaintext.size(), ciphertext, tag));
    tag[0] ^= 0x80U;
    std::vector<std::uint8_t> output(plaintext.size(), 0xAA);
    CHECK(!sdls::Aes128Gcm::decrypt(key, iv, aad.data(), aad.size(), ciphertext.data(),
                                    ciphertext.size(), tag, output));
    CHECK(output.size() == plaintext.size());
    CHECK(std::all_of(output.begin(), output.end(),
                      [](std::uint8_t value) { return value == 0; }));
}

void testCmacStandardVectors() {
    const auto key = keyFromHex("2b7e151628aed2a6abf7158809cf4f3c");
    sdls::AuthTag tag{};

    sdls::Aes128Cmac::compute(key, nullptr, 0, tag);
    CHECK(sameHex(tag, "bb1d6929e95937287fa37d129b756746"));

    const auto message16 = bytes("6bc1bee22e409f96e93d7e117393172a");
    sdls::Aes128Cmac::compute(key, message16.data(), message16.size(), tag);
    CHECK(sameHex(tag, "070a16b46b4d4144f79bdd9dd04a287c"));

    const auto message40 = bytes(
        "6bc1bee22e409f96e93d7e117393172a"
        "ae2d8a571e03ac9c9eb76fac45af8e51"
        "30c81c46a35ce411");
    sdls::Aes128Cmac::compute(key, message40.data(), message40.size(), tag);
    CHECK(sameHex(tag, "dfa66747de9ae63030ca32611497c827"));

    const auto message64 = bytes(
        "6bc1bee22e409f96e93d7e117393172a"
        "ae2d8a571e03ac9c9eb76fac45af8e51"
        "30c81c46a35ce411e5fbc1191a0a52ef"
        "f69f2445df4f9b17ad2b417be66c3710");
    sdls::Aes128Cmac::compute(key, message64.data(), message64.size(), tag);
    CHECK(sameHex(tag, "51f0bebf7e3b9d92fc49741779363cfe"));
}

sdls::PrimaryHeader makeHeader(std::uint16_t scid = 42, std::uint8_t vcid = 3) {
    sdls::PrimaryHeader header;
    header.version = 0;
    header.spacecraft_id = scid;
    header.virtual_channel_id = vcid;
    header.operational_control = 0;
    header.master_channel_frame_count = 0x5A;
    header.virtual_channel_frame_count = 0xA5;
    header.idle_bits = 0xC003;
    return header;
}

sdls::SaConfig makeConfig(std::uint16_t spi,
                          sdls::SecurityMode mode,
                          std::uint16_t scid,
                          std::uint8_t vcid,
                          std::size_t window = 64,
                          std::uint64_t max_frames = UINT64_MAX) {
    sdls::SaConfig config;
    config.spi = spi;
    config.mode = mode;
    config.allowed_channels.push_back({scid, vcid});
    config.replay_window_width = window;
    config.max_frame_count = max_frames;
    config.tx_iv_prefix = {0x01, 0x23, 0x45, 0x67};
    return config;
}

bool createOperationalSa(sdls::SecurityEngine& engine,
                         const sdls::SaConfig& config,
                         const sdls::Aes128Key& key) {
    return engine.createSa(config).ok() &&
           engine.installKey(config.spi, key).ok() &&
           engine.activate(config.spi).ok();
}

void testPrimaryHeaderAndAadMasking() {
    sdls::PrimaryHeader header = makeHeader(0x2A3, 5);
    header.frame_length = 123;
    const auto serialized = sdls::FrameCodec::serializePrimaryHeader(header);
    auto parsed = sdls::FrameCodec::parsePrimaryHeader(serialized.data(), serialized.size());
    CHECK(parsed.ok());
    if (parsed.ok()) {
        CHECK((*parsed).version == header.version);
        CHECK((*parsed).spacecraft_id == header.spacecraft_id);
        CHECK((*parsed).virtual_channel_id == header.virtual_channel_id);
        CHECK((*parsed).frame_length == header.frame_length);
        CHECK((*parsed).master_channel_frame_count == header.master_channel_frame_count);
        CHECK((*parsed).virtual_channel_frame_count == header.virtual_channel_frame_count);
        CHECK((*parsed).idle_bits == header.idle_bits);
    }

    const auto aad_header = sdls::FrameCodec::serializeAadPrimaryHeader(header);
    CHECK(aad_header[2] == 0);
    CHECK(aad_header[3] == 0);
    CHECK(aad_header[6] == 0);
    CHECK(aad_header[7] == 0);
    CHECK(aad_header[0] == serialized[0]);
    CHECK(aad_header[1] == serialized[1]);
    CHECK(aad_header[4] == serialized[4]);
    CHECK(aad_header[5] == serialized[5]);
}

void testAeadRoundTripAndStructuredErrors() {
    const auto key = keyFromHex("00112233445566778899aabbccddeeff");
    sdls::SecurityEngine engine;
    CHECK(createOperationalSa(
        engine, makeConfig(0x1234, sdls::SecurityMode::AuthenticatedEncryption, 42, 3), key));

    const auto plaintext = bytes("74656c656d65747279207061796c6f6164");
    auto protected_frame =
        engine.protect(0x1234, makeHeader(42, 3), plaintext);
    CHECK(protected_frame.ok());
    if (!protected_frame.ok()) {
        return;
    }
    auto parsed = sdls::FrameCodec::parse(*protected_frame,
                                          sdls::SecurityMode::AuthenticatedEncryption);
    CHECK(parsed.ok());
    if (parsed.ok()) {
        CHECK((*parsed).header.spacecraft_id == 42);
        CHECK((*parsed).header.virtual_channel_id == 3);
        CHECK((*parsed).security.spi == 0x1234);
        CHECK((*parsed).security.sequence_number == 1);
        CHECK((*parsed).tag != sdls::AuthTag{});
    }

    auto recovered = engine.unprotect(0x1234, *protected_frame);
    CHECK(recovered.ok());
    if (recovered.ok()) {
        CHECK(*recovered == plaintext);
    }

    auto second_frame = engine.protect(0x1234, makeHeader(42, 3), plaintext);
    CHECK(second_frame.ok());
    if (!second_frame.ok()) {
        return;
    }
    std::vector<std::uint8_t> cleared(plaintext.size(), 0xAA);
    auto tampered = *second_frame;
    tampered.back() ^= 0x01U;
    const auto auth_status = engine.decryptInto(0x1234, tampered, cleared);
    CHECK(auth_status.code == sdls::ErrorCode::AuthenticationFailed);
    CHECK(cleared.size() == plaintext.size());
    CHECK(std::all_of(cleared.begin(), cleared.end(),
                      [](std::uint8_t value) { return value == 0; }));

    auto truncated = *protected_frame;
    truncated.pop_back();
    CHECK(engine.unprotect(0x1234, truncated).status.code ==
          sdls::ErrorCode::TruncatedFrame);

    auto changed_spi = *protected_frame;
    changed_spi[8] ^= 0x01U;
    CHECK(engine.unprotect(0x1234, changed_spi).status.code ==
          sdls::ErrorCode::UnknownSpi);
    CHECK(engine.unprotect(0xFFFF, *protected_frame).status.code ==
          sdls::ErrorCode::UnknownSpi);

    std::vector<std::uint8_t> mode_output;
    CHECK(engine.decryptInto(0x1234, *protected_frame, sdls::SecurityMode::Authentication,
                             mode_output)
              .code == sdls::ErrorCode::SecurityModeMismatch);

    auto wrong_vcid = sdls::FrameCodec::parse(*protected_frame,
                                              sdls::SecurityMode::AuthenticatedEncryption);
    CHECK(wrong_vcid.ok());
    if (wrong_vcid.ok()) {
        (*wrong_vcid).header.virtual_channel_id = 4;
        auto rebuilt = sdls::FrameCodec::assemble(
            (*wrong_vcid).header, (*wrong_vcid).security,
            sdls::SecurityMode::AuthenticatedEncryption,
            (*wrong_vcid).payload, (*wrong_vcid).tag);
        CHECK(rebuilt.ok());
        if (rebuilt.ok()) {
            CHECK(engine.unprotect(0x1234, *rebuilt).status.code ==
                  sdls::ErrorCode::VcidMismatch);
        }
    }

    auto wrong_scid = sdls::FrameCodec::parse(*protected_frame,
                                              sdls::SecurityMode::AuthenticatedEncryption);
    CHECK(wrong_scid.ok());
    if (wrong_scid.ok()) {
        (*wrong_scid).header.spacecraft_id = 43;
        auto rebuilt = sdls::FrameCodec::assemble(
            (*wrong_scid).header, (*wrong_scid).security,
            sdls::SecurityMode::AuthenticatedEncryption,
            (*wrong_scid).payload, (*wrong_scid).tag);
        CHECK(rebuilt.ok());
        if (rebuilt.ok()) {
            CHECK(engine.unprotect(0x1234, *rebuilt).status.code ==
                  sdls::ErrorCode::ScidMismatch);
        }
    }

    sdls::SaConfig forbidden = makeConfig(0x4321, sdls::SecurityMode::EncryptionOnly, 42, 3);
    CHECK(engine.createSa(forbidden).code == sdls::ErrorCode::UnauthenticatedModeForbidden);
}

void testAuthenticationModeAndMaskedHeader() {
    const auto key = keyFromHex("2b7e151628aed2a6abf7158809cf4f3c");
    sdls::SecurityEngine sender;
    sdls::SecurityEngine receiver;
    const auto config = makeConfig(0x2222, sdls::SecurityMode::Authentication, 42, 3);
    CHECK(createOperationalSa(sender, config, key));
    CHECK(createOperationalSa(receiver, config, key));

    const auto plaintext = bytes("636d6163206f6e6c79207061796c6f6164");
    auto protected_frame =
        sender.protectWithSequence(0x2222, makeHeader(42, 3), plaintext, 10);
    CHECK(protected_frame.ok());
    if (!protected_frame.ok()) {
        return;
    }
    auto recovered = receiver.unprotect(0x2222, *protected_frame);
    CHECK(recovered.ok());
    if (recovered.ok()) {
        CHECK(*recovered == plaintext);
    }

    auto second_frame =
        sender.protectWithSequence(0x2222, makeHeader(42, 3), plaintext, 11);
    CHECK(second_frame.ok());
    if (!second_frame.ok()) {
        return;
    }
    std::vector<std::uint8_t> cleared(plaintext.size(), 0xAA);
    auto tampered = *second_frame;
    tampered.back() ^= 0x40U;
    CHECK(receiver.decryptInto(0x2222, tampered, cleared).code ==
          sdls::ErrorCode::AuthenticationFailed);
    CHECK(std::all_of(cleared.begin(), cleared.end(),
                      [](std::uint8_t value) { return value == 0; }));

    auto parsed = sdls::FrameCodec::parse(*second_frame,
                                          sdls::SecurityMode::Authentication);
    CHECK(parsed.ok());
    if (!parsed.ok()) {
        return;
    }
    (*parsed).header.master_channel_frame_count = 0x77;
    (*parsed).header.virtual_channel_frame_count = 0x88;
    (*parsed).header.idle_bits = 0xFFFF;
    auto modified = sdls::FrameCodec::assemble(
        (*parsed).header, (*parsed).security, sdls::SecurityMode::Authentication,
        (*parsed).payload, (*parsed).tag);
    CHECK(modified.ok());
    if (modified.ok()) {
        auto masked_recovered = receiver.unprotect(0x2222, *modified);
        CHECK(masked_recovered.ok());
        if (masked_recovered.ok()) {
            CHECK(*masked_recovered == plaintext);
        }
    }
}

std::vector<std::vector<std::uint8_t>> makeSequenceFrames(
    sdls::SecurityEngine& sender,
    std::uint16_t spi,
    std::uint64_t first,
    std::uint64_t last) {
    std::vector<std::vector<std::uint8_t>> frames;
    for (std::uint64_t sequence = first; sequence <= last; ++sequence) {
        auto frame = sender.protectWithSequence(
            spi, makeHeader(), bytes("7265706c61792077696e646f77207061796c6f6164"),
            sequence);
        CHECK(frame.ok());
        if (frame.ok()) {
            frames.push_back(*frame);
        }
    }
    return frames;
}

void testReplayWindowOrderingAndBoundaries() {
    const auto key = keyFromHex("00112233445566778899aabbccddeeff");
    sdls::SecurityEngine sender;
    sdls::SecurityEngine receiver;
    const auto config =
        makeConfig(0x3333, sdls::SecurityMode::Authentication, 42, 3, 4);
    CHECK(createOperationalSa(sender, config, key));
    CHECK(createOperationalSa(receiver, config, key));
    auto frames = makeSequenceFrames(sender, 0x3333, 9, 14);
    CHECK(frames.size() == 6);
    if (frames.size() != 6) {
        return;
    }

    CHECK(receiver.unprotect(0x3333, frames[3]).ok());
    CHECK(receiver.unprotect(0x3333, frames[1]).ok());
    CHECK(receiver.unprotect(0x3333, frames[2]).ok());
    CHECK(receiver.unprotect(0x3333, frames[0]).ok());
    CHECK(receiver.unprotect(0x3333, frames[1]).status.code ==
          sdls::ErrorCode::ReplayDuplicate);

    CHECK(receiver.unprotect(0x3333, frames[4]).ok());
    CHECK(receiver.unprotect(0x3333, frames[0]).status.code ==
          sdls::ErrorCode::ReplayExpired);

    CHECK(receiver.unprotect(0x3333, frames[5]).ok());
    CHECK(receiver.unprotect(0x3333, frames[0]).status.code ==
          sdls::ErrorCode::ReplayExpired);

    auto snapshot = receiver.inspectSa(0x3333);
    CHECK(snapshot.has_value());
    if (snapshot.has_value()) {
        CHECK((*snapshot).has_received);
        CHECK((*snapshot).highest_authenticated_sequence == 14);
    }
}

void testReplayWindowWidthOne() {
    const auto key = keyFromHex("00112233445566778899aabbccddeeff");
    sdls::SecurityEngine sender;
    sdls::SecurityEngine receiver;
    const auto config =
        makeConfig(0x4444, sdls::SecurityMode::Authentication, 42, 3, 1);
    CHECK(createOperationalSa(sender, config, key));
    CHECK(createOperationalSa(receiver, config, key));
    auto frames = makeSequenceFrames(sender, 0x4444, 4, 5);
    CHECK(frames.size() == 2);
    if (frames.size() != 2) {
        return;
    }
    CHECK(receiver.unprotect(0x4444, frames[1]).ok());
    CHECK(receiver.unprotect(0x4444, frames[1]).status.code ==
          sdls::ErrorCode::ReplayDuplicate);
    CHECK(receiver.unprotect(0x4444, frames[0]).status.code ==
          sdls::ErrorCode::ReplayExpired);

    sdls::SaConfig max_window =
        makeConfig(0x5555, sdls::SecurityMode::Authentication, 42, 3, 1024);
    CHECK(sender.createSa(max_window).ok());
    sdls::SaConfig too_wide = max_window;
    too_wide.spi = 0x5556;
    too_wide.replay_window_width = 1025;
    CHECK(sender.createSa(too_wide).code == sdls::ErrorCode::InvalidArgument);
    sdls::SaConfig zero_width = max_window;
    zero_width.spi = 0x5557;
    zero_width.replay_window_width = 0;
    CHECK(sender.createSa(zero_width).code == sdls::ErrorCode::InvalidArgument);
}

void testAuthenticationFailureDoesNotAdvanceWindow() {
    const auto key = keyFromHex("00112233445566778899aabbccddeeff");
    sdls::SecurityEngine sender;
    sdls::SecurityEngine receiver;
    const auto config =
        makeConfig(0x6666, sdls::SecurityMode::AuthenticatedEncryption, 42, 3, 4);
    CHECK(createOperationalSa(sender, config, key));
    CHECK(createOperationalSa(receiver, config, key));
    auto frames = makeSequenceFrames(sender, 0x6666, 20, 22);
    CHECK(frames.size() == 3);
    if (frames.size() != 3) {
        return;
    }
    CHECK(receiver.unprotect(0x6666, frames[0]).ok());

    auto forged = frames[1];
    forged.back() ^= 0x01U;
    std::vector<std::uint8_t> cleared(32, 0xAA);
    CHECK(receiver.decryptInto(0x6666, forged, cleared).code ==
          sdls::ErrorCode::AuthenticationFailed);
    CHECK(std::all_of(cleared.begin(), cleared.end(),
                      [](std::uint8_t value) { return value == 0; }));

    auto before = receiver.inspectSa(0x6666);
    CHECK(before.has_value());
    if (before.has_value()) {
        CHECK((*before).highest_authenticated_sequence == 20);
    }

    CHECK(receiver.unprotect(0x6666, frames[1]).ok());
    auto after = receiver.inspectSa(0x6666);
    CHECK(after.has_value());
    if (after.has_value()) {
        CHECK((*after).highest_authenticated_sequence == 21);
    }
}

void testSequenceExhaustionAndNoWrap() {
    const auto key = keyFromHex("00112233445566778899aabbccddeeff");
    sdls::SecurityEngine engine;
    const auto config =
        makeConfig(0x7777, sdls::SecurityMode::Authentication, 42, 3, 64, 5);
    CHECK(createOperationalSa(engine, config, key));
    for (std::uint64_t sequence = 0; sequence < 5; ++sequence) {
        CHECK(engine.protectWithSequence(0x7777, makeHeader(),
                                         bytes("73657175656e63652074657374"),
                                         sequence)
                  .ok());
    }
    CHECK(engine.protectWithSequence(0x7777, makeHeader(),
                                     bytes("73657175656e63652074657374"), 5)
              .status.code == sdls::ErrorCode::SequenceExhausted);
    CHECK(engine.protectWithSequence(0x7777, makeHeader(),
                                     bytes("73657175656e63652074657374"), 4)
              .status.code == sdls::ErrorCode::SequenceReuse);

    sdls::SaConfig auto_config =
        makeConfig(0x7778, sdls::SecurityMode::Authentication, 42, 3, 64, 2);
    CHECK(createOperationalSa(engine, auto_config, key));
    CHECK(engine.protect(0x7778, makeHeader(), bytes("6175746f")).ok());
    CHECK(engine.protect(0x7778, makeHeader(), bytes("6175746f")).status.code ==
          sdls::ErrorCode::SequenceExhausted);

    sdls::SaConfig wrap_config =
        makeConfig(0x7779, sdls::SecurityMode::Authentication, 42, 3, 64, UINT64_MAX);
    CHECK(createOperationalSa(engine, wrap_config, key));
    CHECK(engine.protectWithSequence(0x7779, makeHeader(), bytes("6e6f2077726170"),
                                     UINT64_MAX - 1)
              .ok());
    CHECK(engine.protect(0x7779, makeHeader(), bytes("6e6f2077726170")).status.code ==
          sdls::ErrorCode::SequenceExhausted);
    CHECK(engine.protectWithSequence(0x7779, makeHeader(), bytes("6e6f2077726170"),
                                     UINT64_MAX)
              .status.code == sdls::ErrorCode::SequenceExhausted);
}

void testReceiveSequenceThreshold() {
    const auto key = keyFromHex("00112233445566778899aabbccddeeff");
    sdls::SecurityEngine sender;
    sdls::SecurityEngine receiver;
    auto sender_config =
        makeConfig(0x777A, sdls::SecurityMode::Authentication, 42, 3, 64, 100);
    auto receiver_config = sender_config;
    receiver_config.max_frame_count = 5;
    CHECK(createOperationalSa(sender, sender_config, key));
    CHECK(createOperationalSa(receiver, receiver_config, key));

    auto frames = makeSequenceFrames(sender, 0x777A, 0, 5);
    CHECK(frames.size() == 6);
    if (frames.size() != 6) {
        return;
    }
    CHECK(receiver.unprotect(0x777A, frames[4]).ok());
    CHECK(receiver.unprotect(0x777A, frames[5]).status.code ==
          sdls::ErrorCode::SequenceExhausted);
    auto snapshot = receiver.inspectSa(0x777A);
    CHECK(snapshot.has_value());
    if (snapshot.has_value()) {
        CHECK((*snapshot).highest_authenticated_sequence == 4);
    }
}

void testLifecycleStateMachine() {
    const auto key = keyFromHex("00112233445566778899aabbccddeeff");
    sdls::SecurityEngine engine;
    const auto config = makeConfig(0x8888, sdls::SecurityMode::Authentication, 42, 3);
    CHECK(engine.createSa(config).ok());

    auto snapshot = engine.inspectSa(0x8888);
    CHECK(snapshot.has_value());
    if (snapshot.has_value()) {
        CHECK((*snapshot).state == sdls::SaState::Unkeyed);
    }
    CHECK(engine.protect(0x8888, makeHeader(), bytes("626f6479")).status.code ==
          sdls::ErrorCode::SaNotOperational);
    CHECK(engine.activate(0x8888).code == sdls::ErrorCode::InvalidStateTransition);

    CHECK(engine.installKey(0x8888, key).ok());
    snapshot = engine.inspectSa(0x8888);
    CHECK(snapshot.has_value() && (*snapshot).state == sdls::SaState::Keyed);
    CHECK(engine.protect(0x8888, makeHeader(), bytes("626f6479")).status.code ==
          sdls::ErrorCode::SaNotOperational);
    CHECK(engine.installKey(0x8888, key).code ==
          sdls::ErrorCode::InvalidStateTransition);

    CHECK(engine.activate(0x8888).ok());
    snapshot = engine.inspectSa(0x8888);
    CHECK(snapshot.has_value() && (*snapshot).state == sdls::SaState::Operational);
    CHECK(engine.protect(0x8888, makeHeader(), bytes("626f6479")).ok());
    CHECK(engine.activate(0x8888).code == sdls::ErrorCode::InvalidStateTransition);

    CHECK(engine.expire(0x8888).ok());
    snapshot = engine.inspectSa(0x8888);
    CHECK(snapshot.has_value() && (*snapshot).state == sdls::SaState::Expired);
    CHECK(engine.protect(0x8888, makeHeader(), bytes("626f6479")).status.code ==
          sdls::ErrorCode::SaNotOperational);
    CHECK(engine.installKey(0x8888, key).code ==
          sdls::ErrorCode::InvalidStateTransition);
    CHECK(engine.activate(0x8888).code == sdls::ErrorCode::InvalidStateTransition);
    CHECK(engine.expire(0x8888).ok());
    CHECK(engine.deleteSa(0x8888).ok());
    CHECK(!engine.inspectSa(0x8888).has_value());
    CHECK(engine.createSa(config).ok());

    sdls::SaConfig unkeyed_expire = makeConfig(0x8889,
                                               sdls::SecurityMode::Authentication, 42, 3);
    CHECK(engine.createSa(unkeyed_expire).ok());
    CHECK(engine.expire(0x8889).ok());
    CHECK(engine.inspectSa(0x8889).has_value() &&
          (*engine.inspectSa(0x8889)).state == sdls::SaState::Expired);

    sdls::SaConfig keyed_expire = makeConfig(0x888A,
                                             sdls::SecurityMode::Authentication, 42, 3);
    CHECK(engine.createSa(keyed_expire).ok());
    CHECK(engine.installKey(0x888A, key).ok());
    CHECK(engine.expire(0x888A).ok());
    CHECK(engine.inspectSa(0x888A).has_value() &&
          (*engine.inspectSa(0x888A)).state == sdls::SaState::Expired);
}

void testRekeyAndRetirement() {
    const auto old_key = keyFromHex("00112233445566778899aabbccddeeff");
    const auto new_key = keyFromHex("ffeeddccbbaa99887766554433221100");
    sdls::SecurityEngine engine;
    const auto old_config =
        makeConfig(0x9999, sdls::SecurityMode::AuthenticatedEncryption, 42, 3);
    CHECK(createOperationalSa(engine, old_config, old_key));
    auto old_frame = engine.protect(0x9999, makeHeader(), bytes("6f6c64206672616d65"));
    CHECK(old_frame.ok());

    CHECK(engine.rekey(0x9999, 0x999A, new_key).ok());
    CHECK(engine.rekey(0x9999, 0x999B, old_key).code ==
          sdls::ErrorCode::InvalidArgument);
    auto old_snapshot = engine.inspectSa(0x9999);
    auto new_snapshot = engine.inspectSa(0x999A);
    CHECK(old_snapshot.has_value() &&
          (*old_snapshot).state == sdls::SaState::Operational);
    CHECK(new_snapshot.has_value() &&
          (*new_snapshot).state == sdls::SaState::Operational);

    CHECK(engine.unprotect(0x9999, *old_frame).ok());
    auto old_frame2 = engine.protect(0x9999, makeHeader(), bytes("6f6c64206672616d6532"));
    CHECK(old_frame2.ok());
    auto new_frame = engine.protect(0x999A, makeHeader(), bytes("6e6577206672616d65"));
    CHECK(new_frame.ok());
    if (!new_frame.ok()) {
        return;
    }
    auto new_sn = engine.inspectSa(0x999A);
    CHECK(new_sn.has_value() && (*new_sn).has_transmitted);
    if (new_sn.has_value()) {
        CHECK((*new_sn).highest_transmitted_sequence > 0);
    }
    CHECK(engine.unprotect(0x999A, *new_frame).ok());

    CHECK(engine.expire(0x9999).ok());
    CHECK(engine.unprotect(0x9999, *old_frame2).status.code ==
          sdls::ErrorCode::SaNotOperational);
    CHECK(engine.unprotect(0x9999, *old_frame).status.code ==
          sdls::ErrorCode::SaNotOperational);
    CHECK(engine.deleteSa(0x999A).ok());
    CHECK(engine.unprotect(0x999A, *new_frame).status.code ==
          sdls::ErrorCode::UnknownSpi);

    sdls::SecurityEngine staged;
    const auto staged_key = keyFromHex("0123456789abcdef0123456789abcdef");
    const auto staged_new_key = keyFromHex("f0e1d2c3b4a5968778695a4b3c2d1e0f");
    const auto staged_config =
        makeConfig(0xAAAA, sdls::SecurityMode::Authentication, 42, 3);
    CHECK(createOperationalSa(staged, staged_config, staged_key));
    CHECK(staged.rekey(0xAAAA, 0xAAAB, staged_new_key, false).ok());
    auto staged_snapshot = staged.inspectSa(0xAAAB);
    CHECK(staged_snapshot.has_value() && (*staged_snapshot).state == sdls::SaState::Keyed);
    CHECK(staged.activate(0xAAAB).ok());
}

void testFrameLengthValidation() {
    const auto key = keyFromHex("00112233445566778899aabbccddeeff");
    sdls::SecurityEngine engine;
    CHECK(createOperationalSa(
        engine, makeConfig(0xAAAA, sdls::SecurityMode::AuthenticatedEncryption, 42, 3), key));
    auto protected_frame =
        engine.protect(0xAAAA, makeHeader(), bytes("6c656e677468"));
    CHECK(protected_frame.ok());
    if (!protected_frame.ok()) {
        return;
    }

    std::vector<std::uint8_t> too_short(37, 0);
    too_short[4] = 0;
    too_short[5] = 37;
    CHECK(sdls::FrameCodec::parse(too_short,
                                  sdls::SecurityMode::AuthenticatedEncryption)
              .status.code == sdls::ErrorCode::TruncatedFrame);

    auto wrong_length = *protected_frame;
    wrong_length[4] = static_cast<std::uint8_t>((wrong_length.size() - 1) >> 8U);
    wrong_length[5] = static_cast<std::uint8_t>(wrong_length.size() - 1);
    CHECK(sdls::FrameCodec::parse(wrong_length,
                                  sdls::SecurityMode::AuthenticatedEncryption)
              .status.code == sdls::ErrorCode::FrameLengthMismatch);
}

} // namespace

int main() {
    testAes128();
    testGcmStandardVectors();
    testGcmAuthenticationFailureClearsOutput();
    testCmacStandardVectors();
    testPrimaryHeaderAndAadMasking();
    testAeadRoundTripAndStructuredErrors();
    testAuthenticationModeAndMaskedHeader();
    testReplayWindowOrderingAndBoundaries();
    testReplayWindowWidthOne();
    testAuthenticationFailureDoesNotAdvanceWindow();
    testSequenceExhaustionAndNoWrap();
    testReceiveSequenceThreshold();
    testLifecycleStateMachine();
    testRekeyAndRetirement();
    testFrameLengthValidation();

    std::cout << checks << " checks executed\n";
    if (failures == 0) {
        std::cout << "ALL TESTS PASSED\n";
        return 0;
    }
    std::cerr << failures << " checks failed\n";
    return 1;
}
