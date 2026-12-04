#include "test_framework.hpp"
#include "xz_builder.hpp"

#include "xz_audit/xz_audit.hpp"

using namespace xz_audit;
using namespace xzbuild;

namespace {

AuditResult audit_bytes(const Bytes &b, const Limits &limits = Limits{}) {
    return audit_xz(b.data(), b.size(), limits);
}

Bytes make_payload(std::size_t size, std::uint8_t seed = 0x5A) {
    Bytes p(size);
    for (std::size_t i = 0; i < size; ++i) {
        p[i] = static_cast<std::uint8_t>((i * 131 + seed * 17 + (i >> 3)) & 0xFF);
    }
    return p;
}

} // namespace

XZ_TEST(valid_single_stream_all_check_types) {
    for (std::uint8_t check : {0, 1, 4}) {
        const Bytes payload = bytes_of("hello xz audit - valid container\n");
        const BuiltStream s = build_stream({payload}, check);
        const AuditResult r = audit_bytes(s.bytes);
        XZ_CHECK(r.ok);
        if (!r.ok) {
            std::printf("    check=%u code=%s msg=%s\n", static_cast<unsigned>(check),
                        error_code_name(r.code), r.message.c_str());
        }
        XZ_CHECK_EQ(r.code, ErrorCode::Ok);
        XZ_CHECK_EQ(r.stream_count, 1u);
        XZ_CHECK_EQ(r.streams.size(), 1u);
        XZ_CHECK_EQ(r.streams[0].block_count, 1u);
        XZ_CHECK_EQ(r.streams[0].check_type, check);
        XZ_CHECK_EQ(r.streams[0].total_uncompressed,
                    static_cast<std::uint64_t>(payload.size()));
        // Minimum Index: indicator + count + two 1-byte record VLIs + CRC32.
        XZ_CHECK(r.streams[0].index_size >= 8u);
    }
}

XZ_TEST(valid_payload_sizes_including_empty_and_multi_chunk) {
    const std::size_t sizes[] = {0, 1, 5, 16, 100, 4096, 65535, 65536, 65537,
                                 131072};
    for (std::size_t size : sizes) {
        const Bytes payload = make_payload(size);
        const BuiltStream s = build_stream({payload}, 4);
        const AuditResult r = audit_bytes(s.bytes);
        XZ_CHECK(r.ok);
        if (!r.ok) {
            std::printf("    size=%zu code=%s msg=%s off=%zu\n", size,
                        error_code_name(r.code), r.message.c_str(),
                        r.error_offset);
        }
        XZ_CHECK_EQ(r.streams[0].total_uncompressed,
                    static_cast<std::uint64_t>(size));
    }
}

XZ_TEST(valid_multi_block_stream) {
    const Bytes p1 = make_payload(10);
    const Bytes p2 = make_payload(5000);
    const Bytes p3 = bytes_of("third block payload");
    const BuiltStream s = build_stream({p1, p2, p3}, 1);
    const AuditResult r = audit_bytes(s.bytes);
    XZ_CHECK(r.ok);
    if (!r.ok) {
        std::printf("    code=%s msg=%s\n", error_code_name(r.code),
                    r.message.c_str());
    }
    XZ_CHECK_EQ(r.streams[0].block_count, 3u);
    XZ_CHECK_EQ(r.streams[0].blocks.size(), 3u);
    XZ_CHECK_EQ(r.streams[0].total_uncompressed,
                static_cast<std::uint64_t>(p1.size() + p2.size() + p3.size()));
    for (std::size_t i = 0; i < 3; ++i) {
        XZ_CHECK_EQ(r.streams[0].blocks[i].uncompressed_size,
                    i == 0 ? p1.size() : i == 1 ? p2.size() : p3.size());
    }
}

XZ_TEST(valid_block_header_optional_sizes) {
    const Bytes payload = make_payload(1234);
    const BuiltStream s = build_stream({payload}, 4, /*header_sizes=*/true);
    const AuditResult r = audit_bytes(s.bytes);
    XZ_CHECK(r.ok);
    if (!r.ok) {
        std::printf("    code=%s msg=%s\n", error_code_name(r.code),
                    r.message.c_str());
    }
    XZ_CHECK(r.streams[0].blocks[0].has_compressed_size);
    XZ_CHECK(r.streams[0].blocks[0].has_uncompressed_size);
    XZ_CHECK_EQ(r.streams[0].blocks[0].header_uncompressed_size,
                static_cast<std::uint64_t>(payload.size()));
}

XZ_TEST(valid_concatenated_multi_stream_and_padding) {
    const BuiltStream a = build_stream({bytes_of("stream A payload")}, 1);
    const BuiltStream b = build_stream({make_payload(777)}, 4);

    const Bytes cat = concatenate({a.bytes, b.bytes});
    const AuditResult r1 = audit_bytes(cat);
    XZ_CHECK(r1.ok);
    if (!r1.ok) {
        std::printf("    multi code=%s msg=%s\n", error_code_name(r1.code),
                    r1.message.c_str());
    }
    XZ_CHECK_EQ(r1.stream_count, 2u);
    XZ_CHECK_EQ(r1.streams[0].check_type, 1u);
    XZ_CHECK_EQ(r1.streams[1].check_type, 4u);

    for (std::size_t pad_len : {0u, 4u, 8u, 12u, 64u}) {
        Bytes padded = concatenate({a.bytes, b.bytes}, Bytes(pad_len, 0x00));
        const AuditResult r = audit_bytes(padded);
        XZ_CHECK(r.ok);
        if (!r.ok) {
            std::printf("    pad=%zu code=%s msg=%s\n", pad_len,
                        error_code_name(r.code), r.message.c_str());
        }
        XZ_CHECK_EQ(r.stream_count, 2u);
    }

    // Trailing Stream Padding after the final stream is legal.
    Bytes trailing = b.bytes;
    trailing.insert(trailing.end(), 16, 0x00);
    XZ_CHECK(audit_bytes(trailing).ok);

    // Policy: single-stream gate rejects concatenation.
    Limits strict;
    strict.allow_concatenated_streams = false;
    const AuditResult r2 = audit_bytes(cat, strict);
    XZ_CHECK(!r2.ok);
    XZ_CHECK_EQ(r2.code, ErrorCode::TooManyStreams);
}

XZ_TEST(auditor_reuse_and_vector_overload) {
    const BuiltStream s = build_stream({make_payload(200)}, 4);
    Auditor auditor(Limits{});
    const AuditResult r1 = auditor.audit(s.bytes.data(), s.bytes.size());
    const AuditResult r2 = auditor.audit(s.bytes);
    XZ_CHECK(r1.ok);
    XZ_CHECK(r2.ok);
    XZ_CHECK_EQ(r1.total_uncompressed, r2.total_uncompressed);
}

XZ_TEST(policy_input_size_cap) {
    const BuiltStream s = build_stream({make_payload(64)}, 4);
    Limits tiny;
    tiny.max_input_bytes = 16;
    const AuditResult r = audit_bytes(s.bytes, tiny);
    XZ_CHECK(!r.ok);
    XZ_CHECK_EQ(r.code, ErrorCode::InputTooLarge);

    Limits disabled;
    disabled.max_input_bytes = 0;
    XZ_CHECK(audit_bytes(s.bytes, disabled).ok);
}
