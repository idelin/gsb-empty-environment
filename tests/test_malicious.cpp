#include "test_framework.hpp"
#include "sample_builder.hpp"
#include "generated_fixtures.hpp"
#include "../src/zstd_audit_internal.hpp"

#include <set>
#include <string>

using namespace zstd_audit;
using namespace zstd_audit_test;

namespace {

void expect_code(const Report& report, Code code, const char* label) {
    if (!has_code(report, code)) {
        std::fprintf(stderr, "[%s] expected code %s; report:\n%s\n",
                     label, code_name(code), report.describe().c_str());
        throw TestFailure(std::string("missing expected finding ") + code_name(code) +
                          " for " + label);
    }
    REQUIRE(!report.accepted);
}

Bytes compressed_block_with_raw_literals(const Bytes& seq_section, std::uint8_t lit_byte = 0x5A) {
    Bytes lit{0x08, lit_byte};  // Raw literals: regen=1
    Bytes payload = lit;
    append_bytes(payload, seq_section);
    return compressed_block(true, payload);
}

Bytes single_compressed_frame(const Bytes& block_body, std::uint8_t fhd = 0x20,
                              std::uint8_t fcs = 100) {
    Bytes tail{fcs};
    return standard_frame(fhd, tail, block_body);
}

}  // namespace

TEST_CASE(bad_magic_is_rejected_with_offset_and_frame) {
    Bytes data = le32_bytes(0x11223344u);
    append_bytes(data, Bytes{0x00, 0x01, 0x02, 0x03});
    Report report = audit(data.data(), data.size());
    expect_code(report, Code::BadMagic, "bad-magic");
    const Finding* f = find_code(report, Code::BadMagic);
    REQUIRE(f != nullptr);
    REQUIRE_EQ(f->offset, 0u);
    REQUIRE_EQ(f->frame, 0);
}

TEST_CASE(truncated_magic_and_empty_input_rejected) {
    Bytes short_magic{0x28, 0xb5};
    Report r1 = audit(short_magic.data(), short_magic.size());
    expect_code(r1, Code::InputTruncated, "short-magic");

    Report r2 = audit(static_cast<const std::uint8_t*>(nullptr), 0);
    expect_code(r2, Code::InputTruncated, "empty");
}

TEST_CASE(skippable_tail_truncation_detected) {
    Bytes payload{'h', 'i'};
    Bytes data = skippable_frame(0x184D2A50u, payload);
    // Rewrite the declared length (bytes 4..7) to 100 while the buffer stays tiny.
    data[4] = 100; data[5] = 0; data[6] = 0; data[7] = 0;
    Report report = audit(data.data(), data.size());
    expect_code(report, Code::SkippableTruncated, "skip-trunc");
    const Finding* f = find_code(report, Code::SkippableTruncated);
    REQUIRE(f != nullptr);
    REQUIRE_EQ(f->offset, data.size());

    // Length 0xFFFFFFFF cannot be satisfied by any real buffer.
    Bytes huge = skippable_frame(0x184D2A5F, Bytes{1, 2, 3});
    huge[4] = 0xff; huge[5] = 0xff; huge[6] = 0xff; huge[7] = 0xff;
    Report r3 = audit(huge.data(), huge.size());
    expect_code(r3, Code::SkippableTruncated, "skip-huge-len");
}

TEST_CASE(skippable_offset_overflow_checked_helper) {
    std::uint64_t out = 0;
    REQUIRE(!zstd_audit::detail::checked_add_u64(UINT64_MAX, 1, out));
    REQUIRE(zstd_audit::detail::checked_add_u64(10, 20, out));
    REQUIRE_EQ(out, 30ull);
}

TEST_CASE(reserved_and_unused_fhd_bits_smuggled) {
    Bytes hello = {'H', 'e', 'l', 'l', 'o'};
    Bytes base = raw_frame_single_byte_fcs(hello);

    Bytes reserved = base;
    reserved[4] = 0x28;  // Single_Segment (0x20) + Reserved bit 3 (0x08)
    Report r1 = audit(reserved.data(), reserved.size());
    expect_code(r1, Code::ReservedBitSet, "reserved-bit");
    REQUIRE(has_code(r1, Code::SingleSegmentSizeConflict) == false);

    Bytes unused = base;
    unused[4] = 0x30;  // Single_Segment + Unused bit 4 (0x10)
    Report r2 = audit(unused.data(), unused.size());
    expect_code(r2, Code::UnusedBitSet, "unused-bit");

    Options relaxed;
    relaxed.reject_unused_bit = false;
    Report r3 = audit(unused.data(), unused.size(), relaxed);
    REQUIRE(r3.accepted);

    // Reserved bit is never relaxed by the unused-bit policy.
    Report r4 = audit(reserved.data(), reserved.size(), relaxed);
    expect_code(r4, Code::ReservedBitSet, "reserved-still-checked");
}

TEST_CASE(window_descriptor_memory_bomb_blocked) {
    Bytes tail{0xF8};  // Window_Log=31, Base=0 -> 2^41 bytes (~2 TiB)
    Bytes abc{'a', 'b', 'c'};
    Bytes body = block_header(true, 0, 3);
    append_bytes(body, abc);
    Bytes frame = standard_frame(0x00, tail, body);
    Report report = audit(frame.data(), frame.size());
    expect_code(report, Code::WindowSizeTooLarge, "window-bomb");
    const Finding* f = find_code(report, Code::WindowSizeTooLarge);
    REQUIRE(f != nullptr);
    REQUIRE_EQ(f->offset, 5u);  // Window_Descriptor byte offset
}

TEST_CASE(content_size_memory_bomb_blocked) {
    Bytes tail;
    put_le64(tail, UINT64_MAX);  // FCS_Flag=3 -> 8-byte FCS
    Bytes frame = standard_frame(0xE0, tail, Bytes{});  // FCS flag 3 + single
    Report report = audit(frame.data(), frame.size());
    expect_code(report, Code::ContentSizeTooLarge, "fcs-bomb");
}

TEST_CASE(single_segment_size_conflict_detected) {
    Bytes payload(11, 0x41);
    Bytes tail{10};  // FCS claims 10
    Bytes body = block_header(true, 0, 11);
    append_bytes(body, payload);
    Bytes frame = standard_frame(0x20, tail, body);
    Report report = audit(frame.data(), frame.size());
    expect_code(report, Code::SingleSegmentSizeConflict, "seg-conflict");
}

TEST_CASE(reserved_block_type_rejected) {
    Bytes tail{0};  // FCS=0
    Bytes body = block_header(true, 3, 0);  // Block_Type=3 reserved
    Bytes frame = standard_frame(0x20, tail, body);
    Report report = audit(frame.data(), frame.size());
    expect_code(report, Code::ReservedBlockType, "reserved-block");
}

TEST_CASE(raw_block_payload_truncation_detected) {
    Bytes tail{5};
    Bytes body = block_header(true, 0, 100);
    append_bytes(body, Bytes{1, 2, 3});  // only 3 of 100 payload bytes
    Bytes frame = standard_frame(0x20, tail, body);
    Report report = audit(frame.data(), frame.size());
    expect_code(report, Code::BlockPayloadTruncated, "raw-trunc");
}

TEST_CASE(rle_block_without_repeated_byte_detected) {
    Bytes tail{50};  // FCS matches declared RLE uncompressed size
    Bytes body = block_header(true, 1, 50);  // RLE: wire payload is 1 byte, absent
    Bytes frame = standard_frame(0x20, tail, body);
    Report report = audit(frame.data(), frame.size());
    expect_code(report, Code::RlePayloadTruncated, "rle-trunc");
}

TEST_CASE(huffman_kraft_violation_detected) {
    // Weights [4,3,2,1,1] -> Kraft scale 16 already exhausted by explicit
    // weights (sum contributions 16), leaving no slot for the implied symbol.
    Bytes lit_header{0x62, 0x00, 0x02};
    Bytes lit_content{0x84, 0x43, 0x21, 0x10, 0xAA, 0xBB, 0xCC, 0xDD};
    Bytes seq{0x01, 0x00, 0x00, 0x00};
    Bytes payload = lit_header;
    append_bytes(payload, lit_content);
    append_bytes(payload, seq);
    Bytes frame = single_compressed_frame(compressed_block(true, payload), 0x20, 6);
    Report report = audit(frame.data(), frame.size());
    expect_code(report, Code::HuffmanKraftInvalid, "kraft-bad");
}

TEST_CASE(huffman_table_truncation_detected) {
    // sf=0 header encoding regen=6, comp=2 (only the Huffman header byte
    // plus one nibble byte are present, while the direct table needs 3).
    Bytes lit_header{0x62, 0x80, 0x00};
    Bytes lit_content{0x84, 0x43};
    Bytes seq{0x01, 0x00, 0x00, 0x00};
    Bytes payload = lit_header;
    append_bytes(payload, lit_content);
    append_bytes(payload, seq);
    Bytes frame = single_compressed_frame(compressed_block(true, payload), 0x20, 1);
    Report report = audit(frame.data(), frame.size());
    expect_code(report, Code::HuffmanHeaderTruncated, "huff-trunc");
}

TEST_CASE(fse_accuracy_log_caps_enforced) {
    // LL table header nibble 5 -> Accuracy_Log=10 > LL maximum 9.
    Bytes seq_ll{0x01, 0x80, 0x05, 0x00, 0x00, 0x00, 0x00};
    Bytes frame_ll = single_compressed_frame(compressed_block_with_raw_literals(seq_ll));
    Report r1 = audit(frame_ll.data(), frame_ll.size());
    expect_code(r1, Code::FseAccuracyLogTooLarge, "ll-log");

    // OF mode = FSE (bits 5-4 = 10 -> modes byte 0x20); table header nibble 4
    // -> Accuracy_Log=9 > OF maximum 8.
    Bytes seq_of{0x01, 0x20, 0x04, 0x00, 0x00, 0x00, 0x00};
    Bytes frame_of = single_compressed_frame(compressed_block_with_raw_literals(seq_of));
    Report r2 = audit(frame_of.data(), frame_of.size());
    expect_code(r2, Code::FseAccuracyLogTooLarge, "of-log");
}

TEST_CASE(repeat_mode_without_prior_table_detected) {
    Bytes seq{0x01, 0xC0, 0x00, 0x00};  // LL=Repeat, no earlier LL table
    Bytes frame = single_compressed_frame(compressed_block_with_raw_literals(seq));
    Report report = audit(frame.data(), frame.size());
    expect_code(report, Code::RepeatWithoutPreviousTable, "repeat-orphan");
    const Finding* f = find_code(report, Code::RepeatWithoutPreviousTable);
    REQUIRE(f != nullptr);
    REQUIRE_EQ(f->block, 0);
}

TEST_CASE(compression_modes_reserved_bits_detected) {
    Bytes seq{0x01, 0x03, 0x00, 0x00};  // low 2 reserved bits set
    Bytes frame = single_compressed_frame(compressed_block_with_raw_literals(seq));
    Report report = audit(frame.data(), frame.size());
    expect_code(report, Code::CompressionModesReservedBits, "modes-reserved");
}

TEST_CASE(treeless_without_previous_huffman_table_detected) {
    // Treeless literals (type 3), sf=0, regen=1, comp=2, two entropy bytes.
    Bytes lit_header{0x13, 0x80, 0x00};
    Bytes lit_content{0xAA, 0xBB};
    Bytes seq{0x01, 0x00, 0x00, 0x00};
    Bytes payload = lit_header;
    append_bytes(payload, lit_content);
    append_bytes(payload, seq);
    Bytes frame = single_compressed_frame(compressed_block(true, payload), 0x20, 1);
    Report report = audit(frame.data(), frame.size());
    expect_code(report, Code::TreelessWithoutPreviousTable, "treeless-orphan");
}

TEST_CASE(fse_parser_rejects_truncated_and_overlog_tables) {
    // White-box parser checks for deterministic malformed table bytes.
    Bytes truncated{0x04};  // header claims log=9 but no count bits follow
    zstd_audit::detail::Cursor cur1(truncated.data(), 0, truncated.size());
    auto r1 = zstd_audit::detail::audit_fse_table(
        cur1, zstd_audit::detail::kMaxLlSymbol, zstd_audit::detail::kMaxLlLog);
    REQUIRE(!r1.ok);
    REQUIRE_EQ(r1.err_code, Code::FseTableTruncated);

    Bytes overlog{0x05, 0x00, 0x00, 0x00};  // nibble 5 -> log=10 > LL max 9
    zstd_audit::detail::Cursor cur2(overlog.data(), 0, overlog.size());
    auto r2 = zstd_audit::detail::audit_fse_table(
        cur2, zstd_audit::detail::kMaxLlSymbol, zstd_audit::detail::kMaxLlLog);
    REQUIRE(!r2.ok);
    REQUIRE_EQ(r2.err_code, Code::FseAccuracyLogTooLarge);

    // A frame-level FSE table cut short by the block boundary is reported.
    Bytes seq{0x01, 0x80, 0x04};  // LL=FSE, header only, block ends right after
    Bytes frame = single_compressed_frame(compressed_block_with_raw_literals(seq));
    Report report = audit(frame.data(), frame.size());
    REQUIRE(!report.accepted);
    REQUIRE(has_code(report, Code::FseTableTruncated) ||
            has_code(report, Code::FseAccuracyLogTooLarge));
}

TEST_CASE(second_frame_bad_magic_reports_frame_number) {
    Bytes hello = {'H', 'e', 'l', 'l', 'o'};
    Bytes good = raw_frame_single_byte_fcs(hello);
    Bytes evil = le32_bytes(0xCAFEBABEu);
    append_bytes(evil, Bytes{0x00, 0x00, 0x00, 0x00});
    Bytes stream = good;
    append_bytes(stream, evil);
    Report report = audit(stream.data(), stream.size());
    REQUIRE(!report.accepted);
    REQUIRE_EQ(report.frames.size(), 2u);
    REQUIRE(report.frames[0].accepted);
    const Finding* f = find_code(report, Code::BadMagic);
    REQUIRE(f != nullptr);
    REQUIRE_EQ(f->frame, 1);
    REQUIRE_EQ(f->offset, good.size());
}

TEST_CASE(mutation_sweep_over_reference_fixtures_never_crashes) {
    static const std::uint8_t values[] = {0x00, 0x01, 0x7f, 0x80, 0xff};
    std::size_t audited = 0;
    for (const auto& fx : test_fixtures::all_fixtures()) {
        Bytes base(fx.data, fx.data + fx.size);
        std::vector<std::size_t> indices = {0, 4, 5, 8};
        if (base.size() > 16) indices.push_back(base.size() / 2);
        indices.push_back(base.size() - 1);
        for (std::size_t idx : indices) {
            if (idx >= base.size()) continue;
            for (std::uint8_t value : values) {
                Bytes mutated = mutate_byte(base, idx, value);
                Report report;
                try {
                    report = audit(mutated.data(), mutated.size());
                } catch (const std::exception& ex) {
                    throw TestFailure(std::string("audit threw on mutated fixture ") + fx.name +
                                       " idx=" + std::to_string(idx) + ": " + ex.what());
                }
                (void)report;
                ++audited;
            }
        }
    }
    REQUIRE(audited > 100);
}
