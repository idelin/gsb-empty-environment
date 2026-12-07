// Unit tests for the omf386 static detector. A tiny self-contained test
// framework is used so the suite has no third-party dependency.
#include "omf386/omf.hpp"
#include "omf_builder.hpp"

#include <cstdio>
#include <cstdlib>
#include <string>
#include <vector>

namespace {

int g_checks = 0;
int g_failures = 0;

#define CHECK(cond)                                                                              \
    do {                                                                                         \
        ++g_checks;                                                                              \
        if (!(cond)) {                                                                           \
            ++g_failures;                                                                        \
            std::printf("  FAIL %s:%d: CHECK(%s)\n", __FILE__, __LINE__, #cond);               \
        }                                                                                        \
    } while (0)

#define CHECK_EQ(actual, expected)                                                               \
    do {                                                                                         \
        auto _a = (actual);                                                                      \
        auto _e = (expected);                                                                    \
        ++g_checks;                                                                              \
        if (!(_a == _e)) {                                                                      \
            ++g_failures;                                                                        \
            std::printf("  FAIL %s:%d: CHECK_EQ(%s, %s) -> %lld != %lld\n", __FILE__, __LINE__, \
                        #actual, #expected, static_cast<long long>(_a),                         \
                        static_cast<long long>(_e));                                             \
        }                                                                                        \
    } while (0)

struct TestCase {
    const char* name;
    void (*fn)();
};

std::vector<TestCase>& test_registry() {
    static std::vector<TestCase> registry;
    return registry;
}

struct TestRegistrar {
    TestRegistrar(const char* name, void (*fn)()) { test_registry().push_back({name, fn}); }
};

#define TEST(name)                                                                               \
    static void name();                                                                          \
    static TestRegistrar registrar_##name(#name, name);                                          \
    static void name()

using omf386::FindingCode;
using omftest::OmfImage;
using omftest::Writer;

bool has_code(const omf386::ScanReport& report, FindingCode code) {
    return report.find(code) != nullptr;
}

std::size_t count_code(const omf386::ScanReport& report, FindingCode code) {
    std::size_t count = 0;
    for (const auto& f : report.findings)
        if (f.code == code) ++count;
    return count;
}

std::vector<std::uint8_t> pattern_bytes(std::uint8_t from, std::size_t count) {
    std::vector<std::uint8_t> data(count);
    for (std::size_t i = 0; i < count; ++i) data[i] = static_cast<std::uint8_t>(from + i);
    return data;
}

/// Common valid table prefix: THEADR + 5 LNAMES + 2 SEGDEF + GRPDEF + EXTDEF.
/// LNAMES indices: 1=_TEXT 2=CODE 3=DGROUP 4=_DATA 5=DATA.
void emit_common_tables(OmfImage& image) {
    image.theadr("unit");
    image.lnames({"_TEXT", "CODE", "DGROUP", "_DATA", "DATA"});
    image.segdef16(0x68, 64, 1, 2);   // segment 1: _TEXT/CODE, 64 bytes
    image.segdef16(0x68, 32, 4, 5);   // segment 2: _DATA/DATA, 32 bytes
    image.grpdef(3, {2});             // DGROUP contains segment 2
    image.extdef({"_printf"});        // external index 1
}

/// Golden fully-valid module with a thread-defined and an explicit fixup.
OmfImage build_canonical_module() {
    OmfImage image;
    emit_common_tables(image);
    image.pubdef(0, 1, 0, {{"_main", 0, 0}});

    image.ledata(0xA0, 1, 0, pattern_bytes(0x00, 16));

    Writer fixupp_payload;
    // Define target thread slot 0 as T2 -> external index 1 (_printf).
    fixupp_payload.raw(OmfImage::thread_subrecord(false, 2, 0, 1).bytes);
    // Explicit fixup A: LOC=1 (16-bit), offset 0; F0 frame = segment 1;
    // T0 target = segment 1 with zero displacement (FIXDAT = 0x00).
    {
        Writer trailing;
        trailing.index(1);  // frame F0: SEGDEF index 1
        trailing.index(1);   // target T0: SEGDEF index 1
        trailing.u16(0);    // target displacement
        fixupp_payload.raw(OmfImage::fixup_subrecord(0, 1, 0x00, trailing).bytes);
    }
    // Explicit fixup B: references target thread slot 0; frame F3 = the
    // segment containing the location; LOC=1 at offset 4 (FIXDAT = 0x83).
    fixupp_payload.raw(OmfImage::fixup_subrecord(4, 1, 0x83, Writer{}).bytes);

    image.fixupp(fixupp_payload);
    image.modend();
    return image;
}

omf386::ScanReport scan_image(const OmfImage& image,
                               const omf386::ScanOptions& options = {}) {
    return omf386::scan_bytes(image.data(), options);
}

// ---------------------------------------------------------------------------

TEST(test_empty_input_and_frame_errors) {
    omf386::ScanReport empty = omf386::scan_bytes(nullptr, 0);
    CHECK(has_code(empty, FindingCode::EmptyInput));
    CHECK(empty.clean() == false);

    OmfImage truncated_header;
    truncated_header.append_raw({0x80, 0x04});  // header claims 4 bytes len but no body
    omf386::ScanReport tr = scan_image(truncated_header);
    CHECK(has_code(tr, FindingCode::TruncatedFrameHeader));

    OmfImage length_past_eof;
    length_past_eof.append_raw({0x80, 0xFF, 0x00, 0x03, 'M'});  // len=255, stream short
    omf386::ScanReport lp = scan_image(length_past_eof);
    CHECK(has_code(lp, FindingCode::RecordLengthPastEof));
    const auto* finding = lp.find(FindingCode::RecordLengthPastEof);
    CHECK(finding != nullptr);
    if (finding) CHECK(finding->details.at("payload_length") == "255");

    OmfImage canonical = build_canonical_module();
    std::vector<std::uint8_t> corrupted = canonical.data();
    CHECK(corrupted.size() > 8);
    corrupted[4] = static_cast<std::uint8_t>(corrupted[4] ^ 0xFF);  // flip THEADR name byte
    omf386::ScanReport bad_cksum = omf386::scan_bytes(corrupted);
    CHECK(has_code(bad_cksum, FindingCode::BadChecksum));

    omf386::ScanReport good = scan_image(canonical);
    CHECK(!has_code(good, FindingCode::BadChecksum));
}

TEST(test_module_boundary_rules) {
    OmfImage wrong_first;
    wrong_first.lnames({"X"});
    wrong_first.modend();
    omf386::ScanReport r1 = scan_image(wrong_first);
    CHECK(has_code(r1, FindingCode::UnexpectedFirstRecord));

    OmfImage wrong_last;
    wrong_last.theadr("T");
    wrong_last.lnames({"X"});
    omf386::ScanReport r2 = scan_image(wrong_last);
    CHECK(has_code(r2, FindingCode::UnexpectedLastRecord));

    OmfImage trailing_byte = build_canonical_module();
    trailing_byte.append_raw({0xFF});
    omf386::ScanReport r3 = scan_image(trailing_byte);
    CHECK(has_code(r3, FindingCode::TruncatedFrameHeader));
    CHECK_EQ(r3.trailing_bytes, 1u);

    OmfImage trailing_frame = build_canonical_module();
    trailing_frame.append_raw({0x00, 0x00, 0x00, 0x00});  // type 0, len 0, chk 0
    omf386::ScanReport r4 = scan_image(trailing_frame);
    CHECK(has_code(r4, FindingCode::UnexpectedLastRecord));
}

TEST(test_table_maintenance_and_index_encoding) {
    OmfImage canonical = build_canonical_module();
    omf386::ScanReport r = scan_image(canonical);
    CHECK_EQ(r.names.size(), 5u);
    CHECK_EQ(r.names[0].index, 1u);
    CHECK(r.names[0].name == "_TEXT");
    CHECK(r.names[2].name == "DGROUP");

    CHECK_EQ(r.segments.size(), 2u);
    CHECK_EQ(r.segments[0].index, 1u);
    CHECK_EQ(r.segments[0].acbp, 0x68);
    CHECK_EQ(r.segments[0].alignment, 3u);   // PARA
    CHECK_EQ(r.segments[0].combine, 2u);     // PUBLIC
    CHECK(r.segments[0].big == false);
    CHECK_EQ(r.segments[0].length, 64u);
    CHECK(r.segments[0].name == "_TEXT");
    CHECK(r.segments[0].class_name == "CODE");
    CHECK_EQ(r.segments[1].length, 32u);

    CHECK_EQ(r.groups.size(), 1u);
    CHECK(r.groups[0].name == "DGROUP");
    CHECK_EQ(r.groups[0].segment_indices.size(), 1u);
    CHECK_EQ(r.groups[0].segment_indices[0], 2u);
    CHECK_EQ(r.groups[0].member_type_bytes[0], 0xFF);

    CHECK_EQ(r.externals.size(), 1u);
    CHECK_EQ(r.externals[0].index, 1u);
    CHECK(r.externals[0].name == "_printf");

    CHECK_EQ(r.publics.size(), 1u);
    CHECK_EQ(r.publics[0].symbols.size(), 1u);
    CHECK(r.publics[0].symbols[0].name == "_main");
    CHECK_EQ(r.publics[0].symbols[0].segment_index, 1u);

    // 2-byte OMF index encoding ((b0&0x7F)<<8)|b1: index 200 -> 0x80 0xC8.
    OmfImage bad_index;
    bad_index.theadr("T");
    bad_index.lnames({"ONLY"});
    Writer seg_payload;
    seg_payload.u8(0x68);
    seg_payload.u16(16);
    seg_payload.index(200);  // dangling name index
    seg_payload.index(1);
    seg_payload.index(0);
    bad_index.emit(0x98, seg_payload);
    bad_index.modend();
    omf386::ScanReport ri = scan_image(bad_index);
    const auto* name_oob = ri.find(FindingCode::NameIndexOutOfRange);
    CHECK(name_oob != nullptr);
    if (name_oob) CHECK(name_oob->details.at("index") == "200");
}

TEST(test_canonical_module_is_clean) {
    OmfImage canonical = build_canonical_module();
    omf386::ScanReport r = scan_image(canonical);
    if (!r.findings.empty()) {
        std::printf("  canonical module produced %zu findings:\n", r.findings.size());
        for (const auto& f : r.findings)
            std::printf("    %s: %s\n", f.code_name.c_str(), f.message.c_str());
    }
    CHECK(r.findings.empty());
    CHECK(r.clean());
    CHECK_EQ(r.record_count, 10u);
    CHECK_EQ(r.writes.size(), 1u);
    CHECK_EQ(r.writes[0].length, 16u);
    CHECK_EQ(r.patches.size(), 2u);
    CHECK(r.threads[0][0].defined);
    CHECK_EQ(r.threads[0][0].slot, 0u);
}

TEST(test_lidata_simple_and_benign_nesting) {
    OmfImage simple;
    emit_common_tables(simple);
    simple.lidata(0xA2, 1, 0, OmfImage::lidata_leaf(10, {0xAA, 0xBB}));
    simple.modend();
    omf386::ScanReport rs = scan_image(simple);
    CHECK(!has_code(rs, FindingCode::LidataDepthExceeded));
    CHECK(!has_code(rs, FindingCode::LidataCountOverflow));
    CHECK(!has_code(rs, FindingCode::LidataExpansionBomb));
    CHECK_EQ(rs.writes.size(), 1u);
    CHECK(rs.writes[0].is_lidata);
    CHECK_EQ(rs.writes[0].length, 20u);  // 10 repeats * 2 pattern bytes
    CHECK(rs.clean());

    OmfImage nested;
    emit_common_tables(nested);
    Writer tree = OmfImage::lidata_chain_node(
        2, OmfImage::lidata_leaf(3, {0xCC}));  // 2 * (3 * 1) = 6 bytes
    nested.lidata(0xA2, 1, 0, tree);
    nested.modend();
    omf386::ScanReport rn = scan_image(nested);
    CHECK(!has_code(rn, FindingCode::LidataExpansionBomb));
    CHECK_EQ(rn.writes.size(), 1u);
    CHECK_EQ(rn.writes[0].length, 6u);
    CHECK(rn.clean());
}

TEST(test_lidata_recursive_depth_bomb) {
    OmfImage bomb;
    emit_common_tables(bomb);
    bomb.lidata(0xA2, 1, 0, OmfImage::lidata_chain(128, 1));
    bomb.modend();
    omf386::ScanReport r = scan_image(bomb);  // default depth limit 64
    CHECK(has_code(r, FindingCode::LidataDepthExceeded));
    const auto* depth = r.find(FindingCode::LidataDepthExceeded);
    if (depth) CHECK(depth->details.at("max_depth") == "64");

    omf386::ScanOptions tight;
    tight.max_lidata_depth = 10;
    omf386::ScanReport r2 = scan_image(bomb, tight);
    CHECK(has_code(r2, FindingCode::LidataDepthExceeded));

    // A shallow chain with a loose limit must not trigger the depth rule.
    OmfImage shallow;
    emit_common_tables(shallow);
    shallow.lidata(0xA2, 1, 0, OmfImage::lidata_chain(4, 1));
    shallow.modend();
    omf386::ScanReport r3 = scan_image(shallow);
    CHECK(!has_code(r3, FindingCode::LidataDepthExceeded));
}

TEST(test_lidata_count_overflow) {
    OmfImage bomb;
    emit_common_tables(bomb);
    // 5 nested repeat nodes each with count 65535: 65535^5 > 2^64.
    bomb.lidata(0xA2, 1, 0, OmfImage::lidata_chain(5, 65535));
    bomb.modend();
    omf386::ScanReport r = scan_image(bomb);
    CHECK(has_code(r, FindingCode::LidataCountOverflow));
    CHECK(count_code(r, FindingCode::LidataCountOverflow) >= 1u);
}

TEST(test_lidata_expansion_bomb_cap) {
    OmfImage bomb;
    emit_common_tables(bomb);
    // 65535^2 = 4,294,836,225 expanded bytes (~4 GiB), no u64 overflow.
    bomb.lidata(0xA2, 1, 0, OmfImage::lidata_chain(2, 65535));
    bomb.modend();
    omf386::ScanReport r = scan_image(bomb);
    CHECK(has_code(r, FindingCode::LidataExpansionBomb));
    const auto* bomb_finding = r.find(FindingCode::LidataExpansionBomb);
    if (bomb_finding) CHECK(bomb_finding->details.at("expanded_bytes") == "4294836225");

    // Raising the cap above the exact expansion suppresses the bomb rule;
    // the small declared segment still catches the write out of bounds.
    omf386::ScanOptions loose_cap;
    loose_cap.max_lidata_expanded_bytes = 5ull * 1024ull * 1024ull * 1024ull;
    omf386::ScanReport r2 = scan_image(bomb, loose_cap);
    CHECK(!has_code(r2, FindingCode::LidataExpansionBomb));
    CHECK(has_code(r2, FindingCode::DataWriteOutOfSegment));
}

TEST(test_segment_write_out_of_bounds) {
    OmfImage oob;
    oob.theadr("T");
    oob.lnames({"_TEXT", "CODE"});
    oob.segdef16(0x68, 16, 1, 2);  // segment 1 declared length 16
    oob.ledata(0xA0, 1, 8, pattern_bytes(0x01, 32));  // [8,40)
    oob.modend();
    omf386::ScanReport r = scan_image(oob);
    CHECK(has_code(r, FindingCode::DataWriteOutOfSegment));
    const auto* f = r.find(FindingCode::DataWriteOutOfSegment);
    if (f) {
        CHECK(f->details.at("segment_length") == "16");
        CHECK(f->details.at("write_end") == "40");
        CHECK(f->details.at("overrun_bytes") == "24");
    }

    OmfImage offset_oob;
    offset_oob.theadr("T");
    offset_oob.lnames({"_TEXT", "CODE"});
    offset_oob.segdef16(0x68, 16, 1, 2);
    offset_oob.ledata(0xA0, 1, 100, {0x90});
    offset_oob.modend();
    omf386::ScanReport r2 = scan_image(offset_oob);
    CHECK(has_code(r2, FindingCode::DataWriteOutOfSegment));

    OmfImage lidata_oob;
    lidata_oob.theadr("T");
    lidata_oob.lnames({"_TEXT", "CODE"});
    lidata_oob.segdef16(0x68, 16, 1, 2);
    lidata_oob.lidata(0xA2, 1, 0, OmfImage::lidata_leaf(100, {0x00}));  // 100 bytes
    lidata_oob.modend();
    omf386::ScanReport r3 = scan_image(lidata_oob);
    CHECK(has_code(r3, FindingCode::DataWriteOutOfSegment));

    // Data record referencing a missing segment index.
    OmfImage bad_seg;
    bad_seg.theadr("T");
    bad_seg.lnames({"_TEXT", "CODE"});
    bad_seg.segdef16(0x68, 64, 1, 2);
    bad_seg.ledata(0xA0, 9, 0, {0x01, 0x02});
    bad_seg.modend();
    omf386::ScanReport r4 = scan_image(bad_seg);
    CHECK(has_code(r4, FindingCode::SegmentIndexOutOfRange));
}

TEST(test_segment_overlapping_writes) {
    OmfImage overlap;
    overlap.theadr("T");
    overlap.lnames({"_TEXT", "CODE"});
    overlap.segdef16(0x68, 256, 1, 2);
    overlap.ledata(0xA0, 1, 0, pattern_bytes(0, 8));   // [0,8)
    overlap.ledata(0xA0, 1, 4, pattern_bytes(0, 8));   // [4,12) overlaps
    overlap.modend();
    omf386::ScanReport r = scan_image(overlap);
    CHECK(has_code(r, FindingCode::DataOverlapWrite));

    OmfImage adjacent;
    adjacent.theadr("T");
    adjacent.lnames({"_TEXT", "CODE"});
    adjacent.segdef16(0x68, 256, 1, 2);
    adjacent.ledata(0xA0, 1, 0, pattern_bytes(0, 4));   // [0,4)
    adjacent.ledata(0xA0, 1, 4, pattern_bytes(0, 4));  // [4,8) adjacent
    adjacent.modend();
    omf386::ScanReport r2 = scan_image(adjacent);
    CHECK(!has_code(r2, FindingCode::DataOverlapWrite));
    CHECK(r2.clean());
}

TEST(test_fixup_uninitialized_thread) {
    // Negative case 1: explicit fixup references undefined target thread 0.
    OmfImage target_uninit;
    emit_common_tables(target_uninit);
    target_uninit.ledata(0xA0, 1, 0, pattern_bytes(0, 16));
    {
        Writer payload;
        payload.raw(OmfImage::fixup_subrecord(4, 1, 0x83, Writer{}).bytes);
        target_uninit.fixupp(payload);
    }
    target_uninit.modend();
    omf386::ScanReport r = scan_image(target_uninit);
    const auto* ut = r.find(FindingCode::FixuppUninitializedThread);
    CHECK(ut != nullptr);
    if (ut) {
        CHECK(ut->details.at("thread_kind") == "target");
        CHECK(ut->details.at("slot") == "0");
    }

    // Negative case 2: F=1 references undefined frame thread slot 0.
    OmfImage frame_uninit;
    emit_common_tables(frame_uninit);
    frame_uninit.ledata(0xA0, 1, 0, pattern_bytes(0, 16));
    {
        Writer trailing;
        trailing.index(1);  // explicit T0 target = segment 1
        trailing.u16(0);    // displacement
        Writer payload;
        payload.raw(OmfImage::fixup_subrecord(0, 1, 0x40, trailing).bytes);
        frame_uninit.fixupp(payload);
    }
    frame_uninit.modend();
    omf386::ScanReport rf = scan_image(frame_uninit);
    const auto* uf = rf.find(FindingCode::FixuppUninitializedThread);
    CHECK(uf != nullptr);
    if (uf) CHECK(uf->details.at("thread_kind") == "frame");

    // Positive case: define target thread slot 0 first; reference is valid.
    OmfImage initialized;
    emit_common_tables(initialized);
    initialized.ledata(0xA0, 1, 0, pattern_bytes(0, 16));
    {
        Writer payload;
        payload.raw(OmfImage::thread_subrecord(false, 2, 0, 1).bytes);
        payload.raw(OmfImage::fixup_subrecord(4, 1, 0x83, Writer{}).bytes);
        initialized.fixupp(payload);
    }
    initialized.modend();
    omf386::ScanReport ri = scan_image(initialized);
    CHECK(!has_code(ri, FindingCode::FixuppUninitializedThread));
    CHECK(ri.clean());
}

TEST(test_fixup_index_out_of_range) {
    OmfImage bad_target;
    emit_common_tables(bad_target);
    bad_target.ledata(0xA0, 1, 0, pattern_bytes(0, 16));
    {
        Writer trailing;
        trailing.index(1);   // frame F0 = segment 1 (valid)
        trailing.index(99);  // target T2 = external 99 (table has 1)
        trailing.u16(0);     // displacement
        Writer payload;
        payload.raw(OmfImage::fixup_subrecord(0, 1, 0x10, trailing).bytes);  // FIXDAT T0? no: 0x10 = T2
        bad_target.fixupp(payload);
    }
    bad_target.modend();
    omf386::ScanReport r = scan_image(bad_target);
    CHECK(has_code(r, FindingCode::ExternalIndexOutOfRange));
    CHECK(has_code(r, FindingCode::FixuppIndexOutOfRange));

    OmfImage bad_frame_thread;
    emit_common_tables(bad_frame_thread);
    bad_frame_thread.ledata(0xA0, 1, 0, pattern_bytes(0, 16));
    // Frame thread slot 0, method F1 (GRPDEF index), index 7 but only 1 group.
    bad_frame_thread.fixupp(OmfImage::thread_subrecord(true, 1, 0, 7));
    bad_frame_thread.modend();
    omf386::ScanReport r2 = scan_image(bad_frame_thread);
    CHECK(has_code(r2, FindingCode::GroupIndexOutOfRange));
    CHECK(has_code(r2, FindingCode::FixuppIndexOutOfRange));
}

TEST(test_fixup_orphan_detection) {
    // Explicit fixup with no preceding data record -> orphan. The referenced
    // thread is defined inside the same FIXUPP to isolate the orphan rule.
    OmfImage orphan;
    emit_common_tables(orphan);
    {
        Writer payload;
        payload.raw(OmfImage::thread_subrecord(false, 3, 0).bytes);  // define target slot 0
        payload.raw(OmfImage::fixup_subrecord(0, 1, 0x83, Writer{}).bytes);
        orphan.fixupp(payload);
    }
    orphan.modend();
    omf386::ScanReport r = scan_image(orphan);
    CHECK(has_code(r, FindingCode::FixuppOrphan));
    CHECK(!has_code(r, FindingCode::FixuppUninitializedThread));

    // A FIXUPP containing only THREAD subrecords is legal without data.
    OmfImage thread_only;
    emit_common_tables(thread_only);
    thread_only.fixupp(OmfImage::thread_subrecord(false, 2, 0, 1));
    thread_only.modend();
    omf386::ScanReport r2 = scan_image(thread_only);
    CHECK(!has_code(r2, FindingCode::FixuppOrphan));
}

TEST(test_patch_boundary_and_overlap) {
    // Two overlapping 2-byte patches at offsets 0 and 1 in a 16-byte record.
    OmfImage overlap;
    emit_common_tables(overlap);
    overlap.ledata(0xA0, 1, 0, pattern_bytes(0, 16));
    {
        Writer payload;
        payload.raw(OmfImage::thread_subrecord(false, 3, 0).bytes);  // validates thread refs
        payload.raw(OmfImage::fixup_subrecord(0, 1, 0x83, Writer{}).bytes);  // [0,2)
        payload.raw(OmfImage::fixup_subrecord(1, 1, 0x83, Writer{}).bytes);  // [1,3)
        overlap.fixupp(payload);
    }
    overlap.modend();
    omf386::ScanReport r = scan_image(overlap);
    CHECK(has_code(r, FindingCode::FixuppPatchOverlap));
    CHECK_EQ(r.patches.size(), 2u);
    CHECK_EQ(r.patches[0].width, 2u);
    CHECK_EQ(r.patches[1].location_offset, 1u);

    // Patch whose end crosses the 16-byte data boundary.
    OmfImage oob;
    emit_common_tables(oob);
    oob.ledata(0xA0, 1, 0, pattern_bytes(0, 16));
    {
        Writer payload;
        payload.raw(OmfImage::thread_subrecord(false, 3, 0).bytes);
        payload.raw(OmfImage::fixup_subrecord(15, 1, 0x83, Writer{}).bytes);  // [15,17)
        oob.fixupp(payload);
    }
    oob.modend();
    omf386::ScanReport r2 = scan_image(oob);
    const auto* po = r2.find(FindingCode::FixuppPatchOutOfData);
    CHECK(po != nullptr);
    if (po) {
        CHECK(po->details.at("patch_end") == "17");
        CHECK(po->details.at("data_content_length") == "16");
        CHECK(po->details.at("target_width") == "2");
    }
    CHECK(!has_code(r2, FindingCode::FixuppPatchOverlap));

    // Width table: LOC=11 is a 6-byte 48-bit pointer; [10,16) fits exactly.
    OmfImage width6_fit;
    emit_common_tables(width6_fit);
    width6_fit.ledata(0xA0, 1, 0, pattern_bytes(0, 16));
    {
        Writer payload;
        payload.raw(OmfImage::thread_subrecord(false, 3, 0).bytes);
        payload.raw(OmfImage::fixup_subrecord(10, 11, 0x83, Writer{}).bytes);  // width 6
        width6_fit.fixupp(payload);
    }
    width6_fit.modend();
    omf386::ScanReport r3 = scan_image(width6_fit);
    CHECK_EQ(r3.patches.size(), 1u);
    CHECK_EQ(r3.patches[0].width, 6u);
    CHECK(!has_code(r3, FindingCode::FixuppPatchOutOfData));

    // Same 6-byte patch at offset 11 crosses the boundary.
    OmfImage width6_oob;
    emit_common_tables(width6_oob);
    width6_oob.ledata(0xA0, 1, 0, pattern_bytes(0, 16));
    {
        Writer payload;
        payload.raw(OmfImage::thread_subrecord(false, 3, 0).bytes);
        payload.raw(OmfImage::fixup_subrecord(11, 11, 0x83, Writer{}).bytes);  // [11,17)
        width6_oob.fixupp(payload);
    }
    width6_oob.modend();
    omf386::ScanReport r4 = scan_image(width6_oob);
    CHECK(has_code(r4, FindingCode::FixuppPatchOutOfData));
}

TEST(test_all_eight_thread_slots) {
    OmfImage image;
    emit_common_tables(image);
    image.ledata(0xA0, 1, 0, pattern_bytes(0, 16));

    Writer definitions;
    for (std::uint8_t slot = 0; slot < 4; ++slot) {
        definitions.raw(OmfImage::thread_subrecord(false, 3, slot).bytes);  // target slots
        definitions.raw(OmfImage::thread_subrecord(true, 3, slot).bytes);   // frame slots
    }
    image.fixupp(definitions);

    // One fixup referencing target slot 3 and frame slot 3 simultaneously.
    {
        Writer payload;
        // FIXDAT: T=1 F=1, target field = 3 (bits 4..3), frame field = 3.
        Writer sub = OmfImage::fixup_subrecord(0, 0 /*LOC=0 -> width1*/, 0xDB, Writer{});
        payload.raw(sub.bytes);
        image.fixupp(payload);
    }
    image.modend();

    omf386::ScanReport r = scan_image(image);
    for (std::uint32_t slot = 0; slot < 4; ++slot) {
        CHECK(r.threads[0][slot].defined);
        CHECK(r.threads[1][slot].defined);
    }
    CHECK(!has_code(r, FindingCode::FixuppUninitializedThread));
    CHECK(r.clean());
}

TEST(test_json_report_contains_structured_findings) {
    OmfImage bomb;
    emit_common_tables(bomb);
    bomb.lidata(0xA2, 1, 0, OmfImage::lidata_chain(5, 65535));
    bomb.modend();
    omf386::ScanReport r = scan_image(bomb);
    std::string json = r.to_json();
    CHECK(json.find("\"schema\": \"omf386-scan/1\"") != std::string::npos);
    CHECK(json.find("OMF_LIDATA_COUNT_OVERFLOW") != std::string::npos);
    CHECK(json.find("\"findings\": [") != std::string::npos);
    CHECK(json.find("\"tables\": {") != std::string::npos);
    CHECK(json.find("\"threads\"") != std::string::npos);

    // Special characters in names are escaped.
    OmfImage weird;
    weird.theadr("T");
    weird.lnames({std::string("a\"b\\c\n")});
    weird.modend();
    omf386::ScanReport r2 = scan_image(weird);
    std::string j2 = r2.to_json();
    CHECK(j2.find("a\\\"b\\\\c\\n") != std::string::npos);
}

TEST(test_random_and_truncated_inputs_do_not_crash) {
    std::uint32_t state = 0x12345678u;
    auto rng = [&state]() -> std::uint32_t {
        state ^= state << 13;
        state ^= state >> 17;
        state ^= state << 5;
        return state;
    };
    OmfImage canonical = build_canonical_module();
    const auto& base = canonical.data();

    for (int iteration = 0; iteration < 300; ++iteration) {
        std::vector<std::uint8_t> input;
        int mode = iteration % 3;
        if (mode == 0) {
            std::size_t length = rng() % 600;
            input.resize(length);
            for (auto& byte : input) byte = static_cast<std::uint8_t>(rng() & 0xFFu);
        } else if (mode == 1) {
            input = base;
            std::size_t cuts = rng() % 5;
            for (std::size_t c = 0; c < cuts && !input.empty(); ++c) {
                std::size_t cut = rng() % (input.size() + 1);
                input.resize(cut);
            }
        } else {
            input = base;
            std::size_t mutations = rng() % 8;
            for (std::size_t m = 0; m < mutations && !input.empty(); ++m) {
                input[rng() % input.size()] = static_cast<std::uint8_t>(rng() & 0xFFu);
            }
        }
        omf386::ScanReport r = omf386::scan_bytes(input);
        for (const auto& f : r.findings) {
            CHECK(!f.code_name.empty());
            CHECK(f.code_name.rfind("OMF_", 0) == 0);
        }
        std::string json = r.to_json();
        CHECK(!json.empty());
    }
}

}  // namespace

int main() {
    std::printf("omf386 unit tests: %zu cases\n", test_registry().size());
    for (const auto& test_case : test_registry()) {
        int before = g_failures;
        std::printf("[RUN] %s\n", test_case.name);
        test_case.fn();
        if (g_failures == before) std::printf("[PASS] %s\n", test_case.name);
        else std::printf("[FAIL] %s (%d checks failed so far)\n", test_case.name, g_failures);
    }
    std::printf("\n%d checks, %d failures\n", g_checks, g_failures);
    return g_failures == 0 ? 0 : 1;
}
