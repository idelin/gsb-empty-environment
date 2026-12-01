// Unit tests for the SEV-SNP RMP audit core.
//
// No third-party framework: a tiny CHECK macro harness with an explicit
// runner. The binary exits non-zero if any check fails and is registered
// with CTest via add_test().

#include "rmp_audit/rmp_auditor.hpp"
#include "rmp_audit/rmp_entry.hpp"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <iostream>
#include <string>
#include <vector>

using namespace rmp_audit;

namespace {

int g_check_count = 0;
int g_failure_count = 0;

#define RMP_CHECK(condition)                                                   \
    do {                                                                       \
        ++g_check_count;                                                       \
        if (!(condition)) {                                                    \
            ++g_failure_count;                                                 \
            std::cerr << "  CHECK FAILED " << __FILE__ << ':' << __LINE__      \
                      << " : " #condition << '\n';                             \
        }                                                                      \
    } while (0)

#define RMP_CHECK_EQ(actual, expected)                                         \
    do {                                                                       \
        auto rmp_actual_ = (actual);                                           \
        auto rmp_expected_ = (expected);                                       \
        ++g_check_count;                                                       \
        if (rmp_actual_ != rmp_expected_) {                                    \
            ++g_failure_count;                                                 \
            std::cerr << "  CHECK_EQ FAILED " << __FILE__ << ':' << __LINE__   \
                      << " : " #actual " != " #expected << " ("                \
                      << rmp_actual_ << " != " << rmp_expected_ << ")\n";     \
        }                                                                      \
    } while (0)

#define RMP_CHECK_OK(result)                                                   \
    do {                                                                       \
        AuditResult rmp_result_ = (result);                                    \
        ++g_check_count;                                                       \
        if (!rmp_result_.ok()) {                                               \
            ++g_failure_count;                                                 \
            std::cerr << "  EXPECTED OK " << __FILE__ << ':' << __LINE__       \
                      << " got " << status_name(rmp_result_.code) << ": "      \
                      << rmp_result_.detail << '\n';                           \
        }                                                                      \
    } while (0)

#define RMP_CHECK_CODE(result, expected_code)                                  \
    do {                                                                       \
        AuditResult rmp_result_ = (result);                                    \
        ++g_check_count;                                                       \
        if (rmp_result_.code != RmpStatus::expected_code) {                    \
            ++g_failure_count;                                                 \
            std::cerr << "  EXPECTED " #expected_code << ' '                   \
                      << __FILE__ << ':' << __LINE__ << " got "                \
                      << status_name(rmp_result_.code) << ": "                 \
                      << rmp_result_.detail << '\n';                           \
        }                                                                      \
    } while (0)

constexpr std::uint64_t kFourKiB = kPageSize4KiB;

RmpEntry make_entry(std::uint64_t pfn, std::uint32_t asid, std::uint64_t gpa,
                    PageSizeKind page_size = PageSizeKind::Page4K,
                    bool immutable = false, bool validated = false) {
    RmpEntry entry;
    entry.pfn = pfn;
    entry.asid = asid;
    entry.gpa = gpa;
    entry.page_size = page_size;
    entry.assigned = true;
    entry.immutable = immutable;
    entry.validated = validated;
    entry.vmpl_perm[0] = static_cast<std::uint8_t>(kVmplPermRead |
                                                   kVmplPermWrite);
    entry.vmpl_perm[1] = static_cast<std::uint8_t>(kVmplPermRead |
                                                   kVmplPermWrite);
    entry.vmpl_perm[2] = static_cast<std::uint8_t>(kVmplPermRead);
    entry.vmpl_perm[3] = 0;
    return entry;
}

RmpEntryWire encode_or_die(const RmpEntry& entry) {
    RmpEntryWire wire{};
    AuditResult result = encode_rmp_entry(entry, wire);
    RMP_CHECK(result.ok());
    return wire;
}

RmpUpdateRequest assign_request(std::uint64_t pfn, const RmpEntry& entry,
                                bool revoke_notified = false) {
    RmpUpdateRequest request;
    request.op = RmpUpdateOp::Assign;
    request.pfn = pfn;
    request.entry = entry;
    request.guest_revoke_notified = revoke_notified;
    return request;
}

RmpUpdateRequest reclaim_request(std::uint64_t pfn,
                                bool revoke_notified = false) {
    RmpUpdateRequest request;
    request.op = RmpUpdateOp::Reclaim;
    request.pfn = pfn;
    request.guest_revoke_notified = revoke_notified;
    return request;
}

PvalidateRequest validate_request(std::uint32_t asid, std::uint64_t gpa,
                                  bool validate) {
    return PvalidateRequest{asid, gpa, validate};
}

RmpAdjustRequest adjust_request(std::uint32_t asid, std::uint64_t gpa,
                                std::uint8_t requester, std::uint8_t target,
                                std::uint8_t new_perm) {
    return RmpAdjustRequest{asid, gpa, requester, target, new_perm};
}

std::vector<std::uint8_t> make_image(std::size_t slot_count) {
    return std::vector<std::uint8_t>(slot_count * kRmpEntryWireSize, 0);
}

void put_entry(std::vector<std::uint8_t>& image, std::uint64_t slot_pfn,
               const RmpEntry& entry) {
    RmpEntryWire wire = encode_or_die(entry);
    const std::size_t offset =
        static_cast<std::size_t>(slot_pfn) * kRmpEntryWireSize;
    std::copy(wire.begin(), wire.end(),
              image.begin() + static_cast<std::ptrdiff_t>(offset));
}

void run_test(const char* name, void (*test_fn)()) {
    std::cout << "[ RUN      ] " << name << '\n';
    test_fn();
    std::cout << "[ DONE     ] " << name << '\n';
}

}  // namespace

// ---------------------------------------------------------------------------
// 1. Wire layout: exact 16-byte encoding and field round-trip.
// ---------------------------------------------------------------------------
void test_wire_layout_binary() {
    RmpEntry entry = make_entry(/*pfn=*/12345, /*asid=*/0x11223344U,
                                /*gpa=*/0x1122334455667000ULL);
    entry.assigned = true;
    entry.immutable = true;
    entry.validated = true;
    entry.vmpl_perm[0] = 0x3;  // R+W
    entry.vmpl_perm[1] = 0x1;  // R
    entry.vmpl_perm[2] = 0x2;  // W
    entry.vmpl_perm[3] = 0x4;  // X

    RmpEntryWire wire = encode_or_die(entry);

    RMP_CHECK_EQ(wire.size(), kRmpEntryWireSize);
    // flags = Assigned(0x01) | Immutable(0x08) | Validated(0x10) = 0x19;
    // PageSize = 4K encoding 0.
    RMP_CHECK_EQ(static_cast<unsigned int>(wire[0]), 0x19U);
    // VMPL nibbles: V0=0x3 low, V1=0x1 high -> 0x13.
    RMP_CHECK_EQ(static_cast<unsigned int>(wire[1]), 0x13U);
    // V2=0x2 low, V3=0x4 high -> 0x42.
    RMP_CHECK_EQ(static_cast<unsigned int>(wire[2]), 0x42U);
    RMP_CHECK_EQ(static_cast<unsigned int>(wire[3]), 0x00U);
    // ASID little-endian at offset 4.
    RMP_CHECK_EQ(static_cast<unsigned int>(wire[4]), 0x44U);
    RMP_CHECK_EQ(static_cast<unsigned int>(wire[5]), 0x33U);
    RMP_CHECK_EQ(static_cast<unsigned int>(wire[6]), 0x22U);
    RMP_CHECK_EQ(static_cast<unsigned int>(wire[7]), 0x11U);
    // GPA little-endian at offset 8.
    RMP_CHECK_EQ(static_cast<unsigned int>(wire[8]), 0x00U);
    RMP_CHECK_EQ(static_cast<unsigned int>(wire[9]), 0x70U);
    RMP_CHECK_EQ(static_cast<unsigned int>(wire[10]), 0x66U);
    RMP_CHECK_EQ(static_cast<unsigned int>(wire[11]), 0x55U);
    RMP_CHECK_EQ(static_cast<unsigned int>(wire[12]), 0x44U);
    RMP_CHECK_EQ(static_cast<unsigned int>(wire[13]), 0x33U);
    RMP_CHECK_EQ(static_cast<unsigned int>(wire[14]), 0x22U);
    RMP_CHECK_EQ(static_cast<unsigned int>(wire[15]), 0x11U);

    RmpEntry decoded;
    RMP_CHECK_OK(decode_rmp_entry(wire, /*pfn=*/12345, decoded));
    RMP_CHECK_EQ(decoded.pfn, 12345ULL);
    RMP_CHECK_EQ(decoded.asid, 0x11223344U);
    RMP_CHECK_EQ(decoded.gpa, 0x1122334455667000ULL);
    RMP_CHECK(decoded.assigned);
    RMP_CHECK(decoded.immutable);
    RMP_CHECK(decoded.validated);
    RMP_CHECK_EQ(static_cast<unsigned int>(decoded.page_size),
                 static_cast<unsigned int>(PageSizeKind::Page4K));
    RMP_CHECK_EQ(static_cast<unsigned int>(decoded.vmpl_perm[0]), 0x3U);
    RMP_CHECK_EQ(static_cast<unsigned int>(decoded.vmpl_perm[1]), 0x1U);
    RMP_CHECK_EQ(static_cast<unsigned int>(decoded.vmpl_perm[2]), 0x2U);
    RMP_CHECK_EQ(static_cast<unsigned int>(decoded.vmpl_perm[3]), 0x4U);
}

// ---------------------------------------------------------------------------
// 2. Parser rejects reserved bits in every reserved position.
// ---------------------------------------------------------------------------
void test_wire_rejects_reserved_bits() {
    RmpEntry decoded;

    RmpEntryWire wire{};
    wire[0] = 0x20U;  // flags reserved bit 5.
    RMP_CHECK_CODE(decode_rmp_entry(wire, 0, decoded), ReservedBitsSet);

    wire = RmpEntryWire{};
    wire[0] = 0x80U;  // flags reserved bit 7.
    RMP_CHECK_CODE(decode_rmp_entry(wire, 0, decoded), ReservedBitsSet);

    wire = RmpEntryWire{};
    wire[3] = 0x01U;  // reserved byte at offset 3.
    RMP_CHECK_CODE(decode_rmp_entry(wire, 0, decoded), ReservedBitsSet);

    wire = RmpEntryWire{};
    wire[1] = 0x08U;  // reserved high bit of VMPL0 nibble.
    RMP_CHECK_CODE(decode_rmp_entry(wire, 0, decoded), ReservedBitsSet);

    wire = RmpEntryWire{};
    wire[2] = 0x80U;  // reserved high bit of VMPL3 nibble.
    RMP_CHECK_CODE(decode_rmp_entry(wire, 0, decoded), ReservedBitsSet);

    std::array<std::uint8_t, 8> short_buffer{};
    RMP_CHECK_CODE(
        decode_rmp_entry(short_buffer.data(), short_buffer.size(), 0, decoded),
        BufferTooShort);

    RmpEntry bad_mask = make_entry(10, 1, kFourKiB);
    bad_mask.vmpl_perm[0] = 0x8U;
    RmpEntryWire bad_wire{};
    RMP_CHECK_CODE(encode_rmp_entry(bad_mask, bad_wire),
                  InvalidVmplPermissionMask);

    RmpEntry zero_asid = make_entry(10, 0, kFourKiB);
    zero_asid.assigned = true;
    RmpEntryWire asid_wire{};
    RMP_CHECK_CODE(encode_rmp_entry(zero_asid, asid_wire), InvalidAsid);
}

// ---------------------------------------------------------------------------
// 3. Parser rejects illegal PageSize encoding and missing alignment.
// ---------------------------------------------------------------------------
void test_wire_rejects_bad_pagesize_and_alignment() {
    RmpEntry decoded;

    RmpEntryWire wire{};
    wire[0] = 0x04U;  // flags bits[2:1] = 0b10: reserved PageSize encoding.
    RMP_CHECK_CODE(decode_rmp_entry(wire, 0, decoded),
                  InvalidPageSizeEncoding);

    wire = RmpEntryWire{};
    wire[0] = 0x06U;  // flags bits[2:1] = 0b11: reserved PageSize encoding.
    RMP_CHECK_CODE(decode_rmp_entry(wire, 0, decoded),
                  InvalidPageSizeEncoding);

    // 2 MiB entry at a PFN that is not 512-frame aligned.
    wire = RmpEntryWire{};
    wire[0] = 0x02U;  // flags bits[2:1] = 0b01: PageSize = 2 MiB.
    RMP_CHECK_CODE(decode_rmp_entry(wire, /*pfn=*/100, decoded),
                  HugePagePfnNotAligned);

    // 2 MiB entry at aligned PFN but GPA only 4 KiB aligned.
    wire = RmpEntryWire{};
    wire[0] = 0x02U;
    wire[8] = 0x00U;
    wire[9] = 0x10U;  // GPA = 0x1000.
    RMP_CHECK_CODE(decode_rmp_entry(wire, /*pfn=*/1024, decoded),
                  GpaNotPageAligned);

    // 4 KiB entry with a GPA that is not page aligned.
    wire = RmpEntryWire{};
    wire[8] = 0x01U;  // GPA = 0x1.
    RMP_CHECK_CODE(decode_rmp_entry(wire, 0, decoded),
                  GpaNotPageAligned);

    // Well-formed 2 MiB entry decodes and reports the right size.
    RmpEntry huge = make_entry(/*pfn=*/2048, /*asid=*/3,
                               /*gpa=*/0x400000ULL, PageSizeKind::Page2M);
    RmpEntryWire huge_wire = encode_or_die(huge);
    RMP_CHECK_OK(decode_rmp_entry(huge_wire, 2048, decoded));
    RMP_CHECK_EQ(static_cast<unsigned int>(decoded.page_size),
                 static_cast<unsigned int>(PageSizeKind::Page2M));
    RMP_CHECK(is_2m_pfn_aligned(2048));
    RMP_CHECK(!is_2m_pfn_aligned(2049));
    RMP_CHECK(is_2m_gpa_aligned(0x400000ULL));
    RMP_CHECK(!is_2m_gpa_aligned(0x401000ULL));
}

// ---------------------------------------------------------------------------
// 4. Happy path: 4 KiB assign -> PVALIDATE -> VMPL tighten -> revoke -> reclaim.
// ---------------------------------------------------------------------------
void test_normal_4k_lifecycle_and_vmpl_tightening() {
    RmpAuditor auditor;
    constexpr std::uint64_t kPfn = 4096;
    constexpr std::uint32_t kAsid = 1;
    constexpr std::uint64_t kGpa = 0x01000000ULL;  // 16 MiB.

    RmpEntry page = make_entry(kPfn, kAsid, kGpa);
    RMP_CHECK_OK(auditor.rmp_update(assign_request(kPfn, page)));
    RMP_CHECK_EQ(auditor.assigned_entry_count(), 1U);
    RMP_CHECK_EQ(auditor.owner_asid_at_pfn(kPfn), kAsid);

    const RmpEntry* mapped = auditor.entry_at_gpa(kAsid, kGpa);
    RMP_CHECK(mapped != nullptr);
    if (mapped != nullptr) {
        RMP_CHECK_EQ(mapped->pfn, kPfn);
        RMP_CHECK(!mapped->validated);
    }

    // Only the Guest PVALIDATE path may set Validated.
    RMP_CHECK_OK(auditor.pvalidate(validate_request(kAsid, kGpa, true)));
    const RmpEntry* validated = auditor.entry_at_pfn(kPfn);
    RMP_CHECK(validated != nullptr);
    if (validated != nullptr) {
        RMP_CHECK(validated->validated);
    }
    RMP_CHECK_CODE(auditor.pvalidate(validate_request(kAsid, kGpa, true)),
                  InvalidPvalidateTransition);

    // VMPL0 tightens VMPL1 from R+W (0x3) to R-only (0x1).
    RMP_CHECK_OK(auditor.rmp_adjust(adjust_request(
        kAsid, kGpa, /*requester=*/0, /*target=*/1, kVmplPermRead)));
    const RmpEntry* adjusted = auditor.entry_at_gpa(kAsid, kGpa);
    RMP_CHECK(adjusted != nullptr);
    if (adjusted != nullptr) {
        RMP_CHECK_EQ(static_cast<unsigned int>(adjusted->vmpl_perm[1]), 0x1U);
    }

    // Re-adding write permission is a widening and must be blocked.
    RMP_CHECK_CODE(auditor.rmp_adjust(adjust_request(
                       kAsid, kGpa, 0, 1,
                       static_cast<std::uint8_t>(kVmplPermRead |
                                                 kVmplPermWrite))),
                   VmplPermissionWidening);

    // Guest revokes validation, then Hypervisor reclaims.
    RMP_CHECK_OK(auditor.pvalidate(validate_request(kAsid, kGpa, false)));
    RMP_CHECK_CODE(auditor.pvalidate(validate_request(kAsid, kGpa, false)),
                  InvalidPvalidateTransition);
    RMP_CHECK_OK(auditor.rmp_update(reclaim_request(kPfn)));
    RMP_CHECK(auditor.entry_at_pfn(kPfn) == nullptr);
    RMP_CHECK(auditor.entry_at_gpa(kAsid, kGpa) == nullptr);
    RMP_CHECK_EQ(auditor.assigned_entry_count(), 0U);
    RMP_CHECK_EQ(auditor.covered_frame_count(), 0U);
}

// ---------------------------------------------------------------------------
// 5. Happy path: 2 MiB allocation covers 512 frames and VMPL tightening.
// ---------------------------------------------------------------------------
void test_normal_2m_allocation_and_tightening() {
    RmpAuditor auditor;
    constexpr std::uint64_t kBasePfn = 1024;  // 1024 % 512 == 0.
    constexpr std::uint32_t kAsid = 2;
    constexpr std::uint64_t kGpa = 0x00200000ULL;  // 2 MiB.

    RmpEntry huge = make_entry(kBasePfn, kAsid, kGpa, PageSizeKind::Page2M);
    for (std::uint8_t& mask : huge.vmpl_perm) {
        mask = static_cast<std::uint8_t>(kVmplPermRead | kVmplPermWrite |
                                         kVmplPermExec);
    }
    RMP_CHECK_OK(auditor.rmp_update(assign_request(kBasePfn, huge)));

    RMP_CHECK_EQ(auditor.assigned_entry_count(), 1U);
    RMP_CHECK_EQ(auditor.covered_frame_count(), k4kFramesPer2m);
    RMP_CHECK_EQ(auditor.owner_asid_at_pfn(kBasePfn), kAsid);
    RMP_CHECK_EQ(auditor.owner_asid_at_pfn(kBasePfn + 1), kAsid);
    RMP_CHECK_EQ(auditor.owner_asid_at_pfn(kBasePfn + 511), kAsid);
    RMP_CHECK_EQ(auditor.owner_asid_at_pfn(kBasePfn + 512), 0U);

    const RmpEntry* mapped = auditor.entry_at_gpa(kAsid, kGpa);
    RMP_CHECK(mapped != nullptr);
    if (mapped != nullptr) {
        RMP_CHECK_EQ(mapped->pfn, kBasePfn);
        RMP_CHECK_EQ(static_cast<unsigned int>(mapped->page_size),
                     static_cast<unsigned int>(PageSizeKind::Page2M));
    }

    // Tighten VMPL2 RWX -> R and VMPL3 RWX -> none.
    RMP_CHECK_OK(auditor.rmp_adjust(adjust_request(
        kAsid, kGpa, 0, 2, kVmplPermRead)));
    RMP_CHECK_OK(auditor.rmp_adjust(adjust_request(
        kAsid, kGpa, 0, 3, /*new_perm=*/0)));
    const RmpEntry* tightened = auditor.entry_at_gpa(kAsid, kGpa);
    RMP_CHECK(tightened != nullptr);
    if (tightened != nullptr) {
        RMP_CHECK_EQ(static_cast<unsigned int>(tightened->vmpl_perm[2]),
                     0x1U);
        RMP_CHECK_EQ(static_cast<unsigned int>(tightened->vmpl_perm[3]), 0x0U);
        RMP_CHECK_EQ(static_cast<unsigned int>(tightened->vmpl_perm[0]), 0x7U);
    }

    // Reclaim the whole 2 MiB region and verify all frame maps are gone.
    RMP_CHECK_OK(auditor.rmp_update(reclaim_request(kBasePfn + 17)));
    RMP_CHECK_EQ(auditor.covered_frame_count(), 0U);
    RMP_CHECK(auditor.entry_at_gpa(kAsid, kGpa) == nullptr);
}

// ---------------------------------------------------------------------------
// 6. Cross-ASID PFN alias: same host PFN assigned to two tenants.
// ---------------------------------------------------------------------------
void test_cross_asid_pfn_alias_blocked() {
    RmpAuditor auditor;
    constexpr std::uint64_t kPfn = 5000;
    constexpr std::uint32_t kAsidA = 1;
    constexpr std::uint32_t kAsidB = 2;
    constexpr std::uint64_t kGpaA = 0x00100000ULL;
    constexpr std::uint64_t kGpaB = 0x00200000ULL;

    RMP_CHECK_OK(auditor.rmp_update(
        assign_request(kPfn, make_entry(kPfn, kAsidA, kGpaA))));

    // Malicious / buggy HV tries to hand the same PFN to ASID B.
    RMP_CHECK_CODE(auditor.rmp_update(
                       assign_request(kPfn, make_entry(kPfn, kAsidB, kGpaB))),
                   PfnAliasedToOtherAsid);

    // Original tenant mapping must be untouched.
    RMP_CHECK_EQ(auditor.owner_asid_at_pfn(kPfn), kAsidA);
    RMP_CHECK(auditor.entry_at_gpa(kAsidA, kGpaA) != nullptr);
    RMP_CHECK(auditor.entry_at_gpa(kAsidB, kGpaB) == nullptr);
    RMP_CHECK_EQ(auditor.assigned_entry_count(), 1U);

    // Reverse direction invariant: same (ASID, GPA) cannot map to two PFNs.
    RmpAuditor second;
    constexpr std::uint32_t kSharedAsid = 7;
    constexpr std::uint64_t kSharedGpa = 0x00500000ULL;
    RMP_CHECK_OK(second.rmp_update(
        assign_request(6000, make_entry(6000, kSharedAsid, kSharedGpa))));
    RMP_CHECK_CODE(second.rmp_update(
                       assign_request(7000, make_entry(7000, kSharedAsid,
                                                      kSharedGpa))),
                   GpaMappedToMultiplePfns);
    RMP_CHECK_EQ(second.owner_asid_at_pfn(7000), 0U);
}

// ---------------------------------------------------------------------------
// 7. 2 MiB / 4 KiB mixed-size conflicts, including the split-to-other-tenant
//    attack and the safe reclaim-then-split recovery.
// ---------------------------------------------------------------------------
void test_2m_4k_mixed_size_conflict() {
    // Order A: 4 KiB page exists first, then a 2 MiB region overlaps it.
    {
        RmpAuditor auditor;
        RMP_CHECK_OK(auditor.rmp_update(
            assign_request(1500, make_entry(1500, 1, 0x00150000ULL))));
        RmpEntry huge = make_entry(1024, 1, 0x00200000ULL,
                                   PageSizeKind::Page2M);
        RMP_CHECK_CODE(auditor.rmp_update(assign_request(1024, huge)),
                       HugePageRegionOverlap);
        RMP_CHECK_EQ(auditor.assigned_entry_count(), 1U);
    }

    // Order B: live 2 MiB region, attacker splits an interior 4 KiB frame and
    // assigns it to a different tenant (the aliasing attack from the spec).
    {
        RmpAuditor auditor;
        constexpr std::uint64_t kBase = 2048;
        constexpr std::uint64_t kSubPfn = kBase + 100;
        RmpEntry huge = make_entry(kBase, 1, 0x00200000ULL,
                                   PageSizeKind::Page2M);
        RMP_CHECK_OK(auditor.rmp_update(assign_request(kBase, huge)));

        const std::uint64_t sub_gpa = 0x00200000ULL + 100ULL * kFourKiB;
        RmpEntry alias = make_entry(kSubPfn, 2, sub_gpa);
        RMP_CHECK_CODE(auditor.rmp_update(assign_request(kSubPfn, alias)),
                       HugePageSubpageSplit);
        RMP_CHECK_EQ(auditor.owner_asid_at_pfn(kSubPfn), 1U);
        RMP_CHECK(auditor.entry_at_gpa(2, sub_gpa) == nullptr);

        // Correct recovery: revoke/reclaim the 2 MiB allocation first, then
        // the interior 4 KiB page may be assigned to tenant 2.
        RMP_CHECK_OK(auditor.rmp_update(reclaim_request(kBase)));
        RMP_CHECK_OK(auditor.rmp_update(assign_request(kSubPfn, alias)));
        RMP_CHECK_EQ(auditor.owner_asid_at_pfn(kSubPfn), 2U);
        RMP_CHECK(auditor.entry_at_gpa(2, sub_gpa) != nullptr);
    }

    // Image-level mixed-size conflict is detected during batch audit too.
    {
        std::vector<std::uint8_t> image = make_image(1600);
        put_entry(image, 1024,
                  make_entry(1024, 1, 0x00200000ULL, PageSizeKind::Page2M));
        put_entry(image, 1100, make_entry(1100, 2, 0x00300000ULL));
        RmpAuditor auditor;
        RMP_CHECK_CODE(auditor.load_rmp_image(image), HugePageSubpageSplit);
    }
}

// ---------------------------------------------------------------------------
// 8. Hypervisor must not be able to forge the Validated bit, neither through
//    the typed request nor by crafting raw 16-byte wire bytes.
// ---------------------------------------------------------------------------
void test_hv_cannot_forge_validated() {
    RmpAuditor auditor;

    RmpEntry forged = make_entry(8000, 1, 0x00800000ULL);
    forged.validated = true;
    RMP_CHECK_CODE(auditor.rmp_update(assign_request(8000, forged)),
                   HvSetValidatedBit);
    RMP_CHECK(auditor.entry_at_pfn(8000) == nullptr);
    RMP_CHECK_EQ(auditor.assigned_entry_count(), 0U);

    // Binary-level forgery: craft a wire slot whose flags byte has V bit set,
    // parse it through the production decoder, then try to submit via RMPUPDATE.
    RmpEntryWire forged_wire = encode_or_die(forged);
    RmpEntry decoded;
    RMP_CHECK_OK(decode_rmp_entry(forged_wire, 8001, decoded));
    RMP_CHECK(decoded.validated);
    RMP_CHECK_CODE(auditor.rmp_update(assign_request(8001, decoded)),
                   HvSetValidatedBit);
    RMP_CHECK(auditor.entry_at_pfn(8001) == nullptr);

    // The legitimate guest path is the only way to reach Validated=1.
    RmpEntry honest = make_entry(8002, 1, 0x00801000ULL);
    RMP_CHECK_OK(auditor.rmp_update(assign_request(8002, honest)));
    RMP_CHECK(!auditor.entry_at_pfn(8002)->validated);
    RMP_CHECK_OK(auditor.pvalidate(validate_request(1, 0x00801000ULL, true)));
    RMP_CHECK(auditor.entry_at_pfn(8002)->validated);
}

// ---------------------------------------------------------------------------
// 9. Low-privilege VMPL cannot touch higher-privilege or its own mask, and
//    cannot widen permissions.
// ---------------------------------------------------------------------------
void test_low_vmpl_privilege_escalation_blocked() {
    RmpAuditor auditor;
    constexpr std::uint32_t kAsid = 5;
    constexpr std::uint64_t kGpa = 0x00900000ULL;
    constexpr std::uint64_t kPfn = 9000;

    RmpEntry page = make_entry(kPfn, kAsid, kGpa);
    page.vmpl_perm[0] = 0x7;  // VMPL0: R+W+X
    page.vmpl_perm[1] = 0x3;  // VMPL1: R+W
    page.vmpl_perm[2] = 0x1;  // VMPL2: R
    page.vmpl_perm[3] = 0x1;  // VMPL3: R
    RMP_CHECK_OK(auditor.rmp_update(assign_request(kPfn, page)));

    // VMPL3 tries to grant itself RWX (self-escalation).
    RMP_CHECK_CODE(auditor.rmp_adjust(adjust_request(
                       kAsid, kGpa, /*requester=*/3, /*target=*/3, 0x7)),
                   VmplAuthorityViolation);

    // VMPL3 tries to rewrite VMPL0's mask.
    RMP_CHECK_CODE(auditor.rmp_adjust(adjust_request(kAsid, kGpa, 3, 0, 0x7)),
                   VmplAuthorityViolation);

    // VMPL2 tries to modify the higher-privilege VMPL1.
    RMP_CHECK_CODE(auditor.rmp_adjust(adjust_request(kAsid, kGpa, 2, 1, 0x3)),
                   VmplAuthorityViolation);

    // Out-of-range VMPL indices.
    RMP_CHECK_CODE(auditor.rmp_adjust(adjust_request(kAsid, kGpa, 4, 0, 0x1)),
                   VmplIndexOutOfRange);
    RMP_CHECK_CODE(auditor.rmp_adjust(adjust_request(kAsid, kGpa, 0, 4, 0x1)),
                   VmplIndexOutOfRange);

    // Authority ordering is satisfied (VMPL1 -> VMPL3) but the new mask adds
    // write/execute bits over the current read-only mask: widening blocked.
    RMP_CHECK_CODE(auditor.rmp_adjust(adjust_request(kAsid, kGpa, 1, 3, 0x7)),
                   VmplPermissionWidening);

    // Every attack leaves the matrix unchanged.
    const RmpEntry* current = auditor.entry_at_gpa(kAsid, kGpa);
    RMP_CHECK(current != nullptr);
    if (current != nullptr) {
        RMP_CHECK_EQ(static_cast<unsigned int>(current->vmpl_perm[0]), 0x7U);
        RMP_CHECK_EQ(static_cast<unsigned int>(current->vmpl_perm[1]), 0x3U);
        RMP_CHECK_EQ(static_cast<unsigned int>(current->vmpl_perm[2]), 0x1U);
        RMP_CHECK_EQ(static_cast<unsigned int>(current->vmpl_perm[3]), 0x1U);
    }

    // Legitimate tightening by the highest-privilege VMPL0.
    RMP_CHECK_OK(auditor.rmp_adjust(adjust_request(
        kAsid, kGpa, 0, 1, kVmplPermRead)));
    RMP_CHECK_OK(auditor.rmp_adjust(adjust_request(kAsid, kGpa, 0, 3, 0)));
    const RmpEntry* tightened = auditor.entry_at_gpa(kAsid, kGpa);
    RMP_CHECK(tightened != nullptr);
    if (tightened != nullptr) {
        RMP_CHECK_EQ(static_cast<unsigned int>(tightened->vmpl_perm[1]), 0x1U);
        RMP_CHECK_EQ(static_cast<unsigned int>(tightened->vmpl_perm[3]), 0x0U);
    }
}

// ---------------------------------------------------------------------------
// 10. Immutable firmware/VMSA pages reject overwrite and reclaim.
// ---------------------------------------------------------------------------
void test_immutable_page_protection() {
    RmpAuditor auditor;
    constexpr std::uint64_t kPfn = 12000;
    constexpr std::uint32_t kAsid = 1;
    constexpr std::uint64_t kGpa = 0x00C00000ULL;

    RmpEntry firmware = make_entry(kPfn, kAsid, kGpa, PageSizeKind::Page4K,
                                   /*immutable=*/true);
    RMP_CHECK_OK(auditor.rmp_update(assign_request(kPfn, firmware)));
    RMP_CHECK(auditor.entry_at_pfn(kPfn)->immutable);

    // Any RMPUPDATE overwrite of the immutable entry is denied.
    RmpEntry overwrite = firmware;
    overwrite.vmpl_perm[0] = kVmplPermRead;
    RMP_CHECK_CODE(auditor.rmp_update(assign_request(kPfn, overwrite)),
                   ImmutableWriteDenied);

    // Reclaim is also an overwrite of the immutable table entry.
    RMP_CHECK_CODE(auditor.rmp_update(reclaim_request(kPfn)),
                   ImmutableWriteDenied);

    // Even after the guest validates the firmware page, immutability holds.
    RMP_CHECK_OK(auditor.pvalidate(validate_request(kAsid, kGpa, true)));
    RMP_CHECK_CODE(auditor.rmp_update(reclaim_request(kPfn)),
                   ImmutableWriteDenied);

    const RmpEntry* intact = auditor.entry_at_pfn(kPfn);
    RMP_CHECK(intact != nullptr);
    if (intact != nullptr) {
        RMP_CHECK(intact->immutable);
        RMP_CHECK(intact->validated);
        RMP_CHECK_EQ(static_cast<unsigned int>(intact->vmpl_perm[0]),
                     static_cast<unsigned int>(firmware.vmpl_perm[0]));
    }
    RMP_CHECK_EQ(auditor.owner_asid_at_pfn(kPfn), kAsid);
}

// ---------------------------------------------------------------------------
// 11. Assigned+Validated pages cannot be remapped/reclaimed before the Guest
//     revocation handshake; the canonical revoke -> reclaim -> reassign flow
//     and the VMM-notified fast path both work.
// ---------------------------------------------------------------------------
void test_validated_remap_requires_revoke() {
    RmpAuditor auditor;
    constexpr std::uint64_t kPfn = 13000;
    constexpr std::uint32_t kAsidA = 1;
    constexpr std::uint32_t kAsidB = 2;
    constexpr std::uint64_t kGpaA = 0x00D00000ULL;
    constexpr std::uint64_t kGpaB = 0x00E00000ULL;

    RMP_CHECK_OK(auditor.rmp_update(
        assign_request(kPfn, make_entry(kPfn, kAsidA, kGpaA))));
    RMP_CHECK_OK(auditor.pvalidate(validate_request(kAsidA, kGpaA, true)));

    // Direct remap to another tenant without guest revocation is blocked.
    RMP_CHECK_CODE(auditor.rmp_update(
                       assign_request(kPfn, make_entry(kPfn, kAsidB, kGpaB))),
                   ValidatedRemapWithoutRevoke);

    // Direct reclaim of a still-validated page is blocked too.
    RMP_CHECK_CODE(auditor.rmp_update(reclaim_request(kPfn)),
                   ValidatedRemapWithoutRevoke);

    // Shadow state is unchanged.
    const RmpEntry* current = auditor.entry_at_pfn(kPfn);
    RMP_CHECK(current != nullptr);
    if (current != nullptr) {
        RMP_CHECK(current->validated);
        RMP_CHECK_EQ(current->asid, kAsidA);
        RMP_CHECK_EQ(current->gpa, kGpaA);
    }

    // Canonical safe flow: Guest PVALIDATE invalidate (revocation), then HV
    // reclaim, then assign to the new tenant.
    RMP_CHECK_OK(auditor.pvalidate(validate_request(kAsidA, kGpaA, false)));
    RMP_CHECK_OK(auditor.rmp_update(reclaim_request(kPfn)));
    RMP_CHECK(auditor.entry_at_pfn(kPfn) == nullptr);
    RMP_CHECK_OK(auditor.rmp_update(
        assign_request(kPfn, make_entry(kPfn, kAsidB, kGpaB))));
    RMP_CHECK_EQ(auditor.owner_asid_at_pfn(kPfn), kAsidB);
    RMP_CHECK(auditor.entry_at_gpa(kAsidB, kGpaB) != nullptr);

    // VMM-handshake fast path: with recorded guest-revoke notification the HV
    // may reclaim a page whose Validated bit is still set in the shadow RMP.
    RmpAuditor fast;
    constexpr std::uint64_t kFastPfn = 13001;
    constexpr std::uint64_t kFastGpa = 0x00D01000ULL;
    RMP_CHECK_OK(fast.rmp_update(
        assign_request(kFastPfn, make_entry(kFastPfn, 1, kFastGpa))));
    RMP_CHECK_OK(fast.pvalidate(validate_request(1, kFastGpa, true)));
    RMP_CHECK_CODE(fast.rmp_update(reclaim_request(kFastPfn)),
                   ValidatedRemapWithoutRevoke);
    RMP_CHECK_OK(fast.rmp_update(
        reclaim_request(kFastPfn, /*revoke_notified=*/true)));
    RMP_CHECK(fast.entry_at_pfn(kFastPfn) == nullptr);
}

// ---------------------------------------------------------------------------
// 12. Batch image audit: valid image builds the maps; malformed images are
//     rejected and the previous state survives a failed reload.
// ---------------------------------------------------------------------------
void test_image_load_and_corruption_rollback() {
    std::vector<std::uint8_t> image = make_image(1600);
    put_entry(image, 64, make_entry(64, 1, 0x00100000ULL));
    put_entry(image, 65, make_entry(65, 1, 0x00101000ULL));
    RmpEntry huge = make_entry(1024, 2, 0x00200000ULL, PageSizeKind::Page2M);
    for (std::uint8_t& mask : huge.vmpl_perm) {
        mask = 0x3;
    }
    put_entry(image, 1024, huge);

    RmpAuditor auditor;
    RMP_CHECK_OK(auditor.load_rmp_image(image));
    RMP_CHECK_EQ(auditor.assigned_entry_count(), 3U);
    RMP_CHECK_EQ(auditor.covered_frame_count(), 2U + k4kFramesPer2m);
    RMP_CHECK_EQ(auditor.owner_asid_at_pfn(64), 1U);
    RMP_CHECK_EQ(auditor.owner_asid_at_pfn(65), 1U);
    RMP_CHECK_EQ(auditor.owner_asid_at_pfn(1024), 2U);
    RMP_CHECK_EQ(auditor.owner_asid_at_pfn(1535), 2U);
    RMP_CHECK(auditor.entry_at_gpa(2, 0x00200000ULL) != nullptr);

    // Corrupt a reserved flag bit in a copy and reload: rejection plus state
    // rollback to the previously audited image.
    std::vector<std::uint8_t> corrupted = image;
    corrupted[static_cast<std::size_t>(64) * kRmpEntryWireSize] |= 0x20U;
    RMP_CHECK_CODE(auditor.load_rmp_image(corrupted), ReservedBitsSet);
    RMP_CHECK_EQ(auditor.assigned_entry_count(), 3U);
    RMP_CHECK_EQ(auditor.owner_asid_at_pfn(64), 1U);

    // Truncated / mis-sized image.
    std::vector<std::uint8_t> truncated(100, 0);
    RMP_CHECK_CODE(auditor.load_rmp_image(truncated), InvalidImageLength);
    RMP_CHECK_EQ(auditor.assigned_entry_count(), 3U);

    // Duplicate (ASID, GPA) across two distinct 4 KiB slots in one image.
    std::vector<std::uint8_t> dup_gpa = make_image(300);
    put_entry(dup_gpa, 100, make_entry(100, 3, 0x00400000ULL));
    put_entry(dup_gpa, 200, make_entry(200, 3, 0x00400000ULL));
    RmpAuditor dup_auditor;
    RMP_CHECK_CODE(dup_auditor.load_rmp_image(dup_gpa),
                   GpaMappedToMultiplePfns);
}

// ---------------------------------------------------------------------------
// 13. Status names are stable and all result codes are reachable strings.
// ---------------------------------------------------------------------------
void test_status_names() {
    RMP_CHECK(std::string(status_name(RmpStatus::Ok)) == "Ok");
    RMP_CHECK(std::string(status_name(RmpStatus::ReservedBitsSet)) ==
              "ReservedBitsSet");
    RMP_CHECK(std::string(status_name(RmpStatus::PfnAliasedToOtherAsid)) ==
              "PfnAliasedToOtherAsid");
    RMP_CHECK(std::string(status_name(RmpStatus::VmplAuthorityViolation)) ==
              "VmplAuthorityViolation");
    RMP_CHECK(AuditResult::success().ok());
    RMP_CHECK(!AuditResult::failure(RmpStatus::RmpEntryNotFound, "x").ok());
}

int main() {
    run_test("wire_layout_binary", test_wire_layout_binary);
    run_test("wire_rejects_reserved_bits", test_wire_rejects_reserved_bits);
    run_test("wire_rejects_bad_pagesize_and_alignment",
             test_wire_rejects_bad_pagesize_and_alignment);
    run_test("normal_4k_lifecycle_and_vmpl_tightening",
             test_normal_4k_lifecycle_and_vmpl_tightening);
    run_test("normal_2m_allocation_and_tightening",
             test_normal_2m_allocation_and_tightening);
    run_test("cross_asid_pfn_alias_blocked", test_cross_asid_pfn_alias_blocked);
    run_test("2m_4k_mixed_size_conflict", test_2m_4k_mixed_size_conflict);
    run_test("hv_cannot_forge_validated", test_hv_cannot_forge_validated);
    run_test("low_vmpl_privilege_escalation_blocked",
             test_low_vmpl_privilege_escalation_blocked);
    run_test("immutable_page_protection", test_immutable_page_protection);
    run_test("validated_remap_requires_revoke",
             test_validated_remap_requires_revoke);
    run_test("image_load_and_corruption_rollback",
             test_image_load_and_corruption_rollback);
    run_test("status_names", test_status_names);

    std::cout << "==================================================\n";
    std::cout << "RMP audit tests: " << g_check_count << " checks, "
              << g_failure_count << " failures\n";
    std::cout << "==================================================\n";
    return g_failure_count == 0 ? 0 : 1;
}
