// SecOC C++17 verification library — comprehensive zero-dependency unit tests.
//
// Covers:
//   * non-byte-aligned bit unpacking (both bit orders, hand-computed vectors)
//   * config file parsing / fail-closed validation
//   * AES-128-CMAC RFC 4493 known-answer vectors
//   * truncated MAC bitwise comparison (top AuthInfoTxLength bits)
//   * Message Counter low-wrap carry reconstruction (incl. Reset segment boundary)
//   * VerifyAttempts hard cap and MaxDelta backward probing
//   * forged high-FV frames never pollute committed state / no permanent desync
//   * stale Trip / stale Reset Sync Message rejection
//   * replay high-water gate, 64-byte CAN-FD limit, callback error contract

#include "secoc/aes_cmac.hpp"
#include "secoc/frame_codec.hpp"
#include "secoc/receiver.hpp"

#include <cstdlib>
#include <cstring>
#include <fstream>
#include <string>
#include <vector>

using namespace secoc;

namespace {

int g_testsRun = 0;
int g_checks = 0;
int g_failures = 0;

#define CHECK(condition)                                                                          \
    do {                                                                                          \
        ++g_checks;                                                                               \
        if (!(condition)) {                                                                      \
            ++g_failures;                                                                         \
            std::printf("  CHECK FAILED %s:%d: %s\n", __FILE__, __LINE__, #condition);           \
        }                                                                                         \
    } while (0)

#define CHECK_EQ(actual, expected)                                                                 \
    do {                                                                                          \
        auto checkActual_ = (actual);                                                             \
        auto checkExpected_ = (expected);                                                         \
        ++g_checks;                                                                               \
        if (!(checkActual_ == checkExpected_)) {                                                  \
            ++g_failures;                                                                         \
            std::printf("  CHECK_EQ FAILED %s:%d: %s = %llu, expected %llu\n", __FILE__,          \
                        __LINE__, #actual,                                                         \
                        static_cast<unsigned long long>(checkActual_),                            \
                        static_cast<unsigned long long>(checkExpected_));                          \
        }                                                                                         \
    } while (0)

#define CHECK_MSG(condition, message)                                                             \
    do {                                                                                          \
        ++g_checks;                                                                               \
        if (!(condition)) {                                                                      \
            ++g_failures;                                                                         \
            std::printf("  CHECK FAILED %s:%d: %s (%s)\n", __FILE__, __LINE__, #condition,        \
                        (message).c_str());                                                       \
        }                                                                                         \
    } while (0)

#define RUN_TEST(function)                                                                         \
    do {                                                                                          \
        std::printf("[RUN] %s\n", #function);                                                     \
        ++g_testsRun;                                                                             \
        function();                                                                               \
    } while (0)

const uint8_t kAesKey[16] = {0x2b, 0x7e, 0x15, 0x16, 0x28, 0xae, 0xd2, 0xa6,
                             0xab, 0xf7, 0x15, 0x88, 0x09, 0xcf, 0x4f, 0x3c};
const uint8_t kWrongKey[16] = {0x00, 0x01, 0x02, 0x03, 0x04, 0x05, 0x06, 0x07,
                               0x08, 0x09, 0x0a, 0x0b, 0x0c, 0x0d, 0x0e, 0x0f};

struct CountingCmacContext {
    uint64_t calls = 0;
};

bool countingAesCmacCallback(const uint8_t* key, size_t keyLen, const uint8_t* message,
                             size_t messageLen, uint8_t* macOut, size_t macOutLen,
                             void* userContext) {
    auto* counter = static_cast<CountingCmacContext*>(userContext);
    if (counter != nullptr) {
        ++counter->calls;
    }
    return secoc::aes::aesCmac128Callback(key, keyLen, message, messageLen, macOut, macOutLen,
                                         nullptr);
}

bool failingCmacCallback(const uint8_t*, size_t, const uint8_t*, size_t, uint8_t*, size_t,
                         void* userContext) {
    auto* counter = static_cast<CountingCmacContext*>(userContext);
    if (counter != nullptr) {
        ++counter->calls;
    }
    return false;
}

DataIdConfig makeConfig(uint16_t dataId, BitOrder order, unsigned payloadBits,
                        unsigned fvBits, unsigned macBits, unsigned tripBits,
                        unsigned resetBits, unsigned messageBits, unsigned attempts = 8,
                        unsigned maxDelta = 8, bool replayGate = true) {
    DataIdConfig config;
    config.dataId = dataId;
    config.bitOrder = order;
    config.payloadBits = payloadBits;
    config.freshnessValueTxLength = fvBits;
    config.authInfoTxLength = macBits;
    config.tripCounterBits = tripBits;
    config.resetCounterBits = resetBits;
    config.messageCounterBits = messageBits;
    config.verifyAttempts = attempts;
    config.maxDelta = maxDelta;
    config.cmacFullLength = 16;
    config.replayGate = replayGate;
    std::string error;
    CHECK(config.validate(error));
    return config;
}

SecOcConfig storeWith(const DataIdConfig& config) {
    SecOcConfig store;
    std::string error;
    CHECK(store.add(config, error));
    return store;
}

SecOcReceiver makeAesReceiver(const SecOcConfig& store, CountingCmacContext* counter = nullptr) {
    SecOcReceiver receiver(store);
    if (counter != nullptr) {
        receiver.setCmacCallback(countingAesCmacCallback, counter, kAesKey, sizeof(kAesKey));
    } else {
        receiver.setCmacCallback(secoc::aes::aesCmac128Callback, nullptr, kAesKey,
                                 sizeof(kAesKey));
    }
    return receiver;
}

std::vector<uint8_t> makePayload(const std::initializer_list<uint8_t> bytes) {
    return std::vector<uint8_t>(bytes.begin(), bytes.end());
}

std::vector<uint8_t> buildAesFrame(const DataIdConfig& config,
                                   const std::vector<uint8_t>& payload,
                                   unsigned payloadBits, uint64_t fullFv,
                                   const uint8_t* key = kAesKey) {
    const BitSequence sequence =
        makePayloadSequence(payload.data(), payload.size(), payloadBits);
    std::string error;
    std::vector<uint8_t> frame =
        buildSecuredFrame(config, sequence, fullFv, secoc::aes::aesCmac128Callback, nullptr,
                          key, 16, error);
    CHECK_MSG(error.empty(), error);
    return frame;
}

void flipStreamBit(std::vector<uint8_t>& frame, BitOrder order, size_t bitPosition) {
    size_t byteIndex = 0;
    uint8_t mask = 0;
    streamLocation(order, bitPosition, byteIndex, mask);
    CHECK(byteIndex < frame.size());
    frame[byteIndex] ^= mask;
}

bool hexStringEquals(const uint8_t* data, const char* hex) {
    const size_t length = std::strlen(hex) / 2;
    uint8_t expected[64] = {};
    for (size_t i = 0; i < length; ++i) {
        char token[3] = {hex[2 * i], hex[2 * i + 1], '\0'};
        expected[i] = static_cast<uint8_t>(std::strtoul(token, nullptr, 16));
    }
    return std::memcmp(data, expected, length) == 0;
}

std::string findExampleConfigPath() {
    if (const char* envPath = std::getenv("SECOC_CONFIG")) {
        if (std::ifstream(envPath).good()) {
            return envPath;
        }
    }
#ifdef SECOC_SOURCE_DIR
    std::string cmakePath = std::string(SECOC_SOURCE_DIR) + "/config/secoc_example.conf";
    if (std::ifstream(cmakePath).good()) {
        return cmakePath;
    }
#endif
    const char* candidates[] = {"config/secoc_example.conf",
                                 "../config/secoc_example.conf",
                                 "../../config/secoc_example.conf"};
    for (const char* candidate : candidates) {
        if (std::ifstream(candidate).good()) {
            return candidate;
        }
    }
    return {};
}

} // namespace

// ---------------------------------------------------------------------------
// 1. Bit-level unpacking: hand-computed vectors for both bit orders.
// ---------------------------------------------------------------------------

static void test_bitreader_big_endian_hand_vectors() {
    const uint8_t bytes[2] = {0xD6, 0xB2}; // 11010110 10110010
    BitReader reader(bytes, sizeof(bytes), BitOrder::BigEndian);

    uint64_t value = 0;
    CHECK(reader.readU64(0, 8, value));
    CHECK_EQ(value, 0xD6u);

    // Bits at stream positions 3..7 of byte0: 1,0,1,1,0 -> MSB-first 0b10110 = 22.
    CHECK(reader.readU64(3, 5, value));
    CHECK_EQ(value, 22u);

    // Positions 6,7 (byte0 bits 1,0 = 1,0) + positions 8..11 (byte1 bits7..4
    // of 0xB2 = 1,0,1,1): sequence 101011 = 43.
    CHECK(reader.readU64(6, 6, value));
    CHECK_EQ(value, 43u);

    // Non-byte-aligned 12-bit field spanning both bytes at offset 4.
    CHECK(reader.readU64(4, 12, value));
    // positions 4..7: byte0 bits 4..0? compute: p4..7 -> bits (0xD6 masks
    // 0x10,0x08,0x04,0x02,0x01 at p3..7); offset4 len12 uses p4..15.
    // Expected integer assembled MSB-first from the known bit stream; assert
    // the round-trip writer reproduces the same value.
    uint64_t expected = 0;
    {
        uint8_t rebuilt[2] = {0, 0};
        BitWriter writer(rebuilt, sizeof(rebuilt), BitOrder::BigEndian);
        CHECK(writer.writeU64(4, 12, value));
        BitReader verify(rebuilt, sizeof(rebuilt), BitOrder::BigEndian);
        CHECK(verify.readU64(4, 12, expected));
        CHECK_EQ(expected, value);
    }

    // Out-of-bounds field must fail.
    CHECK(!reader.readU64(14, 4, value));
    CHECK(!reader.readU64(0, 0, value));
    CHECK(!reader.readU64(0, 65, value));
}

static void test_bitreader_little_endian_hand_vectors() {
    const uint8_t bytes[2] = {0xD6, 0xB2};
    BitReader reader(bytes, sizeof(bytes), BitOrder::LittleEndian);

    uint64_t value = 0;
    CHECK(reader.readU64(0, 8, value));
    CHECK_EQ(value, 0xD6u); // full byte read LSB-first reconstructs the byte

    // offset 3, len 5: stream bits map to byte0 bits 3..7 = 0,1,0,1,1 and are
    // assembled with the first stream bit as value bit 0 -> 26.
    CHECK(reader.readU64(3, 5, value));
    CHECK_EQ(value, 26u);

    // offset 6, len 6: byte0 bits 6,7 = 1,1; byte1 bits 0..3 of 0xB2 = 0,1,0,0.
    // Assembled LSB-first: 1 + 2 + 8 = 11.
    CHECK(reader.readU64(6, 6, value));
    CHECK_EQ(value, 11u);

    // Cross-byte 12-bit field at offset 5 in a 3-byte window round-trips.
    const uint8_t crossBytes[3] = {0xD6, 0xB2, 0x00};
    BitReader crossReader(crossBytes, sizeof(crossBytes), BitOrder::LittleEndian);
    CHECK(crossReader.readU64(5, 12, value));
    uint8_t rebuilt[3] = {0, 0, 0};
    BitWriter writer(rebuilt, sizeof(rebuilt), BitOrder::LittleEndian);
    CHECK(writer.writeU64(5, 12, value));
    BitReader verify(rebuilt, sizeof(rebuilt), BitOrder::LittleEndian);
    uint64_t expected = 0;
    CHECK(verify.readU64(5, 12, expected));
    CHECK_EQ(expected, value);

    CHECK(!reader.readU64(15, 4, value)); // offset 15 + 4 > 16 bits
}

static void test_bitstream_sequence_roundtrip_both_orders() {
    for (BitOrder order : {BitOrder::BigEndian, BitOrder::LittleEndian}) {
        const unsigned lengths[] = {1, 7, 8, 9, 12, 16, 24, 32, 40, 64};
        for (unsigned length : lengths) {
            for (unsigned offset : {0u, 1u, 3u, 7u, 11u}) {
                const size_t bufferBytes = (offset + length + 7) / 8 + 1;
                std::vector<uint8_t> buffer(bufferBytes, 0);
                BitWriter writer(buffer.data(), buffer.size(), order);
                uint64_t pattern = 0;
                for (unsigned k = 0; k < length && k < 64; ++k) {
                    pattern = (pattern << 1) | static_cast<uint64_t>((k * 37 + 11) & 1);
                }
                CHECK(writer.writeU64(offset, length > 64 ? 64 : length, pattern));
                BitReader reader(buffer.data(), buffer.size(), order);
                uint64_t readBack = 0;
                CHECK(reader.readU64(offset, length > 64 ? 64 : length, readBack));
                CHECK_EQ(readBack, pattern);
            }
        }
    }
}

// ---------------------------------------------------------------------------
// 2. Exact non-byte-aligned Secured I-PDU layout, hand-computed wire bytes.
// ---------------------------------------------------------------------------

static void test_big_endian_layout_hand_computed_bytes() {
    const DataIdConfig config =
        makeConfig(0x0123, BitOrder::BigEndian, 40, 12, 24, 8, 8, 48);
    const std::vector<uint8_t> payload = {0xDE, 0xAD, 0xBE, 0xEF, 0x42};
    const BitSequence sequence = makePayloadSequence(payload.data(), payload.size(), 40);

    std::string error;
    std::vector<uint8_t> frame =
        packSecuredFrame(config, sequence, 0xABC, 0x123456, error);
    CHECK_MSG(error.empty(), error);

    // Derived by hand from the bit packing rules:
    //   payload            : DE AD BE EF 42
    //   TFV 0xABC @bit 40  : AB in byte5, high nibble C in byte6
    //   MAC 0x123456 @bit52: low nibble 1 of byte6, then 23 45, high nibble
    //                        6 in byte9; byte9 low nibble is zero padding.
    const std::vector<uint8_t> expected = {0xDE, 0xAD, 0xBE, 0xEF, 0x42,
                                           0xAB, 0xC1, 0x23, 0x45, 0x60};
    CHECK_EQ(frame.size(), expected.size());
    CHECK(std::memcmp(frame.data(), expected.data(), expected.size()) == 0);

    ExtractedFrame extracted;
    CHECK(extractSecuredFrame(config, frame.data(), frame.size(), extracted));
    CHECK(extracted.ok);
    CHECK_EQ(extracted.payload.bitLen, 40u);
    CHECK(std::memcmp(extracted.payload.bytes.data(), payload.data(), 5) == 0);
    CHECK_EQ(extracted.truncatedFv, 0xABCu);
    CHECK_EQ(extracted.truncatedFvBits, 12u);
    CHECK_EQ(extracted.truncatedMac, 0x123456u);
    CHECK_EQ(extracted.truncatedMacBits, 24u);
}

static void test_little_endian_layout_odd_bit_length_padding() {
    const DataIdConfig config =
        makeConfig(0x0200, BitOrder::LittleEndian, 37, 16, 32, 8, 8, 48);
    const std::vector<uint8_t> payload = {0x12, 0x34, 0x56, 0x78, 0x9A};
    const BitSequence sequence = makePayloadSequence(payload.data(), payload.size(), 37);

    std::string error;
    std::vector<uint8_t> frame =
        packSecuredFrame(config, sequence, 0x1234, 0xABCDEF01u, error);
    CHECK_MSG(error.empty(), error);
    CHECK_EQ(frame.size(), 11u); // (37 + 16 + 32) = 85 bits -> 11 bytes

    ExtractedFrame extracted;
    CHECK(extractSecuredFrame(config, frame.data(), frame.size(), extracted));
    CHECK_EQ(extracted.payload.bitLen, 37u);
    // Canonical MSB-first representation keeps the first 37 payload bits; the
    // fifth packed byte holds the top 5 bits of 0x9A (10011) -> 0x98.
    const uint8_t expectedPayload[5] = {0x12, 0x34, 0x56, 0x78, 0x98};
    CHECK(std::memcmp(extracted.payload.bytes.data(), expectedPayload, 5) == 0);
    CHECK_EQ(extracted.truncatedFv, 0x1234u);
    CHECK_EQ(extracted.truncatedMac, 0xABCDEF01u);

    // Byte-aligned classic layout with the LittleEndian convention.
    const DataIdConfig aligned =
        makeConfig(0x0201, BitOrder::LittleEndian, 56, 8, 32, 8, 16, 40);
    const std::vector<uint8_t> payload7 = {0x01, 0x02, 0x03, 0x04, 0x05, 0x06, 0x07};
    const BitSequence seq7 = makePayloadSequence(payload7.data(), payload7.size(), 56);
    std::vector<uint8_t> frame2 = packSecuredFrame(aligned, seq7, 0x5A, 0x11223344u, error);
    CHECK_MSG(error.empty(), error);
    CHECK_EQ(frame2.size(), 12u); // 56 + 8 + 32 = 96 bits
    ExtractedFrame ext2;
    CHECK(extractSecuredFrame(aligned, frame2.data(), frame2.size(), ext2));
    CHECK_EQ(ext2.truncatedFv, 0x5Au);
    CHECK_EQ(ext2.truncatedMac, 0x11223344u);
    CHECK(std::memcmp(ext2.payload.bytes.data(), payload7.data(), 7) == 0);
}

static void test_extraction_bounds_and_canfd_limit() {
    const DataIdConfig config = makeConfig(0x0300, BitOrder::BigEndian, 48, 12, 24, 16, 16, 32);
    const std::vector<uint8_t> payload(6, 0x55);
    std::string error;
    std::vector<uint8_t> frame =
        buildAesFrame(config, payload, 48, FvSegments::from(config).make(1, 2, 3));
    CHECK(!frame.empty());

    std::vector<uint8_t> shortFrame(frame.begin(), frame.end() - 1);
    ExtractedFrame extracted;
    CHECK(!extractSecuredFrame(config, shortFrame.data(), shortFrame.size(), extracted));

    CHECK(!extractSecuredFrame(config, frame.data(), 0, extracted));
    std::vector<uint8_t> tooLong(65, 0);
    CHECK(!extractSecuredFrame(config, tooLong.data(), tooLong.size(), extracted));
}

// ---------------------------------------------------------------------------
// 3. Configuration file parser and fail-closed validation.
// ---------------------------------------------------------------------------

static void test_config_parser() {
    const std::string text = R"(
# example SecOC configuration
[DataId 0x0100]
BitOrder = BigEndian
PayloadBits = 48
AuthInfoTxLength = 24
FreshnessValueTxLength = 12
TripCounterBits = 16
ResetCounterBits = 16
MessageCounterBits = 32
VerifyAttempts = 8
MaxDelta = 8

[DataId=512]
BitOrder: LittleEndian
PayloadBits: 37
AuthInfoTxLength: 32
FreshnessValueTxLength: 16
TripCounterBits: 8
ResetCounterBits: 8
MessageCounterBits: 48
VerifyAttempts: 6
MaxDelta: 4
ReplayGate: false
)";
    SecOcConfig config;
    std::string error;
    CHECK(parseSecOcConfigText(text, config, error));
    if (!error.empty()) {
        std::printf("    parse error: %s\n", error.c_str());
    }
    CHECK_EQ(config.size(), 2u);

    const DataIdConfig* first = config.find(0x0100);
    CHECK(first != nullptr);
    if (first) {
        CHECK(first->bitOrder == BitOrder::BigEndian);
        CHECK_EQ(first->payloadBits, 48u);
        CHECK_EQ(first->authInfoTxLength, 24u);
        CHECK_EQ(first->freshnessValueTxLength, 12u);
        CHECK_EQ(first->tripCounterBits + first->resetCounterBits + first->messageCounterBits, 64u);
        CHECK(first->replayGate);
    }
    const DataIdConfig* second = config.find(512);
    CHECK(second != nullptr);
    if (second) {
        CHECK(second->bitOrder == BitOrder::LittleEndian);
        CHECK_EQ(second->payloadBits, 37u);
        CHECK_EQ(second->verifyAttempts, 6u);
        CHECK(!second->replayGate);
    }

    auto expectParseFailure = [](const std::string& badText) {
        SecOcConfig bad;
        std::string badError;
        CHECK(!parseSecOcConfigText(badText, bad, badError));
        CHECK(!badError.empty());
    };

    expectParseFailure("[DataId 1]\nBitOrder = Weird\nPayloadBits = 8\n");
    expectParseFailure("[DataId 1]\nTripCounterBits = 10\nResetCounterBits = 10\n"
                       "MessageCounterBits = 10\nPayloadBits = 8\n");
    expectParseFailure("[DataId 1]\nUnknownKey = 1\n");
    expectParseFailure("PayloadBits = 8\n");
    expectParseFailure("[DataId 1]\nPayloadBits = 500\nFreshnessValueTxLength = 12\n"
                       "AuthInfoTxLength = 24\nTripCounterBits = 8\nResetCounterBits = 8\n"
                       "MessageCounterBits = 48\n");
    expectParseFailure("[DataId 1]\nPayloadBits = 8\n"
                       "[DataId 1]\nPayloadBits = 8\n");
}

static void test_example_config_file_loads() {
    const std::string path = findExampleConfigPath();
    CHECK(!path.empty());
    if (path.empty()) {
        return;
    }
    SecOcConfig config;
    std::string error;
    CHECK(config.loadFile(path, error));
    if (!error.empty()) {
        std::printf("    load error (%s): %s\n", path.c_str(), error.c_str());
    }
    CHECK_EQ(config.size(), 3u);
    CHECK(config.find(0x0100) != nullptr);
    CHECK(config.find(0x0200) != nullptr);
    CHECK(config.find(0x0300) != nullptr);
    const DataIdConfig* le = config.find(0x0200);
    CHECK(le != nullptr && le->bitOrder == BitOrder::LittleEndian);
    const DataIdConfig* classic = config.find(0x0300);
    CHECK(classic != nullptr && classic->freshnessValueTxLength == 8);
}

// ---------------------------------------------------------------------------
// 4. AES-128-CMAC known-answer validation.
// ---------------------------------------------------------------------------

static void test_aes_cmac_rfc4493_vectors() {
    const uint8_t aesKey[16] = {0x00, 0x01, 0x02, 0x03, 0x04, 0x05, 0x06, 0x07,
                                0x08, 0x09, 0x0a, 0x0b, 0x0c, 0x0d, 0x0e, 0x0f};
    const uint8_t plaintext[16] = {0x00, 0x11, 0x22, 0x33, 0x44, 0x55, 0x66, 0x77,
                                   0x88, 0x99, 0xaa, 0xbb, 0xcc, 0xdd, 0xee, 0xff};
    secoc::aes::Aes128 aes(aesKey);
    uint8_t cipher[16];
    aes.encryptBlock(plaintext, cipher);
    CHECK(hexStringEquals(cipher, "69c4e0d86a7b0430d8cdb78070b4c55a"));

    uint8_t mac[16];
    secoc::aes::cmacAes128(kAesKey, nullptr, 0, mac);
    CHECK(hexStringEquals(mac, "bb1d6929e95937287fa37d129b756746"));

    const uint8_t message16[16] = {0x6b, 0xc1, 0xbe, 0xe2, 0x2e, 0x40, 0x9f, 0x96,
                                   0xe9, 0x3d, 0x7e, 0x11, 0x73, 0x93, 0x17, 0x2a};
    secoc::aes::cmacAes128(kAesKey, message16, sizeof(message16), mac);
    CHECK(hexStringEquals(mac, "070a16b46b4d4144f79bdd9dd04a287c"));

    // 40-byte RFC 4493 vector (two full blocks + partial final block).
    const uint8_t message40[40] = {
        0x6b, 0xc1, 0xbe, 0xe2, 0x2e, 0x40, 0x9f, 0x96, 0xe9, 0x3d, 0x7e, 0x11, 0x73, 0x93, 0x17, 0x2a,
        0xae, 0x2d, 0x8a, 0x57, 0x1e, 0x03, 0xac, 0x9c, 0x9e, 0xb7, 0x6f, 0xac, 0x45, 0xaf, 0x8e, 0x51,
        0x30, 0xc8, 0x1c, 0x46, 0xa3, 0x5c, 0xe4, 0x11};
    secoc::aes::cmacAes128(kAesKey, message40, sizeof(message40), mac);
    std::printf("    CMAC(40) = ");
    for (uint8_t byte : mac) {
        std::printf("%02x", byte);
    }
    std::printf("\n");
    CHECK(hexStringEquals(mac, "dfa66747de9ae63030ca32611497c827"));

    // RFC 4493 Example 4: 64-byte message (four full blocks, K1 path).
    const uint8_t message64[64] = {
        0x6b, 0xc1, 0xbe, 0xe2, 0x2e, 0x40, 0x9f, 0x96, 0xe9, 0x3d, 0x7e, 0x11, 0x73, 0x93, 0x17, 0x2a,
        0xae, 0x2d, 0x8a, 0x57, 0x1e, 0x03, 0xac, 0x9c, 0x9e, 0xb7, 0x6f, 0xac, 0x45, 0xaf, 0x8e, 0x51,
        0x30, 0xc8, 0x1c, 0x46, 0xa3, 0x5c, 0xe4, 0x11, 0xe5, 0xfb, 0xc1, 0x19, 0x1a, 0x0a, 0x52, 0xef,
        0xf6, 0x9f, 0x24, 0x45, 0xdf, 0x4f, 0x9b, 0x17, 0xad, 0x2b, 0x41, 0x7b, 0xe6, 0x6c, 0x37, 0x10};
    secoc::aes::cmacAes128(kAesKey, message64, sizeof(message64), mac);
    CHECK(hexStringEquals(mac, "51f0bebf7e3b9d92fc49741779363cfe"));
}

// ---------------------------------------------------------------------------
// 5. Truncated MAC bitwise comparison semantics.
// ---------------------------------------------------------------------------

static void test_truncated_mac_top_bits() {
    const uint8_t macA[16] = {0x12, 0x34, 0x56, 0xAA, 0x00};
    const uint8_t macB[16] = {0x12, 0x34, 0x56, 0x00, 0x00};
    const uint8_t macC[16] = {0x12, 0x34, 0x57, 0xFF, 0xFF};
    uint64_t tagA = 0;
    uint64_t tagB = 0;
    uint64_t tagC = 0;
    CHECK(topMacBitsToU64(macA, sizeof(macA), 24, tagA));
    CHECK(topMacBitsToU64(macB, sizeof(macB), 24, tagB));
    CHECK(topMacBitsToU64(macC, sizeof(macC), 24, tagC));
    CHECK_EQ(tagA, 0x123456u);
    CHECK_EQ(tagB, 0x123456u); // lower MAC bits are irrelevant after truncation
    CHECK(!constantTimeEqualU64(tagA, tagC));

    uint64_t tag32 = 0;
    const uint8_t mac32[16] = {0xDE, 0xAD, 0xBE, 0xEF};
    CHECK(topMacBitsToU64(mac32, sizeof(mac32), 32, tag32));
    CHECK_EQ(tag32, 0xDEADBEEFu);

    CHECK(!topMacBitsToU64(macA, 2, 24, tagA)); // MAC buffer too short
}

// ---------------------------------------------------------------------------
// 6. End-to-end verification with real AES-CMAC, both bit orders.
// ---------------------------------------------------------------------------

static void test_end_to_end_big_endian_24bit_mac() {
    const DataIdConfig config = makeConfig(0x0100, BitOrder::BigEndian, 40, 12, 24, 8, 8, 48);
    SecOcConfig store = storeWith(config);
    SecOcReceiver receiver = makeAesReceiver(store);
    const FvSegments segments = FvSegments::from(config);
    const std::vector<uint8_t> payload = makePayload({0xDE, 0xAD, 0xBE, 0xEF, 0x42});

    const uint64_t syncFv = segments.make(1, 2, 0);
    SecOcReceiver::SyncResult sync = receiver.ingestSync(0x0100, syncFv);
    CHECK(sync.verdict == SyncVerdict::Accepted);

    const uint64_t fv = segments.make(1, 2, 3);
    std::vector<uint8_t> frame = buildAesFrame(config, payload, 40, fv);
    CHECK_EQ(frame.size(), 10u);

    VerifyResult result = receiver.verifyFrame(0x0100, frame.data(), frame.size());
    if (result.status != VerifyStatus::Accepted) {
        std::printf("    verify status=%s reason=%s\n", verifyStatusName(result.status),
                    result.reason.c_str());
    }
    CHECK(result.status == VerifyStatus::Accepted);
    CHECK_EQ(result.acceptedFv, fv);
    CHECK_EQ(result.candidatesTried, 1u);
    const DataIdRuntimeState* state = receiver.state(0x0100);
    CHECK(state != nullptr);
    CHECK(state->hasAuthFv);
    CHECK_EQ(state->lastAuthFv, fv);
    CHECK_EQ(state->acceptedFrames, 1u);
}

static void test_end_to_end_little_endian_32bit_mac() {
    const DataIdConfig config = makeConfig(0x0200, BitOrder::LittleEndian, 37, 16, 32, 8, 8, 48,
                                           6, 4);
    SecOcConfig store = storeWith(config);
    SecOcReceiver receiver = makeAesReceiver(store);
    const FvSegments segments = FvSegments::from(config);
    const std::vector<uint8_t> payload = makePayload({0x12, 0x34, 0x56, 0x78, 0x9A});

    CHECK(receiver.ingestSync(0x0200, segments.make(2, 3, 0)).verdict == SyncVerdict::Accepted);
    const uint64_t fv = segments.make(2, 3, 0x1234);
    std::vector<uint8_t> frame = buildAesFrame(config, payload, 37, fv);
    CHECK_EQ(frame.size(), 11u);

    VerifyResult result = receiver.verifyFrame(0x0200, frame.data(), frame.size());
    if (result.status != VerifyStatus::Accepted) {
        std::printf("    LE verify status=%s reason=%s\n", verifyStatusName(result.status),
                    result.reason.c_str());
    }
    CHECK(result.status == VerifyStatus::Accepted);
    CHECK_EQ(result.acceptedFv, fv);
    CHECK_EQ(result.candidatesTried, 1u);
}

static void test_corrupted_mac_or_fv_rejected() {
    const DataIdConfig config = makeConfig(0x0100, BitOrder::BigEndian, 40, 12, 24, 8, 8, 48,
                                           8, 4);
    SecOcConfig store = storeWith(config);
    CountingCmacContext counter;
    SecOcReceiver receiver = makeAesReceiver(store, &counter);
    const FvSegments segments = FvSegments::from(config);
    const std::vector<uint8_t> payload = makePayload({0xDE, 0xAD, 0xBE, 0xEF, 0x42});
    receiver.ingestSync(0x0100, segments.make(1, 2, 0));
    const uint64_t fv = segments.make(1, 2, 3);

    // Corrupt one bit inside the non-byte-aligned MAC field (MAC starts @bit 52).
    std::vector<uint8_t> badMacFrame = buildAesFrame(config, payload, 40, fv);
    flipStreamBit(badMacFrame, BitOrder::BigEndian, 52 + 7);
    VerifyResult result =
        receiver.verifyFrame(0x0100, badMacFrame.data(), badMacFrame.size());
    CHECK(result.status == VerifyStatus::MacVerificationFailed);
    CHECK(result.candidatesTried <= config.verifyAttempts);
    CHECK_EQ(counter.calls, result.candidatesTried);
    const DataIdRuntimeState* state = receiver.state(0x0100);
    CHECK(state != nullptr && !state->hasAuthFv); // no commit on failure
    CHECK_EQ(state->failedFrames, 1u);

    // Corrupt a TFV bit (FV field starts @bit 40): reconstruction must not
    // accidentally authenticate; the genuine frame still works afterwards.
    std::vector<uint8_t> badFvFrame = buildAesFrame(config, payload, 40, fv);
    flipStreamBit(badFvFrame, BitOrder::BigEndian, 44);
    VerifyResult fvResult = receiver.verifyFrame(0x0100, badFvFrame.data(), badFvFrame.size());
    CHECK(fvResult.status == VerifyStatus::MacVerificationFailed);

    std::vector<uint8_t> goodFrame = buildAesFrame(config, payload, 40, fv);
    VerifyResult good = receiver.verifyFrame(0x0100, goodFrame.data(), goodFrame.size());
    CHECK(good.status == VerifyStatus::Accepted);
    CHECK_EQ(good.acceptedFv, fv);
}

// ---------------------------------------------------------------------------
// 7. Message Counter low-wrap carry reconstruction (incl. Reset boundary).
// ---------------------------------------------------------------------------

static void test_message_counter_wrap_carry() {
    // t=8 r=8 m=48, truncated FV = low 12 bits of Message Counter.
    const DataIdConfig config = makeConfig(0x0100, BitOrder::BigEndian, 40, 12, 24, 8, 8, 48,
                                           8, 4);
    SecOcConfig store = storeWith(config);
    CountingCmacContext counter;
    SecOcReceiver receiver = makeAesReceiver(store, &counter);
    const FvSegments segments = FvSegments::from(config);
    const std::vector<uint8_t> payload = makePayload({0x01, 0x02, 0x03, 0x04, 0x05});

    receiver.ingestSync(0x0100, segments.make(1, 2, 0));

    const uint64_t fvNearWrap = segments.make(1, 2, 0x0FFFu); // low 12 = 0xFFF
    std::vector<uint8_t> frameNear = buildAesFrame(config, payload, 40, fvNearWrap);
    VerifyResult first = receiver.verifyFrame(0x0100, frameNear.data(), frameNear.size());
    CHECK(first.status == VerifyStatus::Accepted);
    CHECK_EQ(first.acceptedFv, fvNearWrap);
    CHECK_EQ(first.candidatesTried, 1u);
    const uint64_t callsAfterFirst = counter.calls;

    // Next message: Message low 12 bits wrap 0xFFF -> 0x000, carry into the
    // higher Message bits. True FV is fvNearWrap + 1.
    const uint64_t fvWrapped = fvNearWrap + 1;
    CHECK_EQ(fvWrapped, segments.make(1, 2, 0x1000u));
    std::vector<uint8_t> frameWrapped = buildAesFrame(config, payload, 40, fvWrapped);
    VerifyResult second = receiver.verifyFrame(0x0100, frameWrapped.data(), frameWrapped.size());
    if (second.status != VerifyStatus::Accepted) {
        std::printf("    wrap status=%s reason=%s\n", verifyStatusName(second.status),
                    second.reason.c_str());
    }
    CHECK(second.status == VerifyStatus::Accepted);
    CHECK_EQ(second.acceptedFv, fvWrapped);
    CHECK_EQ(second.candidatesTried, 2u); // direct splice fails, carry succeeds
    CHECK_EQ(counter.calls - callsAfterFirst, 2u);
    CHECK_EQ(receiver.state(0x0100)->lastAuthFv, fvWrapped);
}

static void test_wrap_carry_across_reset_segment_boundary() {
    // Message Counter is exactly 12 bits wide: wrapping it carries directly
    // into the Reset Counter (R=2 -> R=3, Message restarts at 0).
    const DataIdConfig config = makeConfig(0x0400, BitOrder::BigEndian, 32, 12, 24, 20, 32, 12,
                                           8, 4);
    SecOcConfig store = storeWith(config);
    SecOcReceiver receiver = makeAesReceiver(store);
    const FvSegments segments = FvSegments::from(config);
    const std::vector<uint8_t> payload = makePayload({0x10, 0x20, 0x30, 0x40});

    const uint64_t fvNear = segments.make(1, 2, 0x0FFFu);
    const uint64_t fvAfter = fvNear + 1;
    CHECK_EQ(segments.resetOf(fvAfter), 3u);
    CHECK_EQ(segments.messageOf(fvAfter), 0u);

    receiver.ingestSync(0x0400, segments.make(1, 2, 0));
    std::vector<uint8_t> nearFrame = buildAesFrame(config, payload, 32, fvNear);
    CHECK(receiver.verifyFrame(0x0400, nearFrame.data(), nearFrame.size()).status ==
          VerifyStatus::Accepted);

    std::vector<uint8_t> wrapFrame = buildAesFrame(config, payload, 32, fvAfter);
    VerifyResult result = receiver.verifyFrame(0x0400, wrapFrame.data(), wrapFrame.size());
    CHECK(result.status == VerifyStatus::Accepted);
    CHECK_EQ(result.acceptedFv, fvAfter);
    CHECK_EQ(result.candidatesTried, 2u);
}

static void test_verify_attempts_hard_cap() {
    const DataIdConfig config = makeConfig(0x0400, BitOrder::BigEndian, 32, 12, 24, 20, 32, 12,
                                           1, 8); // only one MAC probe per frame
    SecOcConfig store = storeWith(config);
    CountingCmacContext counter;
    SecOcReceiver receiver = makeAesReceiver(store, &counter);
    const FvSegments segments = FvSegments::from(config);
    const std::vector<uint8_t> payload = makePayload({0x10, 0x20, 0x30, 0x40});

    const uint64_t fvNear = segments.make(1, 2, 0x0FFFu);
    const uint64_t fvAfter = fvNear + 1;
    receiver.ingestSync(0x0400, fvNear); // anchor already at the pre-wrap FV

    std::vector<uint8_t> wrapFrame = buildAesFrame(config, payload, 32, fvAfter);
    VerifyResult result = receiver.verifyFrame(0x0400, wrapFrame.data(), wrapFrame.size());
    CHECK(result.status == VerifyStatus::MacVerificationFailed);
    CHECK_EQ(result.candidatesTried, 1u);
    CHECK(result.candidatesTried <= config.verifyAttempts);
    CHECK_EQ(counter.calls, 1u); // callback never called beyond the cap
    const DataIdRuntimeState* state = receiver.state(0x0400);
    CHECK(state != nullptr && !state->hasAuthFv); // failed probes commit nothing
}

// ---------------------------------------------------------------------------
// 8. Forged high FV must not pollute the authenticated cache.
// ---------------------------------------------------------------------------

static void test_forged_high_fv_does_not_pollute_state() {
    const DataIdConfig config = makeConfig(0x0100, BitOrder::BigEndian, 40, 12, 24, 8, 8, 48,
                                           6, 4);
    SecOcConfig store = storeWith(config);
    CountingCmacContext counter;
    SecOcReceiver receiver = makeAesReceiver(store, &counter);
    const FvSegments segments = FvSegments::from(config);
    const std::vector<uint8_t> payload = makePayload({0xDE, 0xAD, 0xBE, 0xEF, 0x42});
    receiver.ingestSync(0x0100, segments.make(1, 2, 0));

    const uint64_t goodFv = segments.make(1, 2, 3);
    std::vector<uint8_t> goodFrame = buildAesFrame(config, payload, 40, goodFv);
    CHECK(receiver.verifyFrame(0x0100, goodFrame.data(), goodFrame.size()).status ==
          VerifyStatus::Accepted);
    const uint64_t cacheBefore = receiver.state(0x0100)->lastAuthFv;
    CHECK_EQ(cacheBefore, goodFv);
    const uint64_t callsBeforeAttack = counter.calls;

    // Attacker claims an enormous FV and authenticates with the wrong key.
    const uint64_t forgedFv = segments.make(0xFF, 0xFF, 0xFFFFFFFFULL);
    std::string error;
    BitSequence payloadSeq = makePayloadSequence(payload.data(), payload.size(), 40);
    std::vector<uint8_t> attackFrame = buildSecuredFrame(
        config, payloadSeq, forgedFv, secoc::aes::aesCmac128Callback, nullptr, kWrongKey, 16,
        error);
    CHECK_MSG(error.empty(), error);

    VerifyResult attack = receiver.verifyFrame(0x0100, attackFrame.data(), attackFrame.size());
    CHECK(attack.status == VerifyStatus::MacVerificationFailed);
    CHECK(attack.candidatesTried <= config.verifyAttempts);
    CHECK_EQ(counter.calls - callsBeforeAttack, attack.candidatesTried);

    const DataIdRuntimeState* afterAttack = receiver.state(0x0100);
    CHECK_EQ(afterAttack->lastAuthFv, cacheBefore); // cache untouched
    CHECK_EQ(afterAttack->failedFrames, 1u);
    CHECK_EQ(afterAttack->acceptedFrames, 1u);

    // The legitimate ECU stream must still verify: no permanent desync.
    const uint64_t nextFv = goodFv + 1;
    std::vector<uint8_t> nextFrame = buildAesFrame(config, payload, 40, nextFv);
    VerifyResult next = receiver.verifyFrame(0x0100, nextFrame.data(), nextFrame.size());
    if (next.status != VerifyStatus::Accepted) {
        std::printf("    recovery status=%s reason=%s\n", verifyStatusName(next.status),
                    next.reason.c_str());
    }
    CHECK(next.status == VerifyStatus::Accepted);
    CHECK_EQ(next.acceptedFv, nextFv);
    CHECK_EQ(receiver.state(0x0100)->lastAuthFv, nextFv);
}

// ---------------------------------------------------------------------------
// 9. Stale Sync Message rejection (Trip / Reset monotonicity).
// ---------------------------------------------------------------------------

static void test_stale_sync_messages_rejected() {
    const DataIdConfig config = makeConfig(0x0100, BitOrder::BigEndian, 40, 12, 24, 8, 8, 48);
    SecOcConfig store = storeWith(config);
    SecOcReceiver receiver = makeAesReceiver(store);
    const FvSegments segments = FvSegments::from(config);

    const uint64_t syncV1 = segments.make(1, 5, 100);
    CHECK(receiver.ingestSync(0x0100, syncV1).verdict == SyncVerdict::Accepted);
    CHECK_EQ(receiver.state(0x0100)->latestSyncFv, syncV1);

    // Older Reset cycle within the same Trip.
    const uint64_t staleReset = segments.make(1, 4, 999);
    SecOcReceiver::SyncResult r1 = receiver.ingestSync(0x0100, staleReset);
    CHECK(r1.verdict == SyncVerdict::StaleReset);
    CHECK_EQ(receiver.state(0x0100)->latestSyncFv, syncV1);

    // Older Trip cycle even with a large Reset value.
    const uint64_t staleTrip = segments.make(0, 99, 999);
    SecOcReceiver::SyncResult r2 = receiver.ingestSync(0x0100, staleTrip);
    CHECK(r2.verdict == SyncVerdict::StaleTrip);
    CHECK_EQ(receiver.state(0x0100)->latestSyncFv, syncV1);

    // Same Trip/Reset, newer Message snapshot accepted.
    const uint64_t syncV2 = segments.make(1, 5, 200);
    CHECK(receiver.ingestSync(0x0100, syncV2).verdict == SyncVerdict::Accepted);
    CHECK_EQ(receiver.state(0x0100)->latestSyncFv, syncV2);

    // Forward Trip transition restarts the Reset domain.
    const uint64_t newTrip = segments.make(2, 0, 0);
    CHECK(receiver.ingestSync(0x0100, newTrip).verdict == SyncVerdict::Accepted);
    const uint64_t newTripReset = segments.make(2, 1, 50);
    CHECK(receiver.ingestSync(0x0100, newTripReset).verdict == SyncVerdict::Accepted);

    // Going backwards on Reset inside the new Trip is rejected.
    const uint64_t laggingReset = segments.make(2, 0, 50);
    CHECK(receiver.ingestSync(0x0100, laggingReset).verdict == SyncVerdict::StaleReset);
    CHECK_EQ(receiver.state(0x0100)->latestSyncFv, newTripReset);

    // The newest accepted Sync anchor drives successful reconstruction.
    const std::vector<uint8_t> payload = makePayload({0x0A, 0x0B, 0x0C, 0x0D, 0x0E});
    const uint64_t dataFv = segments.make(2, 1, 7);
    std::vector<uint8_t> frame = buildAesFrame(config, payload, 40, dataFv);
    VerifyResult result = receiver.verifyFrame(0x0100, frame.data(), frame.size());
    CHECK(result.status == VerifyStatus::Accepted);
    CHECK_EQ(result.acceptedFv, dataFv);
}

static void test_sync_unknown_data_id() {
    SecOcConfig store;
    std::string error;
    DataIdConfig config = makeConfig(0x1000, BitOrder::BigEndian, 16, 8, 16, 16, 16, 32);
    CHECK(store.add(config, error));
    SecOcReceiver receiver(store);
    SecOcReceiver::SyncResult result = receiver.ingestSync(0x9999, 0x1234);
    CHECK(result.verdict == SyncVerdict::UnknownDataId);
    VerifyResult verify = receiver.verifyFrame(0x9999, nullptr, 0);
    CHECK(verify.status == VerifyStatus::UnknownDataId);
}

// ---------------------------------------------------------------------------
// 10. MaxDelta backward probing across a previous truncation block.
// ---------------------------------------------------------------------------

static void test_backward_probe_within_max_delta() {
    const DataIdConfig config = makeConfig(0x0100, BitOrder::BigEndian, 40, 12, 24, 8, 8, 48,
                                           8, 4);
    SecOcConfig store = storeWith(config);
    SecOcReceiver receiver = makeAesReceiver(store);
    const FvSegments segments = FvSegments::from(config);
    const std::vector<uint8_t> payload = makePayload({0x11, 0x22, 0x33, 0x44, 0x55});

    const uint64_t highWater = segments.make(1, 2, 0x2000u);
    CHECK(receiver.ingestSync(0x0100, highWater).verdict == SyncVerdict::Accepted);
    std::vector<uint8_t> hwFrame = buildAesFrame(config, payload, 40, highWater);
    CHECK(receiver.verifyFrame(0x0100, hwFrame.data(), hwFrame.size()).status ==
          VerifyStatus::Accepted);
    CHECK_EQ(receiver.state(0x0100)->lastAuthFv, highWater);

    // Late frame two low-field blocks older: M = 0x0FFF vs HW M = 0x2000.
    const uint64_t lateFv = segments.make(1, 2, 0x0FFFu);
    std::vector<uint8_t> lateFrame = buildAesFrame(config, payload, 40, lateFv);
    VerifyResult result = receiver.verifyFrame(0x0100, lateFrame.data(), lateFrame.size());
    if (result.status != VerifyStatus::Accepted) {
        std::printf("    backward status=%s reason=%s tries=%u\n",
                    verifyStatusName(result.status), result.reason.c_str(),
                    result.candidatesTried);
    }
    CHECK(result.status == VerifyStatus::Accepted);
    CHECK_EQ(result.acceptedFv, lateFv);
    CHECK(result.lateCandidate);
    CHECK_EQ(result.candidatesTried, 4u); // direct, carry, back-1, back-2
    // The monotonic high-water cache is not rolled backwards by a late frame.
    CHECK_EQ(receiver.state(0x0100)->lastAuthFv, highWater);

    // Budget of 3 stops before the needed 4th candidate.
    const DataIdConfig tight = makeConfig(0x0101, BitOrder::BigEndian, 40, 12, 24, 8, 8, 48,
                                          3, 4);
    SecOcConfig tightStore = storeWith(tight);
    SecOcReceiver tightReceiver = makeAesReceiver(tightStore);
    tightReceiver.ingestSync(0x0101, highWater);
    std::vector<uint8_t> lateFrameTight = buildAesFrame(tight, payload, 40, lateFv);
    VerifyResult tightResult =
        tightReceiver.verifyFrame(0x0101, lateFrameTight.data(), lateFrameTight.size());
    CHECK(tightResult.status == VerifyStatus::MacVerificationFailed);
    CHECK_EQ(tightResult.candidatesTried, 3u);

    // MaxDelta = 1 never generates the two-block-back candidate.
    const DataIdConfig narrow = makeConfig(0x0102, BitOrder::BigEndian, 40, 12, 24, 8, 8, 48,
                                           8, 1);
    SecOcConfig narrowStore = storeWith(narrow);
    SecOcReceiver narrowReceiver = makeAesReceiver(narrowStore);
    narrowReceiver.ingestSync(0x0102, highWater);
    std::vector<uint8_t> lateFrameNarrow = buildAesFrame(narrow, payload, 40, lateFv);
    VerifyResult narrowResult =
        narrowReceiver.verifyFrame(0x0102, lateFrameNarrow.data(), lateFrameNarrow.size());
    CHECK(narrowResult.status == VerifyStatus::MacVerificationFailed);
    CHECK_EQ(narrowResult.candidatesTried, 3u); // direct + carry + one backward
}

// ---------------------------------------------------------------------------
// 11. Replay high-water gate.
// ---------------------------------------------------------------------------

static void test_replay_gate() {
    const DataIdConfig config = makeConfig(0x0100, BitOrder::BigEndian, 40, 12, 24, 8, 8, 48,
                                           8, 4, true);
    SecOcConfig store = storeWith(config);
    SecOcReceiver receiver = makeAesReceiver(store);
    const FvSegments segments = FvSegments::from(config);
    const std::vector<uint8_t> payload = makePayload({0x01, 0x02, 0x03, 0x04, 0x05});
    receiver.ingestSync(0x0100, segments.make(1, 1, 0));

    const uint64_t fv = segments.make(1, 1, 42);
    std::vector<uint8_t> frame = buildAesFrame(config, payload, 40, fv);
    CHECK(receiver.verifyFrame(0x0100, frame.data(), frame.size()).status ==
          VerifyStatus::Accepted);

    // Exact replay of the last authenticated frame carries a valid MAC but the
    // duplicate FV must be rejected by the monotonic cache gate.
    VerifyResult replay = receiver.verifyFrame(0x0100, frame.data(), frame.size());
    CHECK(replay.status == VerifyStatus::ReplayRejected);
    CHECK_EQ(replay.candidatesTried, 1u);
    CHECK_EQ(receiver.state(0x0100)->replayRejectedFrames, 1u);
    CHECK_EQ(receiver.state(0x0100)->lastAuthFv, fv);

    const uint64_t nextFv = fv + 1;
    std::vector<uint8_t> nextFrame = buildAesFrame(config, payload, 40, nextFv);
    CHECK(receiver.verifyFrame(0x0100, nextFrame.data(), nextFrame.size()).status ==
          VerifyStatus::Accepted);

    // Gate disabled: MAC-valid duplicate is committed (pure MAC contract).
    const DataIdConfig openConfig =
        makeConfig(0x0103, BitOrder::BigEndian, 40, 12, 24, 8, 8, 48, 8, 4, false);
    SecOcConfig openStore = storeWith(openConfig);
    SecOcReceiver openReceiver = makeAesReceiver(openStore);
    openReceiver.ingestSync(0x0103, segments.make(1, 1, 0));
    std::vector<uint8_t> openFrame = buildAesFrame(openConfig, payload, 40, fv);
    CHECK(openReceiver.verifyFrame(0x0103, openFrame.data(), openFrame.size()).status ==
          VerifyStatus::Accepted);
    VerifyResult duplicate = openReceiver.verifyFrame(0x0103, openFrame.data(), openFrame.size());
    CHECK(duplicate.status == VerifyStatus::Accepted);
}

// ---------------------------------------------------------------------------
// 12. 64-byte CAN-FD maximum layout and callback contract errors.
// ---------------------------------------------------------------------------

static void test_canfd_64_byte_layout() {
    const DataIdConfig config = makeConfig(0x0400, BitOrder::BigEndian, 464, 16, 32, 16, 16, 32,
                                           4, 2);
    CHECK_EQ(config.totalLayoutBits(), 512u);
    CHECK_EQ(config.layoutBytes(), 64u);
    SecOcConfig store = storeWith(config);
    SecOcReceiver receiver = makeAesReceiver(store);
    const FvSegments segments = FvSegments::from(config);
    const std::vector<uint8_t> payload(58, 0xA5); // 464 bits
    const uint64_t fv = segments.make(0x0001, 0x0002, 0x1234);
    receiver.ingestSync(0x0400, fv);

    std::vector<uint8_t> frame = buildAesFrame(config, payload, 464, fv);
    CHECK_EQ(frame.size(), 64u);
    VerifyResult result = receiver.verifyFrame(0x0400, frame.data(), frame.size());
    CHECK(result.status == VerifyStatus::Accepted);
    CHECK_EQ(result.acceptedFv, fv);

    std::vector<uint8_t> tooLong(65, 0);
    VerifyResult longResult =
        receiver.verifyFrame(0x0400, tooLong.data(), tooLong.size());
    CHECK(longResult.status == VerifyStatus::FrameTooLong);

    DataIdConfig overflow = config;
    overflow.payloadBits = 465; // 513 bits total
    SecOcConfig overflowStore;
    std::string error;
    CHECK(!overflowStore.add(overflow, error));
}

static void test_callback_contract_errors() {
    const DataIdConfig config = makeConfig(0x0100, BitOrder::BigEndian, 40, 12, 24, 8, 8, 48);
    SecOcConfig store = storeWith(config);
    SecOcReceiver receiver(store); // no callback injected
    const std::vector<uint8_t> payload = makePayload({1, 2, 3, 4, 5});
    std::vector<uint8_t> frame = buildAesFrame(config, payload, 40,
                                               FvSegments::from(config).make(1, 2, 3));
    VerifyResult result = receiver.verifyFrame(0x0100, frame.data(), frame.size());
    CHECK(result.status == VerifyStatus::MissingCmacCallback);

    CountingCmacContext counter;
    receiver.setCmacCallback(failingCmacCallback, &counter, kAesKey, sizeof(kAesKey));
    VerifyResult failed = receiver.verifyFrame(0x0100, frame.data(), frame.size());
    CHECK(failed.status == VerifyStatus::CmacCallbackFailed);
    CHECK_EQ(counter.calls, 1u); // callback failure stops the probe loop
}

int main() {
    std::printf("=== SecOC C++17 verification library unit tests ===\n");
    RUN_TEST(test_bitreader_big_endian_hand_vectors);
    RUN_TEST(test_bitreader_little_endian_hand_vectors);
    RUN_TEST(test_bitstream_sequence_roundtrip_both_orders);
    RUN_TEST(test_big_endian_layout_hand_computed_bytes);
    RUN_TEST(test_little_endian_layout_odd_bit_length_padding);
    RUN_TEST(test_extraction_bounds_and_canfd_limit);
    RUN_TEST(test_config_parser);
    RUN_TEST(test_example_config_file_loads);
    RUN_TEST(test_aes_cmac_rfc4493_vectors);
    RUN_TEST(test_truncated_mac_top_bits);
    RUN_TEST(test_end_to_end_big_endian_24bit_mac);
    RUN_TEST(test_end_to_end_little_endian_32bit_mac);
    RUN_TEST(test_corrupted_mac_or_fv_rejected);
    RUN_TEST(test_message_counter_wrap_carry);
    RUN_TEST(test_wrap_carry_across_reset_segment_boundary);
    RUN_TEST(test_verify_attempts_hard_cap);
    RUN_TEST(test_forged_high_fv_does_not_pollute_state);
    RUN_TEST(test_stale_sync_messages_rejected);
    RUN_TEST(test_sync_unknown_data_id);
    RUN_TEST(test_backward_probe_within_max_delta);
    RUN_TEST(test_replay_gate);
    RUN_TEST(test_canfd_64_byte_layout);
    RUN_TEST(test_callback_contract_errors);

    std::printf("=== %d test groups, %d checks, %d failures ===\n", g_testsRun, g_checks,
                g_failures);
    return g_failures == 0 ? 0 : 1;
}
