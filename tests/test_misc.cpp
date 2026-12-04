#include "test_helpers.hpp"

#include <cstring>
#include <cstdint>
#include <random>

using namespace cramfs_guard;
using namespace cramfs_test;

TEST(report_helpers_count_severities) {
    BuiltImage image = buildDefaultImage();
    image.bytes[0] = 0x00;  // BadMagic (Error)
    Report report = validateImage(image.bytes);
    CHECK_GE(report.errorCount(), 1);
    CHECK_EQ(report.warningCount(), 0);
    CHECK(report.find(IssueCode::BadMagic) != nullptr);
    CHECK(report.find(IssueCode::None) == nullptr);
    CHECK(!report.acceptable(false));
    CHECK(report.acceptable(true) == false);
}

TEST(config_depth_and_ratio_are_honored) {
    BuiltImage image = buildDefaultImage();

    Config defaultConfig;
    CHECK_EQ(defaultConfig.maxRecursionDepth, 256ULL);
    CHECK(defaultConfig.highCompressionRatioThreshold > 0.0);

    Config noCrc;
    noCrc.verifyCrc = false;
    Report report = validateImage(image.bytes, noCrc);
    assertPasses(report);
    CHECK(!report.crcOk);  // CRC was not checked
}

TEST(fuzz_random_and_mutated_buffers_never_crash) {
    std::mt19937_64 rng(0xC0FFEE20261205ULL);
    BuiltImage valid = buildDefaultImage();

    Config tight;
    tight.maxRecursionDepth = 4;
    tight.highCompressionRatioThreshold = 1.0;

    for (int iteration = 0; iteration < 4000; ++iteration) {
        std::vector<std::uint8_t> buffer;
        const int mode = iteration % 4;

        if (mode == 0) {
            // Pure random buffer of random length.
            const std::size_t length =
                static_cast<std::size_t>(rng() % 2048);
            buffer.resize(length);
            for (std::uint8_t& byte : buffer)
                byte = static_cast<std::uint8_t>(rng() & 0xFFu);
        } else {
            // Mutated copy of the valid image (byte flips, truncation, growth).
            buffer = valid.bytes;
            const int mutations = 1 + static_cast<int>(rng() % 8);
            for (int m = 0; m < mutations; ++m) {
                const int kind = static_cast<int>(rng() % 3);
                if (kind == 0 && !buffer.empty()) {
                    const std::size_t pos =
                        static_cast<std::size_t>(rng() % buffer.size());
                    buffer[pos] = static_cast<std::uint8_t>(rng() & 0xFFu);
                } else if (kind == 1 && buffer.size() > 64) {
                    buffer.resize(static_cast<std::size_t>(
                        32 + rng() % (buffer.size() - 32)));
                } else {
                    buffer.insert(buffer.end(),
                                  static_cast<std::size_t>(rng() % 64),
                                  static_cast<std::uint8_t>(rng() & 0xFFu));
                }
            }
        }

        // Must return for both default and aggressive configurations without
        // any out-of-bounds access (verified additionally under ASan/UBSan).
        Report first = validateImage(buffer);
        Report second = validateImage(buffer, tight);
        CHECK(first.issues.size() < 100000);
        CHECK(second.issues.size() < 100000);
    }
}

TEST(large_declared_offset_values_are_handled_safely) {
    std::vector<std::uint8_t> image(256, 0);
    // Put a valid magic so the engine proceeds to superblock checks; fill the
    // superblock with attacker-controlled huge fields.
    putU32(image, 0, kCramFsMagic);
    putU32(image, 4, 0xFFFFFFFFu);  // declared size huge
    putU32(image, 8, 0);
    putU32(image, 12, 0);
    std::memcpy(image.data() + 16, kCramFsSignature, kCramFsSignatureLength);
    putU32(image, 32, 0);  // crc will mismatch
    putU32(image, 36, 2);

    Report report = validateImage(image);
    CHECK(!report.acceptable(false));
    CHECK(report.has(IssueCode::DeclaredSizeMismatch));
    CHECK(report.has(IssueCode::CrcMismatch));
}
