#include "sev_snp/rmp_verify.h"

#include <cstdio>
#include <vector>

namespace {

using sev_snp::GuestMapping;
using sev_snp::RmpEntry;
using sev_snp::RmpPageSize;
using sev_snp::VerifyConfig;
using sev_snp::VerifyReport;
using sev_snp::Violation;
using sev_snp::ViolationCode;

constexpr std::uint64_t kBaseSpa = 0x10000000ULL;

int g_failures = 0;
int g_checks = 0;

#define CHECK(condition)                                                 \
    do {                                                                 \
        ++g_checks;                                                      \
        if (!(condition)) {                                              \
            ++g_failures;                                                \
            std::printf("  FAIL %s:%d: %s\n", __FILE__, __LINE__,       \
                        #condition);                                     \
        }                                                                \
    } while (0)

void write_entry(std::vector<std::uint8_t>& rmp,
                 std::size_t index,
                 const RmpEntry& entry) {
    sev_snp::encode_entry(
        entry, rmp.data() + index * sev_snp::kRmpEntrySize);
}

RmpEntry make_4k(std::uint32_t asid,
                 std::uint64_t gpa,
                 bool validated = true,
                 bool immutable = false) {
    RmpEntry entry;
    entry.assigned = true;
    entry.page_size = RmpPageSize::k4K;
    entry.asid = asid;
    entry.gpa = gpa;
    entry.validated = validated;
    entry.immutable = immutable;
    entry.vmpl[0] =
        sev_snp::VmplPermissions{true, true, true, false, false};
    entry.vmpl[1] =
        sev_snp::VmplPermissions{true, true, false, false, false};
    entry.vmpl[2] =
        sev_snp::VmplPermissions{true, false, false, false, false};
    entry.vmpl[3] =
        sev_snp::VmplPermissions{true, false, false, false, false};
    return entry;
}

RmpEntry make_2m(std::uint32_t asid,
                 std::uint64_t gpa,
                 bool validated = true,
                 bool immutable = false) {
    RmpEntry entry = make_4k(asid, gpa, validated, immutable);
    entry.page_size = RmpPageSize::k2M;
    return entry;
}

void append_continuation(std::vector<std::uint8_t>& rmp,
                         std::size_t index,
                         std::uint32_t asid) {
    std::uint8_t raw[sev_snp::kRmpEntrySize] = {};
    std::uint64_t low =
        0x1ULL | (static_cast<std::uint64_t>(asid) & 0x3FULL) << 58;
    std::uint64_t high =
        static_cast<std::uint64_t>(asid) >> 6;
    for (std::size_t i = 0; i < 8U; ++i) {
        raw[i] = static_cast<std::uint8_t>(low >> (8U * i));
        raw[i + 8U] =
            static_cast<std::uint8_t>(high >> (8U * i));
    }
    for (std::size_t i = 0; i < sev_snp::kRmpEntrySize; ++i) {
        rmp[index * sev_snp::kRmpEntrySize + i] = raw[i];
    }
}

std::vector<std::uint8_t> make_live_2m(std::uint32_t asid,
                                       std::uint64_t gpa) {
    std::vector<std::uint8_t> rmp(sev_snp::kSubpagesPer2M *
                                  sev_snp::kRmpEntrySize);
    write_entry(rmp, 0, make_2m(asid, gpa));
    for (std::size_t i = 1; i < sev_snp::kSubpagesPer2M; ++i) {
        append_continuation(rmp, i, asid);
    }
    return rmp;
}

std::vector<std::uint8_t> make_smashed_2m(std::uint32_t asid,
                                          std::uint64_t gpa,
                                          bool validated = true) {
    std::vector<std::uint8_t> rmp(sev_snp::kSubpagesPer2M *
                                  sev_snp::kRmpEntrySize);
    for (std::size_t i = 0; i < sev_snp::kSubpagesPer2M; ++i) {
        write_entry(rmp, i,
                    make_4k(asid,
                            gpa + i * sev_snp::kPageSize4K,
                            validated));
    }
    return rmp;
}

void test_parse_roundtrip() {
    RmpEntry original;
    original.assigned = true;
    original.page_size = RmpPageSize::k2M;
    original.asid = 0xABCDEFU;
    original.immutable = true;
    original.gpa = 0x123456000ULL;
    original.validated = true;
    original.vmpl[0] =
        sev_snp::VmplPermissions{true, true, true, true, false};
    original.vmpl[1] =
        sev_snp::VmplPermissions{true, true, true, false, false};
    original.vmpl[2] =
        sev_snp::VmplPermissions{true, false, false, false, false};
    original.vmpl[3] =
        sev_snp::VmplPermissions{false, false, false, false, false};

    std::uint8_t raw[sev_snp::kRmpEntrySize] = {};
    sev_snp::encode_entry(original, raw);
    RmpEntry decoded = sev_snp::parse_entry(raw);

    CHECK(decoded.assigned == original.assigned);
    CHECK(decoded.page_size == original.page_size);
    CHECK(decoded.asid == original.asid);
    CHECK(decoded.immutable == original.immutable);
    CHECK(decoded.gpa == original.gpa);
    CHECK(decoded.validated == original.validated);
    for (std::size_t level = 0; level < sev_snp::kVmplCount;
         ++level) {
        CHECK(decoded.vmpl[level].read == original.vmpl[level].read);
        CHECK(decoded.vmpl[level].write == original.vmpl[level].write);
        CHECK(decoded.vmpl[level].execute ==
              original.vmpl[level].execute);
        CHECK(decoded.vmpl[level].sss == original.vmpl[level].sss);
    }
    CHECK(!decoded.reserved_bits_present);

    std::uint8_t reserved_raw[sev_snp::kRmpEntrySize] = {};
    reserved_raw[15] = 0x80U; // high qword bit 63, reserved
    CHECK(sev_snp::parse_entry(reserved_raw).reserved_bits_present);

    std::uint8_t reserved_vmpl[sev_snp::kRmpEntrySize] = {};
    reserved_vmpl[13] = 0xF0U; // VMPL0 permission nibble bits 4..7
    CHECK(sev_snp::parse_entry(reserved_vmpl).reserved_bits_present);
}

void test_valid_4k_and_2m() {
    std::vector<std::uint8_t> rmp(sev_snp::kSubpagesPer2M *
                                  sev_snp::kRmpEntrySize);
    for (std::size_t i = 0; i < 4U; ++i) {
        write_entry(rmp, i,
                    make_4k(7U,
                            0x200000ULL + i * sev_snp::kPageSize4K));
    }
    VerifyReport small_report = sev_snp::verify_rmp(
        rmp.data(), rmp.size() / sev_snp::kRmpEntrySize, kBaseSpa);
    CHECK(small_report.ok());
    CHECK(small_report.assigned_frames == 4U);

    std::vector<std::uint8_t> large = make_live_2m(9U, 0x400000ULL);
    VerifyReport large_report = sev_snp::verify_rmp(
        large.data(),
        large.size() / sev_snp::kRmpEntrySize,
        kBaseSpa);
    CHECK(large_report.ok());
    CHECK(large_report.large_page_groups == 1U);
    CHECK(large_report.assigned_frames == sev_snp::kSubpagesPer2M);
}

void test_psmash_success() {
    std::vector<std::uint8_t> smashed =
        make_smashed_2m(11U, 0x600000ULL, true);
    VerifyReport report = sev_snp::verify_rmp(
        smashed.data(),
        smashed.size() / sev_snp::kRmpEntrySize,
        kBaseSpa);
    CHECK(report.ok());
    CHECK(report.smashed_groups == 1U);

    RmpEntry last = sev_snp::parse_entry(
        smashed.data() + (sev_snp::kSubpagesPer2M - 1U) *
                             sev_snp::kRmpEntrySize);
    CHECK(last.gpa == 0x600000ULL +
                          (sev_snp::kSubpagesPer2M - 1U) *
                              sev_snp::kPageSize4K);
    CHECK(last.validated);
    CHECK(last.asid == 11U);
}

void test_alias_same_asid_gpa_two_spa() {
    std::vector<std::uint8_t> rmp(2U * sev_snp::kRmpEntrySize);
    write_entry(rmp, 0, make_4k(5U, 0x800000ULL));
    write_entry(rmp, 1, make_4k(5U, 0x800000ULL));

    VerifyReport report =
        sev_snp::verify_rmp(rmp.data(), 2U, kBaseSpa);
    CHECK(report.count(ViolationCode::kAliasAsidGpa) == 1U);
    const Violation* violation =
        report.find_first(ViolationCode::kAliasAsidGpa);
    CHECK(violation != nullptr);
    if (violation != nullptr) {
        CHECK(violation->entry_index == 1U);
        CHECK(violation->spa == kBaseSpa + sev_snp::kPageSize4K);
        CHECK(violation->gpa == 0x800000ULL);
        CHECK(violation->asid == 5U);
    }
}

void test_cross_asid_and_2m_alias() {
    // Cross-ASID subpage hijack inside an unsmashed 2MB page.
    std::vector<std::uint8_t> hijack = make_live_2m(3U, 0xA00000ULL);
    append_continuation(hijack, 40U, 4U);
    VerifyReport report = sev_snp::verify_rmp(
        hijack.data(),
        hijack.size() / sev_snp::kRmpEntrySize,
        kBaseSpa);
    CHECK(report.count(ViolationCode::kCrossAsidSharing) == 1U);
    CHECK(report.count(ViolationCode::kSubpageTampered) == 1U);
    const Violation* violation =
        report.find_first(ViolationCode::kCrossAsidSharing);
    CHECK(violation != nullptr);
    if (violation != nullptr) {
        CHECK(violation->entry_index == 40U);
        CHECK(violation->asid == 4U);
    }

    // Two live 2MB groups aliasing the same guest GPA range.
    std::vector<std::uint8_t> two_groups(2U * sev_snp::kSubpagesPer2M *
                                         sev_snp::kRmpEntrySize);
    for (std::size_t group = 0; group < 2U; ++group) {
        std::size_t base = group * sev_snp::kSubpagesPer2M;
        write_entry(two_groups, base, make_2m(3U, 0xA00000ULL));
        for (std::size_t sub = 1; sub < sev_snp::kSubpagesPer2M;
             ++sub) {
            append_continuation(two_groups, base + sub, 3U);
        }
    }
    VerifyReport alias_report = sev_snp::verify_rmp(
        two_groups.data(),
        two_groups.size() / sev_snp::kRmpEntrySize,
        kBaseSpa);
    CHECK(alias_report.count(ViolationCode::kAliasAsidGpa) ==
          sev_snp::kSubpagesPer2M);
}

void test_unsmashed_subpage_tamper() {
    std::vector<std::uint8_t> large = make_live_2m(8U, 0xC00000ULL);

    // Continuation entry 10 turned into a head-format 4K entry: an
    // RMPUPDATE/Assigned change performed without PSMASH.
    write_entry(large, 10U, make_4k(8U, 0xC0A000ULL));
    VerifyReport report = sev_snp::verify_rmp(
        large.data(),
        large.size() / sev_snp::kRmpEntrySize,
        kBaseSpa);
    CHECK(report.count(ViolationCode::kSubpageTampered) == 1U);
    const Violation* violation =
        report.find_first(ViolationCode::kSubpageTampered);
    CHECK(violation != nullptr);
    if (violation != nullptr) {
        CHECK(violation->entry_index == 10U);
        CHECK(violation->spa == kBaseSpa + 10U * sev_snp::kPageSize4K);
    }

    // Validated-only mutation in the continuation high qword is rejected.
    std::vector<std::uint8_t> validated_tamper =
        make_live_2m(8U, 0xC00000ULL);
    std::size_t offset = 20U * sev_snp::kRmpEntrySize + 10U;
    validated_tamper[offset] = 0x08U; // high qword bit 19 (Validated)
    VerifyReport validated_report = sev_snp::verify_rmp(
        validated_tamper.data(),
        validated_tamper.size() / sev_snp::kRmpEntrySize,
        kBaseSpa);
    CHECK(validated_report.count(
              ViolationCode::kSubpageTampered) == 1U);

    // ASID-only mutation in the continuation low qword is rejected.
    std::vector<std::uint8_t> asid_tamper =
        make_live_2m(8U, 0xC00000ULL);
    append_continuation(asid_tamper, 33U, 99U);
    VerifyReport asid_report = sev_snp::verify_rmp(
        asid_tamper.data(),
        asid_tamper.size() / sev_snp::kRmpEntrySize,
        kBaseSpa);
    CHECK(asid_report.count(ViolationCode::kSubpageTampered) == 1U);
}

void test_smashed_inheritance_broken() {
    std::vector<std::uint8_t> smashed =
        make_smashed_2m(12U, 0xE00000ULL, true);

    // Subpage 5 keeps ASID but loses Validated.
    write_entry(smashed, 5U, make_4k(12U, 0xE05000ULL, false));
    VerifyReport report = sev_snp::verify_rmp(
        smashed.data(),
        smashed.size() / sev_snp::kRmpEntrySize,
        kBaseSpa);
    CHECK(report.count(ViolationCode::kSmashedInheritance) == 1U);

    // Non-incrementing GPA.
    std::vector<std::uint8_t> bad_gpa =
        make_smashed_2m(12U, 0xE00000ULL, true);
    write_entry(bad_gpa, 7U, make_4k(12U, 0xEEEE000ULL));
    VerifyReport gpa_report = sev_snp::verify_rmp(
        bad_gpa.data(),
        bad_gpa.size() / sev_snp::kRmpEntrySize,
        kBaseSpa);
    CHECK(gpa_report.count(
              ViolationCode::kSmashedInheritance) == 1U);

    // ASID split after PSMASH breaks the inherited parent ASID.
    std::vector<std::uint8_t> bad_asid =
        make_smashed_2m(12U, 0xE00000ULL, true);
    write_entry(bad_asid, 9U, make_4k(13U, 0xE09000ULL));
    VerifyReport asid_report = sev_snp::verify_rmp(
        bad_asid.data(),
        bad_asid.size() / sev_snp::kRmpEntrySize,
        kBaseSpa);
    CHECK(asid_report.count(
              ViolationCode::kSmashedInheritance) == 0U);
    // The group is no longer a smashed shape, so the alien 4K entry is
    // validated as an independent page; global (ASID,GPA) stays unique.
    CHECK(asid_report.ok());
}

void test_vmpl_inversion() {
    std::vector<std::uint8_t> rmp(sev_snp::kRmpEntrySize);
    RmpEntry entry = make_4k(6U, 0x3000ULL);
    entry.vmpl[0] =
        sev_snp::VmplPermissions{true, false, true, false, false};
    entry.vmpl[1] =
        sev_snp::VmplPermissions{true, false, true, false, false};
    entry.vmpl[2] =
        sev_snp::VmplPermissions{true, true, false, false, false};
    entry.vmpl[3] =
        sev_snp::VmplPermissions{true, false, false, true, false};
    write_entry(rmp, 0, entry);

    VerifyReport report =
        sev_snp::verify_rmp(rmp.data(), 1U, kBaseSpa);
    CHECK(report.count(ViolationCode::kVmplInversion) == 2U);

    // Monotonic hierarchy (each lower-privilege VMPL is a subset) is fine.
    RmpEntry monotonic = make_4k(6U, 0x3000ULL);
    write_entry(rmp, 0, monotonic);
    VerifyReport clean_report =
        sev_snp::verify_rmp(rmp.data(), 1U, kBaseSpa);
    CHECK(clean_report.count(ViolationCode::kVmplInversion) == 0U);
    CHECK(clean_report.ok());
}

void test_immutable_tamper() {
    std::vector<std::uint8_t> rmp(sev_snp::kRmpEntrySize);
    RmpEntry entry = make_4k(15U, 0x5000ULL, true, true);
    for (std::size_t level = 0; level < sev_snp::kVmplCount;
         ++level) {
        entry.vmpl[level].write = false;
    }
    write_entry(rmp, 0, entry);
    VerifyReport clean_report =
        sev_snp::verify_rmp(rmp.data(), 1U, kBaseSpa);
    CHECK(clean_report.ok());

    // Downgrading a firmware/VMSA page to writable.
    entry.vmpl[1].write = true;
    write_entry(rmp, 0, entry);
    VerifyReport writable_report =
        sev_snp::verify_rmp(rmp.data(), 1U, kBaseSpa);
    CHECK(writable_report.count(
              ViolationCode::kImmutableWritable) == 1U);
}

void test_guest_mapping_cross_check() {
    std::vector<std::uint8_t> rmp(3U * sev_snp::kRmpEntrySize);
    write_entry(rmp, 0, make_4k(21U, 0x100000ULL));
    write_entry(rmp, 1, make_4k(21U, 0x101000ULL));
    RmpEntry firmware = make_4k(21U, 0x102000ULL, true, true);
    write_entry(rmp, 2, firmware);

    std::vector<GuestMapping> mappings = {
        GuestMapping{21U, 0x100000ULL, 2U},
        GuestMapping{22U, 0x102000ULL, 1U}};
    VerifyConfig config;
    config.cross_check_guest_mappings = true;

    VerifyReport report = sev_snp::verify_rmp(
        rmp.data(), 3U, mappings, kBaseSpa, config);
    CHECK(report.count(
              ViolationCode::kImmutableReassigned) == 1U);
    CHECK(report.count(
              ViolationCode::kGuestMappingMismatch) == 0U);

    // A non-immutable owner mismatch is reported as a plain mismatch.
    std::vector<GuestMapping> wrong_mappings = {
        GuestMapping{99U, 0x100000ULL, 3U}};
    VerifyReport mismatch_report = sev_snp::verify_rmp(
        rmp.data(), 3U, wrong_mappings, kBaseSpa, config);
    CHECK(mismatch_report.count(
              ViolationCode::kGuestMappingMismatch) == 2U);
}

void test_misaligned_large_page() {
    std::vector<std::uint8_t> rmp(sev_snp::kSubpagesPer2M *
                                  sev_snp::kRmpEntrySize);
    for (std::size_t i = 0; i < sev_snp::kSubpagesPer2M; ++i) {
        append_continuation(rmp, i, 5U);
    }
    write_entry(rmp, 3U, make_2m(5U, 0x700000ULL));

    VerifyReport report = sev_snp::verify_rmp(
        rmp.data(),
        rmp.size() / sev_snp::kRmpEntrySize,
        kBaseSpa);
    CHECK(report.count(
              ViolationCode::kLargePageUnaligned) >= 1U);
}

void test_invalid_unassigned_and_alignment() {
    std::vector<std::uint8_t> rmp(2U * sev_snp::kRmpEntrySize);

    // Unassigned entry that still retains an ASID is an invalid state.
    RmpEntry stale = make_4k(31U, 0x9000ULL);
    stale.assigned = false;
    write_entry(rmp, 0, stale);

    // 2MB head (at a legal group head slot) whose GPA is not 2MiB aligned.
    std::vector<std::uint8_t> large = make_live_2m(31U, 0xA00000ULL);
    RmpEntry bad_gpa = make_2m(31U, 0xA01000ULL);
    write_entry(large, 0, bad_gpa);

    VerifyReport report =
        sev_snp::verify_rmp(rmp.data(), 2U, kBaseSpa);
    CHECK(report.count(ViolationCode::kInvalidEntry) == 1U);
    VerifyReport large_report = sev_snp::verify_rmp(
        large.data(),
        large.size() / sev_snp::kRmpEntrySize,
        kBaseSpa);
    CHECK(large_report.count(ViolationCode::kGpaAlignment) >= 1U);
}

} // namespace

int main() {
    test_parse_roundtrip();
    test_valid_4k_and_2m();
    test_psmash_success();
    test_alias_same_asid_gpa_two_spa();
    test_cross_asid_and_2m_alias();
    test_unsmashed_subpage_tamper();
    test_smashed_inheritance_broken();
    test_vmpl_inversion();
    test_immutable_tamper();
    test_guest_mapping_cross_check();
    test_misaligned_large_page();
    test_invalid_unassigned_and_alignment();

    std::printf("%d checks, %d failures\n", g_checks, g_failures);
    return g_failures == 0 ? 0 : 1;
}
