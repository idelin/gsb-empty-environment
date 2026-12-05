#include "test_framework.hpp"
#include "sample_builder.hpp"
#include "generated_fixtures.hpp"
#include "test_vectors.hpp"

#include <string>

using namespace zstd_audit;
using namespace zstd_audit_test;

namespace {

const TableReport* find_table(const BlockReport& block, const std::string& kind_substr) {
    for (const auto& t : block.tables) {
        if (t.kind.find(kind_substr) != std::string::npos) return &t;
    }
    return nullptr;
}

}  // namespace

TEST_CASE(all_generated_reference_fixtures_accepted) {
    for (const auto& fx : test_fixtures::all_fixtures()) {
        Report report = audit(fx.data, fx.size);
        if (!report.accepted) {
            std::fprintf(stderr, "fixture %s rejected:\n%s\n", fx.name, report.describe().c_str());
            throw TestFailure(std::string("reference fixture rejected: ") + fx.name);
        }
        REQUIRE_EQ(report.input_size, fx.size);
        REQUIRE(!report.frames.empty());
        REQUIRE_EQ(report.frames.back().end, fx.size);
    }
}

TEST_CASE(generated_fixture_structure_matches_expectations) {
    const test_fixtures::Fixture& skip_only = test_fixtures::find_fixture("skippable_only");
    Report r1 = audit(skip_only.data, skip_only.size);
    REQUIRE(r1.accepted);
    REQUIRE_EQ(r1.frames.size(), 1u);
    REQUIRE(r1.frames[0].skippable);
    REQUIRE_EQ(r1.frames[0].magic, 0x184D2A50u);
    REQUIRE_EQ(r1.frames[0].end, skip_only.size);

    const test_fixtures::Fixture& multi = test_fixtures::find_fixture("multi_frame");
    Report r2 = audit(multi.data, multi.size);
    REQUIRE(r2.accepted);
    REQUIRE_EQ(r2.frames.size(), 3u);
    REQUIRE(!r2.frames[0].skippable);
    REQUIRE(r2.frames[1].skippable);
    REQUIRE(!r2.frames[2].skippable);
    REQUIRE_EQ(r2.frames[1].magic, 0x184D2A5Fu);
    REQUIRE_EQ(r2.frames.back().end, multi.size);

    const test_fixtures::Fixture& empty = test_fixtures::find_fixture("empty_content");
    Report r3 = audit(empty.data, empty.size);
    REQUIRE(r3.accepted);
    REQUIRE_EQ(r3.frames.size(), 1u);
    REQUIRE_EQ(r3.frames[0].blocks.size(), 1u);
    REQUIRE_EQ(r3.frames[0].blocks[0].type, 0);
    REQUIRE_EQ(r3.frames[0].blocks[0].block_size, 0u);

    const test_fixtures::Fixture& constant = test_fixtures::find_fixture("constant_500k");
    Report r4 = audit(constant.data, constant.size);
    REQUIRE(r4.accepted);
    REQUIRE_EQ(r4.frames[0].blocks.size(), 4u);
    const auto& blocks = r4.frames[0].blocks;
    REQUIRE_EQ(blocks[0].type, 2);
    REQUIRE_EQ(blocks[0].block_size, 10u);
    REQUIRE_EQ(blocks[0].wire_size, 10u);
    REQUIRE_EQ(blocks[1].type, 1);
    REQUIRE_EQ(blocks[1].block_size, 131072u);
    REQUIRE_EQ(blocks[1].wire_size, 1u);
    REQUIRE_EQ(blocks[2].type, 1);
    REQUIRE_EQ(blocks[2].block_size, 131072u);
    REQUIRE_EQ(blocks[2].wire_size, 1u);
    REQUIRE_EQ(blocks[3].type, 1);
    REQUIRE_EQ(blocks[3].block_size, 106784u);
    REQUIRE_EQ(blocks[3].wire_size, 1u);
    REQUIRE(blocks[3].last);

    const test_fixtures::Fixture& win = test_fixtures::find_fixture("window_log12");
    Report r5 = audit(win.data, win.size);
    REQUIRE(r5.accepted);
    REQUIRE(r5.frames[0].has_window);
    REQUIRE_EQ(r5.frames[0].window_size, 851968ull);
    REQUIRE_EQ(r5.frames[0].blocks.size(), 5u);
    // Blocks 1..4 are Treeless and inherit the block-0 Huffman table.
    for (std::size_t i = 1; i < r5.frames[0].blocks.size(); ++i) {
        const TableReport* t = find_table(r5.frames[0].blocks[i], "huffman-treeless");
        REQUIRE(t != nullptr);
        REQUIRE(t->valid);
    }

    const test_fixtures::Fixture& cksum = test_fixtures::find_fixture("checksum_small");
    Report r6 = audit(cksum.data, cksum.size);
    REQUIRE(r6.accepted);
    REQUIRE(r6.frames[0].content_checksum);
    REQUIRE_EQ(r6.frames[0].end, cksum.size);
}

TEST_CASE(hand_built_raw_and_skippable_frames_pass) {
    Bytes hello = {'H', 'e', 'l', 'l', 'o'};
    Bytes frame = raw_frame_single_byte_fcs(hello);
    Report report = audit(frame.data(), frame.size());
    REQUIRE(report.accepted);
    REQUIRE_EQ(report.frames.size(), 1u);
    REQUIRE_EQ(report.frames[0].blocks.size(), 1u);
    REQUIRE_EQ(report.frames[0].blocks[0].type, 0);
    REQUIRE_EQ(report.frames[0].end, frame.size());

    for (std::uint32_t magic : {0x184D2A50u, 0x184D2A57u, 0x184D2A5Fu}) {
        Bytes skip = skippable_frame(magic, Bytes{'a', 'b', 'c', 'd'});
        Report r = audit(skip.data(), skip.size());
        REQUIRE(r.accepted);
        REQUIRE(r.frames[0].skippable);
        REQUIRE_EQ(r.frames[0].magic, magic);
        REQUIRE_EQ(r.frames[0].end, skip.size());
    }
}

TEST_CASE(hand_built_header_options_pass) {
    Bytes hello = {'H', 'e', 'l', 'l', 'o'};

    // Dictionary_ID_flag = 3 -> 4-byte Dictionary_ID, then 1-byte FCS.
    Bytes tail = le32_bytes(0xDEADBEEFu);
    tail.push_back(static_cast<std::uint8_t>(hello.size()));
    Bytes body = block_header(true, 0, static_cast<std::uint32_t>(hello.size()));
    append_bytes(body, hello);
    Bytes dict_frame = standard_frame(0x23, tail, body);
    Report rd = audit(dict_frame.data(), dict_frame.size());
    REQUIRE(rd.accepted);
    REQUIRE_EQ(rd.frames[0].dictionary_id_flag, 3u);
    REQUIRE_EQ(rd.frames[0].dictionary_id, 0xDEADBEEFull);

    // Content checksum flag -> 4 trailing bytes are consumed.
    Bytes fcs_tail{static_cast<std::uint8_t>(hello.size())};
    Bytes cksum_frame = standard_frame(0x24, fcs_tail, body, true, 0x01020304u);
    Report rc = audit(cksum_frame.data(), cksum_frame.size());
    REQUIRE(rc.accepted);
    REQUIRE(rc.frames[0].content_checksum);
    REQUIRE_EQ(rc.frames[0].end, cksum_frame.size());

    // Non-single-segment frame with Window_Descriptor (wl=10, base=0 -> 1 MiB).
    Bytes wd_tail{0x50};
    Bytes abc = {'a', 'b', 'c'};
    Bytes raw_abc = block_header(true, 0, 3);
    append_bytes(raw_abc, abc);
    Bytes win_frame = standard_frame(0x00, wd_tail, raw_abc);
    Report rw = audit(win_frame.data(), win_frame.size());
    REQUIRE(rw.accepted);
    REQUIRE(rw.frames[0].has_window);
    REQUIRE_EQ(rw.frames[0].window_size, 1u << 20);

    // Unused bit smuggling is rejected by default but allowed by policy.
    Bytes unused_frame = raw_frame_single_byte_fcs(hello, 0x10);
    Report ru = audit(unused_frame.data(), unused_frame.size());
    REQUIRE(!ru.accepted);
    REQUIRE(has_code(ru, Code::UnusedBitSet));
    Options relaxed;
    relaxed.reject_unused_bit = false;
    Report ru2 = audit(unused_frame.data(), unused_frame.size(), relaxed);
    REQUIRE(ru2.accepted);
}

TEST_CASE(direct_huffman_kraft_table_accepted) {
    // RFC 8878 worked weight list [4,3,2,0,1] with implied last weight 1,
    // packed as four-bit nibbles (high nibble first): 43 20 10.
    Bytes lit_header{0x62, 0x00, 0x02};  // type=Compressed, sf=0, regen=6, comp=8
    Bytes lit_content{0x84, 0x43, 0x20, 0x10, 0xAA, 0xBB, 0xCC, 0xDD};
    Bytes seq_section{0x01, 0x00, 0x00, 0x00};  // 1 seq, all predefined, 2 bit bytes
    Bytes payload = lit_header;
    append_bytes(payload, lit_content);
    append_bytes(payload, seq_section);
    // FHD=0x20 (single segment, FCS flag 0) with one-byte FCS=6.
    Bytes header_tail{0x06};
    Bytes body = compressed_block(true, payload);
    Bytes frame = standard_frame(0x20, header_tail, body);

    Report report = audit(frame.data(), frame.size());
    if (!report.accepted) std::fprintf(stderr, "%s\n", report.describe().c_str());
    REQUIRE(report.accepted);
    const BlockReport& block = report.frames[0].blocks[0];
    const TableReport* huff = find_table(block, "huffman-direct");
    REQUIRE(huff != nullptr);
    REQUIRE(huff->kraft_ok);
    REQUIRE(huff->valid);
    REQUIRE_EQ(huff->symbols, 6u);
}

TEST_CASE(repeat_mode_inherits_previous_block_table) {
    const Bytes ll_table(test_vectors::k_fse_ll_balanced,
                         test_vectors::k_fse_ll_balanced + test_vectors::k_fse_ll_balanced_len);

    // Block 0: Raw literals (1 byte) + sequences with LL=FSE custom table.
    Bytes lit_raw{0x08, 0x5A};
    Bytes seq0{0x01, 0x80};  // nbSeq=1; modes: LL=FSE, OF/ML predefined
    append_bytes(seq0, ll_table);
    append_bytes(seq0, Bytes{0x00, 0x00});  // sequence bitstream padding
    Bytes payload0 = lit_raw;
    append_bytes(payload0, seq0);
    Bytes body0 = compressed_block(false, payload0);  // not last

    // Block 1: same literals; LL=Repeat_Mode inherits block 0 table.
    Bytes seq1{0x01, 0xC0, 0x00, 0x00};  // modes: LL=Repeat, OF/ML predefined
    Bytes payload1 = lit_raw;
    append_bytes(payload1, seq1);
    Bytes body1 = compressed_block(true, payload1);  // last

    Bytes header_tail{0x64};  // FCS=100 (compressed blocks make exact sum n/a)
    Bytes body = body0;
    append_bytes(body, body1);
    Bytes frame = standard_frame(0x20, header_tail, body);

    Report report = audit(frame.data(), frame.size());
    if (!report.accepted) std::fprintf(stderr, "%s\n", report.describe().c_str());
    REQUIRE(report.accepted);
    REQUIRE_EQ(report.frames[0].blocks.size(), 2u);
    const TableReport* ll0 = find_table(report.frames[0].blocks[0], "fse-LL");
    REQUIRE(ll0 != nullptr);
    REQUIRE(ll0->valid);
    REQUIRE_EQ(ll0->table_log, 5u);
    REQUIRE_EQ(ll0->probability_sum, 32ll);
    const TableReport* rep = find_table(report.frames[0].blocks[1], "fse-LL-repeat");
    REQUIRE(rep != nullptr);
    REQUIRE(rep->valid);
}

#ifdef ZA_TEST_SOURCE_DIR
TEST_CASE(audit_file_entry_point_works) {
    std::string path = std::string(ZA_TEST_SOURCE_DIR) + "/tests/fixtures/tiny_raw5.zst";
    Report report = audit_file(path);
    REQUIRE(report.accepted);
    REQUIRE_EQ(report.frames.size(), 1u);
    REQUIRE_EQ(report.input_size, 14u);
}
#endif
