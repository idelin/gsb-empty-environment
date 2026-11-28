#include "pgp/audit.hpp"

#include "test_util.hpp"

#include <cstdint>

namespace {

pgp::AuditReport audit(const pgp::Bytes& input,
                       const pgp::AuditOptions& options = {}) {
    return pgp::audit_message(pgp::ByteView(input), pgp::PacketLimits{},
                              options);
}

pgp::Bytes literal_packet() {
    return test::new_packet(
        11U, test::bytes({'b', 0, 0, 0, 0, 0, 'x'}));
}

pgp::Bytes zip_compressed_literal() {
    return test::new_packet(
        8U, test::bytes({1U, 0x3B, 0x2D, 0x98, 0xC4, 0x00, 0x02, 0x19,
                         0xA9, 0x39, 0x39, 0xF9, 0x0A, 0xE5, 0xF9, 0x45,
                         0x39, 0x29, 0x00}));
}

pgp::Bytes zlib_compressed_literal() {
    return test::new_packet(
        8U, test::bytes({2U, 0x78, 0xDA, 0x3B, 0x2D, 0x98, 0xC4, 0x00,
                         0x02, 0x19, 0xA9, 0x39, 0x39, 0xF9, 0x0A, 0xE5,
                         0xF9, 0x45, 0x39, 0x29, 0x00, 0x30, 0xD8, 0x05,
                         0x9B}));
}

pgp::Bytes zip_stored_compressed_literal() {
    return test::new_packet(
        8U, test::bytes({1U, 0x01, 0x13, 0x00, 0xEC, 0xFF, 0xCB, 0x11,
                         0x62, 0x00, 0x00, 0x00, 0x00, 0x00, 0x68, 0x65,
                         0x6C, 0x6C, 0x6F, 0x20, 0x77, 0x6F, 0x72, 0x6C,
                         0x64}));
}

pgp::Bytes zip_two_literals() {
    return test::new_packet(
        8U, test::bytes({1U, 0x3B, 0xCD, 0x9E, 0xC4, 0x00, 0x02, 0x15,
                         0xA7, 0x61, 0x0C, 0x00}));
}

}  // namespace

int main() {
    {
        const auto report = audit(test::new_packet(9U, test::bytes({0xAA})));
        CHECK_FALSE(report.ok());
        CHECK_TRUE(report.contains(pgp::ErrorCode::EFAIL_UNAUTHENTICATED_SED));
    }
    {
        const auto report =
            audit(test::new_packet(18U, test::bytes({1U, 0xAA, 0xBB})));
        CHECK_TRUE(report.ok());
    }
    {
        const auto report = audit(
            test::new_packet(18U, test::bytes({2U, 9U, 2U, 6U})));
        CHECK_TRUE(report.ok());
    }
    {
        const auto report = audit(
            test::new_packet(18U, test::bytes({3U, 9U, 2U, 6U})));
        CHECK_TRUE(
            report.contains(pgp::ErrorCode::SEIPD_INVALID_VERSION));
    }
    {
        const auto report = audit(
            test::new_packet(18U, test::bytes({2U, 6U, 2U, 6U})));
        CHECK_TRUE(
            report.contains(pgp::ErrorCode::SEIPD_V2_INVALID_CIPHER));
    }
    {
        const auto report = audit(
            test::new_packet(18U, test::bytes({2U, 2U, 2U, 6U})));
        CHECK_TRUE(report.contains(pgp::ErrorCode::WEAK_CIPHER_ALGORITHM));
    }
    {
        const auto report = audit(
            test::new_packet(18U, test::bytes({2U, 9U, 9U, 6U})));
        CHECK_TRUE(report.contains(pgp::ErrorCode::SEIPD_V2_INVALID_AEAD));
    }
    {
        const auto report = audit(
            test::new_packet(18U, test::bytes({2U, 9U, 2U, 57U})));
        CHECK_TRUE(report.contains(
            pgp::ErrorCode::SEIPD_V2_INVALID_CHUNK_SIZE));
    }
    {
        pgp::Bytes stream;
        test::append(stream, literal_packet());
        test::append(stream, literal_packet());
        const auto report = audit(stream);
        CHECK_TRUE(report.contains(
            pgp::ErrorCode::EFAIL_MULTIPLE_LITERAL_PACKETS));
    }
    {
        pgp::Bytes stream;
        test::append(stream, literal_packet());
        test::append(stream,
                     test::new_packet(18U, test::bytes({1U, 0xAA})));
        const auto report = audit(stream);
        CHECK_TRUE(report.contains(
            pgp::ErrorCode::EFAIL_PLAINTEXT_ENCRYPTED_MIX));
    }
    {
        pgp::Bytes stream;
        test::append(stream,
                     test::new_packet(18U, test::bytes({1U, 0xAA})));
        const auto report = audit(stream);
        CHECK_FALSE(report.contains(
            pgp::ErrorCode::EFAIL_PLAINTEXT_ENCRYPTED_MIX));
    }
    {
        const auto report = audit(test::new_packet(
            2U, test::bytes({4U, 0U, 1U, 1U, 0U, 0U, 0U, 0U, 0U, 0U})));
        CHECK_TRUE(report.contains(pgp::ErrorCode::WEAK_HASH_ALGORITHM));
    }
    {
        const auto report =
            audit(test::new_packet(3U, test::bytes({4U, 2U, 0U})));
        CHECK_TRUE(report.contains(pgp::ErrorCode::WEAK_CIPHER_ALGORITHM));
    }
    {
        const auto report = audit(
            test::new_packet(3U, test::bytes({4U, 7U, 3U, 1U, 0U, 0U})));
        CHECK_TRUE(report.contains(pgp::ErrorCode::WEAK_HASH_ALGORITHM));
    }
    {
        const auto report = audit(zip_compressed_literal());
        CHECK_TRUE(report.ok());
        CHECK_TRUE(report.decrypted_or_parsed_compressed_bytes == 19U);
    }
    {
        const auto report = audit(zlib_compressed_literal());
        CHECK_TRUE(report.ok());
        CHECK_TRUE(report.decrypted_or_parsed_compressed_bytes == 19U);
    }
    {
        const auto report = audit(zip_stored_compressed_literal());
        CHECK_TRUE(report.ok());
        CHECK_TRUE(report.decrypted_or_parsed_compressed_bytes == 19U);
    }
    {
        const auto report = audit(zip_two_literals());
        CHECK_TRUE(report.contains(
            pgp::ErrorCode::EFAIL_MULTIPLE_LITERAL_PACKETS));
    }
    {
        pgp::AuditOptions options;
        options.max_decompressed_bytes = 1024U;
        const auto report = audit(
            test::new_packet(
                8U, test::bytes({1U, 0xED, 0xC1, 0x01, 0x0D, 0x00, 0x00,
                                 0x00, 0xC2, 0xA0, 0x6C, 0xEF, 0x5F, 0xCA,
                                 0x1E, 0x0E, 0x28, 0x00, 0x00, 0x00, 0xE0,
                                 0xDD, 0x00})),
            options);
        CHECK_TRUE(report.contains(
            pgp::ErrorCode::CompressedDataLimitExceeded));
    }
    {
        const auto report =
            audit(test::new_packet(8U, test::bytes({3U, 1U, 2U, 3U})));
        CHECK_TRUE(report.contains(
            pgp::ErrorCode::UnsupportedCompressionAlgorithm));
    }
    {
        const auto report = audit(test::bytes({0x00}));
        CHECK_TRUE(report.contains(pgp::ErrorCode::InvalidPacketHeader));
    }

    return test::finish();
}
