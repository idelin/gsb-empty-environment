#include "txt_verify/txt_verify.hpp"

#include <algorithm>
#include <cstdint>
#include <cstring>
#include <iostream>
#include <string>
#include <vector>

namespace {

int g_checks = 0;
int g_failures = 0;

#define CHECK(condition)                                                      \
    do {                                                                      \
        ++g_checks;                                                           \
        if (!(condition)) {                                                   \
            ++g_failures;                                                     \
            std::cerr << __FILE__ << ":" << __LINE__ << ": CHECK failed: "    \
                      << #condition << '\n';                                  \
        }                                                                     \
    } while (false)

void expect_ok(const std::string& name, const txtv::VerificationReport& report)
{
    ++g_checks;
    if (!report.ok()) {
        ++g_failures;
        std::cerr << "[" << name << "] expected success, got:\n";
        for (const txtv::Issue& issue : report.issues) {
            std::cerr << "  " << txtv::issue_code_name(issue.code) << ": "
                      << issue.detail << '\n';
        }
    }
}

void expect_issue(const std::string& name,
                  const txtv::VerificationReport& report,
                  txtv::IssueCode code)
{
    ++g_checks;
    if (!report.has(code)) {
        ++g_failures;
        std::cerr << "[" << name << "] missing expected issue "
                  << txtv::issue_code_name(code) << "\n";
        for (const txtv::Issue& issue : report.issues) {
            std::cerr << "  " << txtv::issue_code_name(issue.code) << ": "
                      << issue.detail << '\n';
        }
    }
}

void store_le32(std::vector<std::uint8_t>& data,
                std::size_t offset,
                std::uint32_t value)
{
    data[offset + 0] = static_cast<std::uint8_t>(value);
    data[offset + 1] = static_cast<std::uint8_t>(value >> 8U);
    data[offset + 2] = static_cast<std::uint8_t>(value >> 16U);
    data[offset + 3] = static_cast<std::uint8_t>(value >> 24U);
}

void store_le64(std::vector<std::uint8_t>& data,
                std::size_t offset,
                std::uint64_t value)
{
    store_le32(data, offset, static_cast<std::uint32_t>(value));
    store_le32(data, offset + 4, static_cast<std::uint32_t>(value >> 32U));
}

std::vector<std::uint8_t> make_acm(std::uint32_t flags,
                                  std::uint32_t minimum_mle_header_version)
{
    std::vector<std::uint8_t> acm(0x1000, 0);
    store_le32(acm, 0x00, txtv::kAcmModuleTypeSinit);
    store_le32(acm, 0x04, 0x00000001U);
    store_le32(acm, 0x08, 0x10U);
    store_le32(acm, 0x0C, 0x00000002U);
    store_le32(acm, 0x10, 0x0000A123U);
    store_le32(acm, 0x14, flags);
    store_le32(acm, 0x18, txtv::kAcmModuleVendorIntel);
    store_le32(acm, 0x1C, 0x00000400U);
    store_le32(acm, 0x20, 0x00000000U);
    store_le32(acm, 0x24, 0x00000000U);
    for (std::size_t i = 0; i < 16; ++i) {
        acm[0x28 + i] = static_cast<std::uint8_t>(0xA0U + i);
    }
    store_le32(acm, 0x38, minimum_mle_header_version);
    store_le32(acm, 0x3C, 0x00000001U);
    for (std::size_t i = 0x40; i < acm.size(); ++i) {
        acm[i] = static_cast<std::uint8_t>((i * 37U + 11U) & 0xFFU);
    }
    return acm;
}

struct Fixture {
    txtv::LaunchSnapshot snapshot;
    txtv::OsSinitData os;
    txtv::Digest bios_acm_id{};
    std::uint32_t policy_control = 0;
};

std::vector<std::uint8_t> build_heap(const txtv::OsSinitData& os,
                                     const txtv::Digest& bios_acm_id,
                                     const txtv::Digest& mle_hash,
                                     std::uint32_t policy_control)
{
    constexpr std::uint64_t kBiosOffset = 0x00;
    constexpr std::uint64_t kBiosSize = 0x20;
    constexpr std::uint64_t kOsMleOffset = 0x20;
    constexpr std::uint64_t kOsMleSize = 0x40;
    constexpr std::uint64_t kOsSinitOffset = 0x60;
    constexpr std::uint64_t kOsSinitSize = 0x58;
    constexpr std::uint64_t kSinitMleOffset = 0xB8;
    constexpr std::uint64_t kSinitMleSize = 0x4C;
    constexpr std::uint64_t kTotalSize = 0x104;

    std::vector<std::uint8_t> heap(kTotalSize, 0);

    store_le64(heap, kBiosOffset, kBiosSize);
    for (std::size_t i = 8; i < kBiosSize; ++i) {
        heap[kBiosOffset + i] = static_cast<std::uint8_t>(0x30U + i);
    }

    store_le64(heap, kOsMleOffset, kOsMleSize);
    for (std::size_t i = 8; i < kOsMleSize; ++i) {
        heap[kOsMleOffset + i] = static_cast<std::uint8_t>(0x60U + i);
    }

    store_le64(heap, kOsSinitOffset, kOsSinitSize);
    store_le32(heap, kOsSinitOffset + 0x08, os.version);
    store_le32(heap, kOsSinitOffset + 0x0C, 0);
    store_le64(heap, kOsSinitOffset + 0x10, os.mle_page_table_base);
    store_le64(heap, kOsSinitOffset + 0x18, os.mle_size);
    store_le64(heap, kOsSinitOffset + 0x20, os.mle_hdr_base);
    store_le64(heap, kOsSinitOffset + 0x28, os.vtd_pmrl_base);
    store_le64(heap, kOsSinitOffset + 0x30, os.vtd_pmrl_limit);
    store_le64(heap, kOsSinitOffset + 0x38, os.vtd_pmrh_base);
    store_le64(heap, kOsSinitOffset + 0x40, os.vtd_pmrh_limit);
    store_le64(heap, kOsSinitOffset + 0x48, os.lcp_po_base);
    store_le64(heap, kOsSinitOffset + 0x50, os.lcp_po_size);

    store_le64(heap, kSinitMleOffset, kSinitMleSize);
    std::copy(bios_acm_id.begin(), bios_acm_id.end(),
              heap.begin() + static_cast<std::ptrdiff_t>(kSinitMleOffset + 0x08));
    std::copy(mle_hash.begin(), mle_hash.end(),
              heap.begin() + static_cast<std::ptrdiff_t>(kSinitMleOffset + 0x28));
    store_le32(heap, kSinitMleOffset + 0x48, policy_control);

    return heap;
}

void refresh_acm_expectations(Fixture& fixture)
{
    const txtv::AcmParseResult parsed =
        txtv::parse_sinit_acm(fixture.snapshot.sinit_acm.bytes.data(),
                              fixture.snapshot.sinit_acm.bytes.size());
    CHECK(parsed.valid);
    fixture.snapshot.expected.acm_body_digest =
        txtv::compute_acm_body_digest(fixture.snapshot.sinit_acm.bytes.data(),
                                      fixture.snapshot.sinit_acm.bytes.size(),
                                      parsed.header.header_len_dwords,
                                      parsed.header.size_dwords);
    const txtv::Digest zero_pcr{};
    fixture.snapshot.expected.pcr17 =
        txtv::extend_pcr(
            txtv::extend_pcr(zero_pcr,
                             fixture.snapshot.expected.acm_body_digest),
            fixture.snapshot.expected.os_sinit_digest);
    fixture.snapshot.expected.pcr18 =
        txtv::extend_pcr(fixture.snapshot.expected.pcr17,
                         fixture.snapshot.expected.mle_digest);
}

void refresh_heap(Fixture& fixture)
{
    fixture.snapshot.heap.bytes =
        build_heap(fixture.os, fixture.bios_acm_id,
                   fixture.snapshot.expected.mle_digest,
                   fixture.policy_control);
    fixture.snapshot.heap.size =
        static_cast<std::uint64_t>(fixture.snapshot.heap.bytes.size());
    fixture.snapshot.expected.os_sinit_digest =
        txtv::compute_os_sinit_digest(fixture.os);
    refresh_acm_expectations(fixture);
}

Fixture make_fixture()
{
    Fixture fixture;

    fixture.snapshot.sinit_acm.bytes = make_acm(0, 1);
    fixture.snapshot.sinit_acm.load_base = 0x01000000ULL;

    fixture.snapshot.heap.base = 0x02000000ULL;

    fixture.snapshot.mle.page_size = 4096;
    fixture.snapshot.mle.bytes.resize(0x00020000U);
    for (std::size_t i = 0; i < fixture.snapshot.mle.bytes.size(); ++i) {
        fixture.snapshot.mle.bytes[i] =
            static_cast<std::uint8_t>((i * 131U + 7U) & 0xFFU);
    }

    fixture.os.version = 1;
    fixture.os.mle_page_table_base = 0x04300000ULL;
    fixture.os.mle_size = 0x00020000ULL;
    fixture.os.mle_hdr_base = 0x04000000ULL;
    fixture.os.vtd_pmrl_base = 0x04000000ULL;
    fixture.os.vtd_pmrl_limit = 0x05000000ULL;
    fixture.os.vtd_pmrh_base = 0x100000000ULL;
    fixture.os.vtd_pmrh_limit = 0x100200000ULL;
    fixture.os.lcp_po_base = 0x07000000ULL;
    fixture.os.lcp_po_size = 0x00001000ULL;

    for (std::size_t i = 0; i < fixture.bios_acm_id.size(); ++i) {
        fixture.bios_acm_id[i] = static_cast<std::uint8_t>(0x10U + i);
    }
    fixture.policy_control = 0x00000001U;
    fixture.snapshot.expected.bios_acm_id = fixture.bios_acm_id;
    fixture.snapshot.expected.policy_control = fixture.policy_control;

    fixture.snapshot.mle_hdr_version = 2;

    fixture.snapshot.expected.mle_digest =
        txtv::compute_mle_digest(fixture.snapshot.mle.bytes,
                                 fixture.snapshot.mle.page_size);
    refresh_heap(fixture);

    fixture.snapshot.registers.vtd_pmrl_base = 0x04000000ULL;
    fixture.snapshot.registers.vtd_pmrl_size = 0x01000000ULL;
    fixture.snapshot.registers.vtd_pmrh_base = 0x100000000ULL;
    fixture.snapshot.registers.vtd_pmrh_size = 0x00200000ULL;

    // LOCK=1, size=2 MiB, TOP=0x06000000.
    fixture.snapshot.registers.dpr_raw = 0x06000021U;

    return fixture;
}

std::size_t heap_relative_offset(const Fixture& fixture,
                                std::uint64_t absolute_offset)
{
    return static_cast<std::size_t>(absolute_offset - fixture.snapshot.heap.base);
}

void test_sha256_vectors()
{
    CHECK(txtv::to_hex(txtv::sha256(nullptr, 0)) ==
          "e3b0c44298fc1c149afbf4c8996fb92427ae41e4649b934ca495991b7852b855");

    const std::vector<std::uint8_t> abc = {'a', 'b', 'c'};
    CHECK(txtv::to_hex(txtv::sha256(abc)) ==
          "ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad");

    const std::vector<std::uint8_t> quick =
        {'T', 'h', 'e', ' ', 'q', 'u', 'i', 'c', 'k', ' ', 'b', 'r', 'o',
         'w', 'n', ' ', 'f', 'o', 'x', ' ', 'j', 'u', 'm', 'p', 's', ' ',
         'o', 'v', 'e', 'r', ' ', 't', 'h', 'e', ' ', 'l', 'a', 'z', 'y',
         ' ', 'd', 'o', 'g'};
    CHECK(txtv::to_hex(txtv::sha256(quick)) ==
          "d7a8fbb307d7809469ca9abcb0082e4f8d5651e46d3cdb762d02d0bf37c9e592");

    const std::vector<std::uint8_t> fifty_six(56, 0x61U);
    CHECK(txtv::to_hex(txtv::sha256(fifty_six)) ==
          "b35439a4ac6f0948b6d6f9e3c6af0f5f590ce20f1bde7090ef7970686ec6738a");

    const std::vector<std::uint8_t> million(1000000, 0x61U);
    txtv::Sha256 incremental;
    incremental.update(million.data(), 1000);
    incremental.update(million.data() + 1000, 64000);
    incremental.update(million.data() + 65000, 935000);
    CHECK(txtv::to_hex(incremental.finalize()) ==
          "cdc76e5c9914fb9281a1c7e284d73e67f1809a48a497200e046d39ccc7112cd0");

    txtv::Digest lhs{};
    txtv::Digest rhs{};
    CHECK(txtv::constant_time_equal(lhs, rhs));
    rhs[31] = 1;
    CHECK(!txtv::constant_time_equal(lhs, rhs));
}

void test_valid_sentence_launch()
{
    const Fixture fixture = make_fixture();
    const txtv::VerificationReport report = txtv::verify_launch(fixture.snapshot);
    expect_ok("valid SENTER snapshot", report);

    CHECK(report.measurements.acm_body_digest_valid);
    CHECK(report.measurements.mle_digest_valid);
    CHECK(report.measurements.os_sinit_digest_valid);
    CHECK(report.measurements.pcr17_valid);
    CHECK(report.measurements.pcr18_valid);
    CHECK(txtv::constant_time_equal(report.measurements.mle_digest,
                                    fixture.snapshot.expected.mle_digest));
    CHECK(txtv::constant_time_equal(report.measurements.pcr17,
                                    fixture.snapshot.expected.pcr17));
    CHECK(txtv::constant_time_equal(report.measurements.pcr18,
                                    fixture.snapshot.expected.pcr18));

    const txtv::HeapParseResult heap =
        txtv::parse_txt_heap(fixture.snapshot.heap.base,
                             fixture.snapshot.heap.size,
                             fixture.snapshot.heap.bytes.data(),
                             fixture.snapshot.heap.bytes.size());
    CHECK(heap.valid);
    CHECK(heap.tables.bios_data_offset == 0x02000000ULL);
    CHECK(heap.tables.os_mle_data_offset == 0x02000020ULL);
    CHECK(heap.tables.os_sinit_data_offset == 0x02000060ULL);
    CHECK(heap.tables.sinit_mle_data_offset == 0x020000B8ULL);
    CHECK(heap.tables.sinit_mle_data.sinit_mle_data_size == 0x4CULL);
}

void test_heap_length_wraparound()
{
    Fixture fixture = make_fixture();
    store_le64(fixture.snapshot.heap.bytes, 0, UINT64_MAX);

    const txtv::VerificationReport report = txtv::verify_launch(fixture.snapshot);
    expect_issue("heap 64-bit length wrap", report,
                 txtv::IssueCode::HeapLengthOverflow);
    CHECK(!report.ok());
}

void test_sinit_segment_outside_heap()
{
    Fixture fixture = make_fixture();
    store_le64(fixture.snapshot.heap.bytes, 0xB8, 0x00100000ULL);

    const txtv::VerificationReport report = txtv::verify_launch(fixture.snapshot);
    expect_issue("SinitMleData outside TXT heap", report,
                 txtv::IssueCode::HeapSegmentOutOfBounds);
    CHECK(!report.ok());
}

void test_heap_range_overflow()
{
    Fixture fixture = make_fixture();
    fixture.snapshot.heap.base = UINT64_MAX - 0xFFULL;
    fixture.snapshot.heap.size = 0x104ULL;

    const txtv::VerificationReport report = txtv::verify_launch(fixture.snapshot);
    expect_issue("TXT heap base+size overflow", report,
                 txtv::IssueCode::HeapRangeOverflow);
}

void test_mle_partially_outside_pmr()
{
    Fixture fixture = make_fixture();
    fixture.os.mle_hdr_base = 0x04FF0000ULL;
    refresh_heap(fixture);

    const txtv::VerificationReport report = txtv::verify_launch(fixture.snapshot);
    expect_issue("MLE partially outside PMR", report,
                 txtv::IssueCode::MemoryNotCovered);
    CHECK(!report.ok());
}

void test_page_table_outside_pmr()
{
    Fixture fixture = make_fixture();
    fixture.os.mle_page_table_base = 0x05000000ULL;
    refresh_heap(fixture);

    const txtv::VerificationReport report = txtv::verify_launch(fixture.snapshot);
    expect_issue("MLE page table outside PMR", report,
                 txtv::IssueCode::MemoryNotCovered);
}

void test_dpr_unlocked()
{
    Fixture fixture = make_fixture();
    fixture.snapshot.registers.dpr_raw &= ~0x01U;

    const txtv::VerificationReport report = txtv::verify_launch(fixture.snapshot);
    expect_issue("unlocked DPR", report, txtv::IssueCode::DprUnlocked);
    CHECK(!report.ok());
}

void test_locked_dpr_covers_mle_without_low_pmr()
{
    Fixture fixture = make_fixture();
    fixture.os.vtd_pmrl_base = 0;
    fixture.os.vtd_pmrl_limit = 0;
    refresh_heap(fixture);
    fixture.snapshot.registers.vtd_pmrl_base = 0;
    fixture.snapshot.registers.vtd_pmrl_size = 0;

    // LOCK=1, size=15 MiB, TOP=0x04F00000 -> [0x04000000, 0x04F00000).
    fixture.snapshot.registers.dpr_raw = 0x04F000F1U;

    expect_ok("locked DPR-only MLE coverage",
              txtv::verify_launch(fixture.snapshot));
}

void test_pmr_register_mismatch()
{
    Fixture fixture = make_fixture();
    fixture.os.vtd_pmrl_limit = 0x05001000ULL;
    refresh_heap(fixture);

    const txtv::VerificationReport report = txtv::verify_launch(fixture.snapshot);
    expect_issue("PMR register/OsSinitData mismatch", report,
                 txtv::IssueCode::PmrRegisterMismatch);
}

void test_cross_region_overlap()
{
    Fixture fixture = make_fixture();
    fixture.snapshot.sinit_acm.load_base = fixture.os.lcp_po_base;

    const txtv::VerificationReport report = txtv::verify_launch(fixture.snapshot);
    expect_issue("SINIT ACM overlaps LCP policy", report,
                 txtv::IssueCode::RegionOverlap);
    CHECK(!report.ok());
}

void test_debug_signed_acm()
{
    Fixture fixture = make_fixture();
    fixture.snapshot.sinit_acm.bytes = make_acm(txtv::kAcmDebugSignedFlag, 1);
    refresh_acm_expectations(fixture);

    const txtv::VerificationReport report = txtv::verify_launch(fixture.snapshot);
    expect_issue("DEBUG_SIGNED ACM in production", report,
                 txtv::IssueCode::AcmDebugSignedRejected);

    txtv::VerificationOptions permissive;
    permissive.production_mode = false;
    expect_ok("DEBUG_SIGNED ACM outside production",
              txtv::verify_launch(fixture.snapshot, permissive));
}

void test_mle_header_version_rollback()
{
    Fixture fixture = make_fixture();
    fixture.snapshot.sinit_acm.bytes = make_acm(0, 3);
    refresh_acm_expectations(fixture);
    fixture.snapshot.mle_hdr_version = 2;

    const txtv::VerificationReport report = txtv::verify_launch(fixture.snapshot);
    expect_issue("MLE header version rollback", report,
                 txtv::IssueCode::MleHeaderVersionRollback);
}

void test_pmr_alignment()
{
    Fixture fixture = make_fixture();
    fixture.os.mle_hdr_base = 0x04000001ULL;
    fixture.os.vtd_pmrl_base = 0x04000001ULL;
    fixture.os.vtd_pmrl_limit = 0x05000001ULL;
    refresh_heap(fixture);
    fixture.snapshot.registers.vtd_pmrl_base = 0x04000001ULL;

    const txtv::VerificationReport report = txtv::verify_launch(fixture.snapshot);
    expect_issue("PMR 2 MiB alignment", report,
                 txtv::IssueCode::PmrAlignmentInvalid);
}

void test_measurement_chain_mismatches()
{
    {
        Fixture fixture = make_fixture();
        const txtv::HeapParseResult heap =
            txtv::parse_txt_heap(fixture.snapshot.heap.base,
                                 fixture.snapshot.heap.size,
                                 fixture.snapshot.heap.bytes.data(),
                                 fixture.snapshot.heap.bytes.size());
        CHECK(heap.valid);
        const std::size_t offset =
            heap_relative_offset(fixture,
                                 heap.tables.sinit_mle_data_offset) + 0x28;
        std::fill(fixture.snapshot.heap.bytes.begin() +
                      static_cast<std::ptrdiff_t>(offset),
                  fixture.snapshot.heap.bytes.begin() +
                      static_cast<std::ptrdiff_t>(offset + 32),
                  0);

        const txtv::VerificationReport report =
            txtv::verify_launch(fixture.snapshot);
        expect_issue("SinitMleData MleHash tamper", report,
                     txtv::IssueCode::MleHashMismatch);
        expect_issue("SinitMleData MleHash policy mismatch", report,
                     txtv::IssueCode::PolicyMleDigestMismatch);
    }

    {
        Fixture fixture = make_fixture();
        fixture.snapshot.expected.pcr18[0] ^= 0xFFU;
        const txtv::VerificationReport report =
            txtv::verify_launch(fixture.snapshot);
        expect_issue("PCR18 mismatch", report,
                     txtv::IssueCode::Pcr18Mismatch);
    }

    {
        Fixture fixture = make_fixture();
        const txtv::HeapParseResult heap =
            txtv::parse_txt_heap(fixture.snapshot.heap.base,
                                 fixture.snapshot.heap.size,
                                 fixture.snapshot.heap.bytes.data(),
                                 fixture.snapshot.heap.bytes.size());
        CHECK(heap.valid);
        store_le32(fixture.snapshot.heap.bytes,
                   heap_relative_offset(fixture,
                                        heap.tables.sinit_mle_data_offset) +
                       0x48,
                   0xDEADBEEFU);
        const txtv::VerificationReport report =
            txtv::verify_launch(fixture.snapshot);
        expect_issue("PolicyControl mismatch", report,
                     txtv::IssueCode::PolicyControlMismatch);
    }

    {
        Fixture fixture = make_fixture();
        fixture.snapshot.expected.acm_body_digest[0] ^= 0xFFU;
        fixture.snapshot.expected.pcr17[0] ^= 0xFFU;
        const txtv::VerificationReport report =
            txtv::verify_launch(fixture.snapshot);
        expect_issue("SINIT ACM digest mismatch", report,
                     txtv::IssueCode::AcmDigestMismatch);
        expect_issue("PCR17 mismatch", report,
                     txtv::IssueCode::Pcr17Mismatch);
    }
}

void test_mle_size_mismatch()
{
    Fixture fixture = make_fixture();
    fixture.snapshot.mle.bytes.pop_back();

    const txtv::VerificationReport report = txtv::verify_launch(fixture.snapshot);
    expect_issue("MLE snapshot size mismatch", report,
                 txtv::IssueCode::MleSizeMismatch);
    CHECK(!report.measurements.mle_digest_valid);
}

void test_mle_measurement_unavailable()
{
    {
        Fixture fixture = make_fixture();
        fixture.snapshot.mle.page_size = 0;
        const txtv::VerificationReport report =
            txtv::verify_launch(fixture.snapshot);
        expect_issue("zero MLE page size", report,
                     txtv::IssueCode::MleMeasurementUnavailable);
        CHECK(!report.measurements.mle_digest_valid);
    }

    {
        Fixture fixture = make_fixture();
        fixture.os.mle_size = 0;
        fixture.snapshot.mle.bytes.clear();
        refresh_heap(fixture);
        const txtv::VerificationReport report =
            txtv::verify_launch(fixture.snapshot);
        expect_issue("zero MLE size", report,
                     txtv::IssueCode::MleSizeMismatch);
        CHECK(!report.measurements.mle_digest_valid);
    }
}

void test_bad_acm_headers()
{
    {
        Fixture fixture = make_fixture();
        store_le32(fixture.snapshot.sinit_acm.bytes, 0, 3);
        const txtv::VerificationReport report =
            txtv::verify_launch(fixture.snapshot);
        expect_issue("wrong ACM ModuleType", report,
                     txtv::IssueCode::AcmModuleTypeInvalid);
    }

    {
        Fixture fixture = make_fixture();
        fixture.snapshot.sinit_acm.bytes.resize(0x20);
        const txtv::VerificationReport report =
            txtv::verify_launch(fixture.snapshot);
        expect_issue("short ACM image", report,
                     txtv::IssueCode::AcmBufferTooSmall);
    }
}

} // namespace

int main()
{
    test_sha256_vectors();
    test_valid_sentence_launch();
    test_heap_length_wraparound();
    test_sinit_segment_outside_heap();
    test_heap_range_overflow();
    test_mle_partially_outside_pmr();
    test_page_table_outside_pmr();
    test_dpr_unlocked();
    test_locked_dpr_covers_mle_without_low_pmr();
    test_pmr_register_mismatch();
    test_cross_region_overlap();
    test_debug_signed_acm();
    test_mle_header_version_rollback();
    test_pmr_alignment();
    test_measurement_chain_mismatches();
    test_mle_size_mismatch();
    test_mle_measurement_unavailable();
    test_bad_acm_headers();

    if (g_failures != 0) {
        std::cerr << g_failures << " of " << g_checks << " checks failed\n";
        return 1;
    }
    std::cout << "All " << g_checks << " checks passed\n";
    return 0;
}
