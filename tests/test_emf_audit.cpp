// Unit tests for emf_audit. Zero external test framework: a tiny assertion
// harness plus a hand-rolled EMF stream builder (see emf_builder.hpp).

#include "emf_audit/emf_audit.hpp"
#include "emf_builder.hpp"

#include <cstdint>
#include <iostream>
#include <string>
#include <vector>

using namespace emf_audit;
using namespace emf_test;

namespace {

int g_checks = 0;
int g_failures = 0;

#define EMF_CHECK(cond)                                                                          \
    do {                                                                                         \
        ++g_checks;                                                                              \
        if (!(cond)) {                                                                           \
            ++g_failures;                                                                        \
            std::cerr << "  CHECK FAILED: " #cond " at " __FILE__ ":" << __LINE__ << '\n';      \
        }                                                                                        \
    } while (0)

#define EMF_CHECK_EQ(a, b)                                                                       \
    do {                                                                                         \
        auto emf_va_ = (a);                                                                     \
        auto emf_vb_ = (b);                                                                     \
        ++g_checks;                                                                              \
        if (!(emf_va_ == emf_vb_)) {                                                            \
            ++g_failures;                                                                        \
            std::cerr << "  CHECK_EQ FAILED: " #a " (" << emf_va_ << ") != " #b " (" << emf_vb_ \
                      << ") at " << __FILE__ << ":" << __LINE__ << '\n';                         \
        }                                                                                        \
    } while (0)

const Finding* findCode(const Report& report, FindingCode code) {
    for (const Finding& f : report.findings) {
        if (f.code == code) return &f;
    }
    return nullptr;
}

bool hasCode(const Report& report, FindingCode code) {
    return findCode(report, code) != nullptr;
}

// The canonical, fully coherent benign EMF used by the "valid stream" test.
// Layout (10 records, nHandles=3):
//   0 EMR_HEADER(88)
//   1 EMR_CREATEBRUSHINDIRECT ih=1 (24)
//   2 EMR_CREATEPEN ih=2 (28)
//   3 EMR_SELECTOBJECT ih=1 (12)
//   4 EMR_SELECTOBJECT stock 0x80000007 (12)
//   5 EMR_STRETCHDIBITS 4x2@32bpp (152)
//   6 EMR_POLYPOLYGON 2 polygons / 5 points (80)
//   7 EMR_DELETEOBJECT ih=1 (12)
//   8 EMR_DELETEOBJECT ih=2 (12)
//   9 EMR_EOF nSizeLast=12 (12)
std::vector<std::uint8_t> build_valid_emf() {
    EmfStream s;
    add_create_brush(s, 1);
    add_create_pen(s, 2);
    add_select(s, 1);
    add_select(s, STOCK_OBJECT_FLAG | 0x00000007u); // NULL_PEN stock

    DibSpec dib; // 4x2, 32bpp -> stride 16, total 32 == cbBits
    add_stretch_dib(s, dib);

    add_polypolygon(s, {3u, 2u},
                    {Point{0, 0}, Point{10, 0}, Point{10, 10},
                     Point{0, 0}, Point{5, 5}});

    add_delete(s, 1);
    add_delete(s, 2);
    add_eof(s);
    return s.build(/*n_handles=*/3);
}

// ---------------------------------------------------------------------------
// Valid streams
// ---------------------------------------------------------------------------

void test_valid_emf_stream_clean() {
    const std::vector<std::uint8_t> bytes = build_valid_emf();
    EMF_CHECK_EQ(bytes.size(), 432u);

    Report r1 = audit_emf(bytes);
    EMF_CHECK(r1.clean());
    if (!r1.clean()) {
        std::cerr << r1.to_text();
    }
    EMF_CHECK(!r1.has_threats());
    EMF_CHECK_EQ(r1.stats.records_visited, 10u);
    EMF_CHECK(r1.stats.reached_eof);
    EMF_CHECK_EQ(r1.stats.header_records, 10u);
    EMF_CHECK_EQ(r1.stats.header_handles, 3u);
    EMF_CHECK_EQ(r1.stats.header_bytes, 432u);
    EMF_CHECK_EQ(r1.stats.consumed_bytes, 432u);
    EMF_CHECK_EQ(r1.stats.objects_created, 2u);
    EMF_CHECK_EQ(r1.stats.select_object_calls, 2u);
    EMF_CHECK_EQ(r1.stats.stock_object_selects, 1u);
    EMF_CHECK_EQ(r1.stats.delete_object_calls, 2u);
    EMF_CHECK_EQ(r1.stats.dib_records_audited, 1u);
    EMF_CHECK_EQ(r1.stats.polygon_records_audited, 1u);

    Report r2 = audit_emf(bytes.data(), bytes.size());
    EMF_CHECK(r2.clean());

    const std::string text = r1.to_text();
    EMF_CHECK(text.find("CLEAN") != std::string::npos);
    const std::string json = r1.to_json();
    EMF_CHECK(json.find("\"finding_count\":0") != std::string::npos);
    EMF_CHECK(json.find("\"has_threats\":false") != std::string::npos);
    EMF_CHECK(json.find("\"code\":\"HandleUseAfterFree\"") == std::string::npos);
}

void test_valid_dib_variants_clean() {
    EmfStream s;
    DibSpec stretch;
    add_stretch_dib(s, stretch);
    DibSpec setdib;
    setdib.width = 3;
    setdib.height = 2;
    setdib.bit_count = 24;
    // 3*24 bits -> rowBits 72 -> aligned stride 12; total 24.
    setdib.cb_bits = 24;
    add_setdibits(s, setdib);
    DibSpec bitblt;
    bitblt.width = 1;
    bitblt.height = 1;
    bitblt.bit_count = 1; // stride 4, total 4
    bitblt.cb_bits = 4;
    add_bitblt_dib(s, bitblt);
    add_polypolygon16(s, {2u}, {{{1, 1}, {2, 2}}});
    add_eof(s);

    Report r = audit_emf(s.build(1));
    EMF_CHECK(r.clean());
    if (!r.clean()) std::cerr << r.to_text();
    EMF_CHECK_EQ(r.stats.dib_records_audited, 3u);
    EMF_CHECK_EQ(r.stats.polygon_records_audited, 1u);
}

void test_valid_minimal_eof_only() {
    EmfStream s;
    add_eof(s);
    Report r = audit_emf(s.build(1));
    // Header + EOF = 2 records; nHandles=1 with no handle references.
    EMF_CHECK(r.clean());
    if (!r.clean()) std::cerr << r.to_text();
    EMF_CHECK_EQ(r.stats.records_visited, 2u);
    EMF_CHECK(r.stats.reached_eof);
}

// ---------------------------------------------------------------------------
// Header / stream traversal
// ---------------------------------------------------------------------------

void test_header_validation() {
    EMF_CHECK(hasCode(audit_emf(std::vector<std::uint8_t>{}), FindingCode::InputEmpty));

    const std::vector<std::uint8_t> short_buf(4, 0);
    EMF_CHECK(hasCode(audit_emf(short_buf), FindingCode::InputTooShort));

    // First record is not EMR_HEADER.
    std::vector<std::uint8_t> not_header = {0x02, 0x00, 0x00, 0x00,
                                           0x08, 0x00, 0x00, 0x00};
    Report rnh = audit_emf(not_header);
    EMF_CHECK(hasCode(rnh, FindingCode::FirstRecordNotHeader));
    EMF_CHECK_EQ(rnh.findings.size(), 1u);

    // Bad signature (mutate canonical header-only stream).
    EmfStream s1;
    std::vector<std::uint8_t> bad_sig = s1.build(1);
    bad_sig[40] = 0x00; // corrupt dSignature low byte
    EMF_CHECK(hasCode(audit_emf(bad_sig), FindingCode::BadSignature));

    // Bad version.
    EmfStream s2;
    std::vector<std::uint8_t> bad_ver = s2.build(1);
    bad_ver[46] = 0x00; // nVersion 0x00010000 has the 0x01 byte at offset 46
    EMF_CHECK(hasCode(audit_emf(bad_ver), FindingCode::BadVersion));

    // nBytes larger than the input.
    EmfStream s3;
    std::vector<std::uint8_t> big_bytes = s3.build(1);
    big_bytes[48] = 0xFF;
    big_bytes[49] = 0xFF;
    big_bytes[50] = 0xFF;
    big_bytes[51] = 0xFF;
    Report rb = audit_emf(big_bytes);
    EMF_CHECK(hasCode(rb, FindingCode::HeaderBytesExceedsInput));

    // Header iSize below 88.
    EmfStream s4;
    std::vector<std::uint8_t> small_hdr = s4.build(1);
    small_hdr[4] = 80; // iSize = 80 (< 88)
    EMF_CHECK(hasCode(audit_emf(small_hdr), FindingCode::HeaderSizeTooSmall));

    // Header iSize not 4-byte aligned (90).
    EmfStream s5;
    std::vector<std::uint8_t> unaligned_hdr = s5.build(1);
    unaligned_hdr[4] = 90;
    unaligned_hdr[5] = 0;
    unaligned_hdr[6] = 0;
    unaligned_hdr[7] = 0;
    Report ru = audit_emf(unaligned_hdr);
    EMF_CHECK(ru.count(FindingCode::RecordSizeNotAligned) >= 1u);
}

void test_record_size_alignment_and_bounds() {
    // Misaligned iSize=10 record that exactly fills its declared extent and
    // is the last record: must flag alignment, then report missing EOF.
    EmfStream aligned;
    aligned.u32(0x00000012u); // EMR_SETBKMODE
    aligned.u32(10);          // declared iSize: not multiple of 4
    aligned.zeros(2);         // actual record total == 10 bytes
    std::vector<std::uint8_t> v = aligned.build(1, /*nBytes*/ 98, /*nRecords*/ 2);
    Report r = audit_emf(v);
    EMF_CHECK_EQ(r.count(FindingCode::RecordSizeNotAligned), 1u);
    EMF_CHECK(hasCode(r, FindingCode::UnterminatedStream));
    EMF_CHECK(!r.stats.reached_eof);

    // iSize < 8 must be detected and the walker must terminate.
    EmfStream tiny;
    tiny.u32(0x00000012u);
    tiny.u32(4); // iSize == 4
    std::vector<std::uint8_t> vt = tiny.build(1, 96, 2);
    Report rt = audit_emf(vt);
    EMF_CHECK(hasCode(rt, FindingCode::RecordSizeTooSmall));

    // Declared record end far beyond nBytes and input.
    EmfStream oob;
    oob.raw_record(0x00000012u, 1000, std::vector<std::uint8_t>{0x03, 0, 0, 0});
    std::vector<std::uint8_t> vo = oob.build(1, /*nBytes*/ 100, /*nRecords*/ 2);
    Report ro = audit_emf(vo);
    EMF_CHECK(hasCode(ro, FindingCode::RecordExceedsNBytes));
    EMF_CHECK(hasCode(ro, FindingCode::TruncatedRecord));
}

void test_missing_eof_detected() {
    EmfStream s;
    add_set_bk_mode(s);
    // No EMR_EOF. nRecords matches the two records actually walked so the
    // only structural defect is the missing terminator.
    Report r = audit_emf(s.build(1));
    EMF_CHECK(!r.stats.reached_eof);
    EMF_CHECK(hasCode(r, FindingCode::UnterminatedStream));
    EMF_CHECK(r.has_threats());
}

void test_record_count_mismatch() {
    EmfStream s;
    add_set_bk_mode(s);
    add_eof(s);
    std::vector<std::uint8_t> v = s.build(1, 0, /*nRecords override*/ 99);
    Report r = audit_emf(v);
    const Finding* f = findCode(r, FindingCode::RecordCountMismatch);
    EMF_CHECK(f != nullptr);
    if (f) {
        EMF_CHECK_EQ(f->value_a, 3u); // header + SETBKMODE + EOF
        EMF_CHECK_EQ(f->value_b, 99u);
    }
}

void test_eof_sizelast_mismatch() {
    EmfStream s;
    add_set_bk_mode(s);
    add_eof(s, /*size_last=*/999);
    Report r = audit_emf(s.build(1));
    const Finding* f = findCode(r, FindingCode::EofSizeLastMismatch);
    EMF_CHECK(f != nullptr);
    if (f) {
        EMF_CHECK_EQ(f->value_a, 999u);
        EMF_CHECK_EQ(f->value_b, 12u);
    }
}

void test_eof_canonical_20_byte_layout_clean() {
    // Real-world EMR_EOF from the [MS-EMF] example: Size=0x14 with palette
    // locators and SizeLast as the final DWORD. The auditor must read
    // SizeLast from the record tail and accept it.
    EmfStream s;
    add_set_bk_mode(s);
    add_eof_canonical20(s);
    Report r = audit_emf(s.build(1));
    EMF_CHECK(r.clean());
    if (!r.clean()) std::cerr << r.to_text();
    EMF_CHECK(r.stats.reached_eof);
    EMF_CHECK_EQ(r.stats.records_visited, 3u); // header + SETBKMODE + EOF
    EMF_CHECK_EQ(r.stats.header_bytes, 88u + 12u + 20u);
}

// ---------------------------------------------------------------------------
// Handle table
// ---------------------------------------------------------------------------

void test_handle_index_out_of_range() {
    EmfStream s;
    add_create_brush(s, 0);                 // ih == 0 reserved
    add_select(s, 7);                        // nHandles=2 -> 7 out of range
    add_delete(s, 0x80000001u);             // high bit on DELETE is not stock
    add_eof(s);
    Report r = audit_emf(s.build(/*n_handles*/ 2));
    EMF_CHECK_EQ(r.count(FindingCode::HandleIndexOutOfRange), 3u);
    EMF_CHECK(r.stats.reached_eof);

    // nHandles == 0 with a high-index reference (the forged-header attack).
    EmfStream z;
    add_select(z, 1);
    add_eof(z);
    Report rz = audit_emf(z.build(0));
    EMF_CHECK(hasCode(rz, FindingCode::HeaderNHandlesZero));
    EMF_CHECK(hasCode(rz, FindingCode::HandleIndexOutOfRange));
}

void test_handle_slot_overwrite() {
    EmfStream s;
    add_create_brush(s, 1); // ordinal 1 -> slot 1 active
    add_create_brush(s, 1); // ordinal 2 -> overwrite live slot
    add_eof(s);
    Report r = audit_emf(s.build(3));
    EMF_CHECK_EQ(r.count(FindingCode::HandleSlotOverwrite), 1u);
    const Finding* f = findCode(r, FindingCode::HandleSlotOverwrite);
    EMF_CHECK(f != nullptr);
    if (f) EMF_CHECK_EQ(f->record_index, 2u);
    EMF_CHECK(!hasCode(r, FindingCode::HandleIndexOutOfRange));
}

void test_handle_use_after_free() {
    EmfStream s;
    add_create_pen(s, 2);                                   // slot 2 active
    add_select(s, STOCK_OBJECT_FLAG | 0x00000007u);         // stock NULL_PEN
    add_delete(s, 2);                                        // slot 2 freed
    add_select(s, 2);                                        // UAF
    add_eof(s);
    Report r = audit_emf(s.build(3));
    EMF_CHECK_EQ(r.count(FindingCode::HandleUseAfterFree), 1u);
    const Finding* f = findCode(r, FindingCode::HandleUseAfterFree);
    EMF_CHECK(f != nullptr);
    EMF_CHECK(f != nullptr && f->severity == Severity::Critical);
    EMF_CHECK_EQ(r.stats.stock_object_selects, 1u);
    EMF_CHECK(!hasCode(r, FindingCode::HandleIndexOutOfRange));
    EMF_CHECK(!hasCode(r, FindingCode::HandleSelectUncreated));
}

void test_handle_uncreated_and_double_delete() {
    EmfStream s;
    add_select(s, 3);  // never created
    add_delete(s, 3);   // delete empty slot
    add_create_brush(s, 1);
    add_delete(s, 1);
    add_delete(s, 1);   // double delete
    add_eof(s);
    Report r = audit_emf(s.build(4));
    EMF_CHECK_EQ(r.count(FindingCode::HandleSelectUncreated), 1u);
    EMF_CHECK_EQ(r.count(FindingCode::HandleDeleteUncreated), 1u);
    EMF_CHECK_EQ(r.count(FindingCode::HandleDoubleDelete), 1u);
}

void test_handle_recreate_after_delete_allowed() {
    EmfStream s;
    add_create_brush(s, 1);
    add_delete(s, 1);
    add_create_brush(s, 1); // reuse released slot
    add_select(s, 1);       // live again
    add_delete(s, 1);
    add_eof(s);
    Report r = audit_emf(s.build(2));
    EMF_CHECK(r.clean());
    if (!r.clean()) std::cerr << r.to_text();
}

// ---------------------------------------------------------------------------
// DIB audit
// ---------------------------------------------------------------------------

void test_dib_stride_overflow_width_product() {
    EmfStream s;
    DibSpec d;
    d.width = 0x10000000; // 2^28; width*32 = 2^33 -> 32-bit mul overflow
    d.height = 1;
    d.bit_count = 32;      // width*bpp = 0x200000000 -> 32-bit mul overflow
    d.cb_bits = 4;
    add_stretch_dib(s, d);
    add_eof(s);
    Report r = audit_emf(s.build(1));
    const Finding* f = findCode(r, FindingCode::DibStrideOverflow);
    EMF_CHECK(f != nullptr);
    EMF_CHECK(f != nullptr && f->severity == Severity::Critical);
    EMF_CHECK_EQ(r.stats.dib_records_audited, 1u);
}

void test_dib_stride_overflow_height_product() {
    EmfStream s;
    DibSpec d;
    d.width = 4;
    d.height = 0x10000000; // stride 16 * 2^28 = 2^32 -> overflow
    d.bit_count = 32;
    d.cb_bits = 8;
    add_stretch_dib(s, d);
    add_eof(s);
    Report r = audit_emf(s.build(1));
    EMF_CHECK(hasCode(r, FindingCode::DibStrideOverflow));
}

void test_dib_offsets_outside_record() {
    EmfStream s;
    DibSpec d;
    d.off_bmi_override = 200; // record is only ~124 bytes
    add_stretch_dib(s, d);
    add_eof(s);
    Report r = audit_emf(s.build(1));
    EMF_CHECK(hasCode(r, FindingCode::DibRangeOutOfRecord));

    EmfStream s2;
    DibSpec d2;
    add_setdibits(s2, d2);
    add_eof(s2);
    std::vector<std::uint8_t> forged_cb = s2.build(1);
    // EMR_SETDIBITSTODEVICE is the first body record (file offset 88); its
    // cbBmiSrc locator is at record offset 52 (absolute 140). Forge cbBmi to
    // 0x1000 so the BMI range escapes the small record.
    forged_cb[88 + 52] = 0x00;
    forged_cb[88 + 53] = 0x10;
    forged_cb[88 + 54] = 0x00;
    forged_cb[88 + 55] = 0x00;
    Report r2 = audit_emf(forged_cb);
    EMF_CHECK(hasCode(r2, FindingCode::DibRangeOutOfRecord));
}

void test_dib_bits_shorter_than_stride() {
    EmfStream s;
    DibSpec d; // 4x2@32 needs stride16*2=32 bytes
    d.cb_bits = 8;
    add_stretch_dib(s, d);
    add_eof(s);
    Report r = audit_emf(s.build(1));
    const Finding* f = findCode(r, FindingCode::DibStrideExceedsBits);
    EMF_CHECK(f != nullptr);
    if (f) {
        EMF_CHECK_EQ(f->value_a, 32u); // required bytes
        EMF_CHECK_EQ(f->value_b, 8u);   // cbBitsSrc
    }
    EMF_CHECK(!hasCode(r, FindingCode::DibStrideOverflow));
}

void test_dib_setdibits_and_bitblt_overflow() {
    EmfStream s1;
    DibSpec d;
    d.width = 0x7FFFFFFF;
    d.height = 1;
    d.bit_count = 32;
    d.cb_bits = 1;
    add_setdibits(s1, d);
    add_eof(s1);
    EMF_CHECK(hasCode(audit_emf(s1.build(1)), FindingCode::DibStrideOverflow));

    EmfStream s2;
    DibSpec b;
    b.width = 0x10000000; // width*32 = 2^33 overflow through the BITBLT layout
    b.height = 1;
    b.bit_count = 32;
    b.cb_bits = 4;
    add_bitblt_dib(s2, b);
    add_eof(s2);
    Report r = audit_emf(s2.build(1));
    EMF_CHECK(hasCode(r, FindingCode::DibStrideOverflow));
    EMF_CHECK_EQ(r.stats.dib_records_audited, 1u);
}

void test_dib_header_too_small() {
    EmfStream s;
    DibSpec d;
    d.cb_bmi = 20; // less than BITMAPINFOHEADER 40
    add_stretch_dib(s, d);
    add_eof(s);
    Report r = audit_emf(s.build(1));
    EMF_CHECK(hasCode(r, FindingCode::DibHeaderTooSmall));
}

// ---------------------------------------------------------------------------
// Polygon audit
// ---------------------------------------------------------------------------

void test_polypolygon_valid() {
    EmfStream s;
    add_polypolygon(s, {3u, 2u},
                    {Point{0, 0}, Point{1, 0}, Point{1, 1}, Point{0, 0}, Point{2, 2}});
    add_eof(s);
    Report r = audit_emf(s.build(1));
    EMF_CHECK(r.clean());
    if (!r.clean()) std::cerr << r.to_text();
    EMF_CHECK_EQ(r.stats.polygon_records_audited, 1u);
}

void test_polypolygon_point_count_overflow() {
    EmfStream s;
    const std::size_t start = s.begin(emr::POLYPOLYGON);
    s.zeros(16);                 // rclBounds
    s.u32(1);                    // nPolygons
    s.u32(0x20000000u);          // cptTotal: *8 == 2^32 -> overflow
    s.finish(start);            // record is only 32 bytes
    add_eof(s);
    Report r = audit_emf(s.build(1));
    const Finding* f = findCode(r, FindingCode::PolyPointCountOverflow);
    EMF_CHECK(f != nullptr);
    EMF_CHECK(f != nullptr && f->severity == Severity::Critical);
}

void test_polypolygon_data_truncated() {
    EmfStream s;
    const std::size_t start = s.begin(emr::POLYPOLYGON);
    s.zeros(16);
    s.u32(1);
    s.u32(100); // claims 100 POINTL but record ends at 32
    s.finish(start);
    add_eof(s);
    Report r = audit_emf(s.build(1));
    EMF_CHECK(hasCode(r, FindingCode::PolyDataTruncated));
}

void test_polypolygon_count_mismatch() {
    EmfStream s;
    // Counts claim 3 vertices but only 2 points are present (cptTotal=2).
    add_polypolygon(s, {3u}, {Point{0, 0}, Point{1, 1}});
    add_eof(s);
    Report r = audit_emf(s.build(1));
    const Finding* f = findCode(r, FindingCode::PolyCountMismatch);
    EMF_CHECK(f != nullptr);
    if (f) {
        EMF_CHECK_EQ(f->value_a, 3u); // summed acpt
        EMF_CHECK_EQ(f->value_b, 2u);  // cptTotal
    }
}

// ---------------------------------------------------------------------------
// Robustness / fuzz-style inputs
// ---------------------------------------------------------------------------

void test_garbage_inputs_never_crash() {
    std::vector<std::uint8_t> zeros(512, 0);
    Report rz = audit_emf(zeros);
    EMF_CHECK(!rz.findings.empty()); // type 0 != EMR_HEADER

    std::vector<std::uint8_t> ff(300, 0xFF);
    Report rf = audit_emf(ff); // first type = 0xFFFFFFFF != header
    EMF_CHECK(!rf.findings.empty());

    // LCG-ish deterministic byte stream with inflated sizes.
    std::vector<std::uint8_t> blob(256);
    std::uint32_t state = 0x12345678u;
    for (auto& b : blob) {
        state = state * 1103515245u + 12345u;
        b = static_cast<std::uint8_t>(state >> 16);
    }
    Report rb = audit_emf(blob);
    EMF_CHECK_EQ(rb.stats.input_size, 256u);

    // A buffer that starts with a valid header but has every size field huge.
    EmfStream s;
    s.u32(0x00000012u);
    s.u32(0xFFFFFFFFu);
    s.zeros(64);
    std::vector<std::uint8_t> weird = s.build(65535, 0xFFFFFFFF, 0xFFFFFFFF);
    Report rw = audit_emf(weird);
    EMF_CHECK(rw.findings.size() >= 1u);
}

void test_report_json_is_valid_enough() {
    Report r = audit_emf(build_valid_emf());
    const std::string j = r.to_json();
    EMF_CHECK(j.front() == '{');
    EMF_CHECK(j.back() == '}');
    // Every finding code we emit must have a non-empty stable name.
    EmfStream s;
    add_select(s, 0);
    add_eof(s);
    Report bad = audit_emf(s.build(1));
    for (const Finding& f : bad.findings) {
        EMF_CHECK(std::string(Report::code_name(f.code)) != "Unknown");
        EMF_CHECK(std::string(Report::severity_name(f.severity)).size() > 0);
    }
    EMF_CHECK(bad.to_json().find("HandleIndexOutOfRange") != std::string::npos);
}

struct TestCase {
    const char* name;
    void (*fn)();
};

const TestCase TESTS[] = {
    {"valid_emf_stream_clean", test_valid_emf_stream_clean},
    {"valid_dib_variants_clean", test_valid_dib_variants_clean},
    {"valid_minimal_eof_only", test_valid_minimal_eof_only},
    {"header_validation", test_header_validation},
    {"record_size_alignment_and_bounds", test_record_size_alignment_and_bounds},
    {"missing_eof_detected", test_missing_eof_detected},
    {"record_count_mismatch", test_record_count_mismatch},
    {"eof_sizelast_mismatch", test_eof_sizelast_mismatch},
    {"eof_canonical_20_byte_layout", test_eof_canonical_20_byte_layout_clean},
    {"handle_index_out_of_range", test_handle_index_out_of_range},
    {"handle_slot_overwrite", test_handle_slot_overwrite},
    {"handle_use_after_free", test_handle_use_after_free},
    {"handle_uncreated_and_double_delete", test_handle_uncreated_and_double_delete},
    {"handle_recreate_after_delete_allowed", test_handle_recreate_after_delete_allowed},
    {"dib_stride_overflow_width_product", test_dib_stride_overflow_width_product},
    {"dib_stride_overflow_height_product", test_dib_stride_overflow_height_product},
    {"dib_offsets_outside_record", test_dib_offsets_outside_record},
    {"dib_bits_shorter_than_stride", test_dib_bits_shorter_than_stride},
    {"dib_setdibits_and_bitblt_overflow", test_dib_setdibits_and_bitblt_overflow},
    {"dib_header_too_small", test_dib_header_too_small},
    {"polypolygon_valid", test_polypolygon_valid},
    {"polypolygon_point_count_overflow", test_polypolygon_point_count_overflow},
    {"polypolygon_data_truncated", test_polypolygon_data_truncated},
    {"polypolygon_count_mismatch", test_polypolygon_count_mismatch},
    {"garbage_inputs_never_crash", test_garbage_inputs_never_crash},
    {"report_json", test_report_json_is_valid_enough},
};

} // namespace

int main() {
    int run = 0;
    for (const TestCase& tc : TESTS) {
        const int before = g_failures;
        std::cout << "[ RUN  ] " << tc.name << '\n';
        try {
            tc.fn();
        } catch (const std::exception& ex) {
            ++g_failures;
            std::cerr << "  EXCEPTION: " << ex.what() << '\n';
        } catch (...) {
            ++g_failures;
            std::cerr << "  UNKNOWN EXCEPTION\n";
        }
        ++run;
        if (g_failures == before) {
            std::cout << "[ PASS ] " << tc.name << '\n';
        } else {
            std::cout << "[ FAIL ] " << tc.name << '\n';
        }
    }
    std::cout << "\nemf_audit tests: " << run << " suites, " << g_checks
              << " checks, " << g_failures << " failed check(s)\n";
    return g_failures == 0 ? 0 : 1;
}
