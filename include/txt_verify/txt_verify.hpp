#ifndef TXT_VERIFY_TXT_VERIFY_HPP
#define TXT_VERIFY_TXT_VERIFY_HPP

#include "txt_verify/sha256.hpp"

#include <array>
#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

namespace txtv {

constexpr std::uint32_t kAcmModuleTypeSinit = 2U;
constexpr std::uint32_t kAcmModuleVendorIntel = 0x8086U;
constexpr std::uint32_t kAcmDebugSignedFlag = 1U << 0U;

constexpr std::uint64_t kMiB = 1024ULL * 1024ULL;
constexpr std::uint64_t kTwoMiB = 2ULL * kMiB;

enum class IssueCode : std::uint8_t {
    InvalidSnapshot,
    AcmBufferTooSmall,
    AcmModuleTypeInvalid,
    AcmModuleVendorInvalid,
    AcmHeaderLengthInvalid,
    AcmSizeInvalid,
    AcmDebugSignedRejected,
    MleHeaderVersionRollback,
    HeapRangeOverflow,
    HeapBufferTooSmall,
    HeapSegmentTooSmall,
    HeapSegmentOutOfBounds,
    HeapLengthOverflow,
    PmrAlignmentInvalid,
    PmrRangeOverflow,
    PmrRegisterMismatch,
    DprUnlocked,
    DprInvalid,
    AddressRangeOverflow,
    MleSizeMismatch,
    MleMeasurementUnavailable,
    MemoryNotCovered,
    RegionOverlap,
    AcmDigestMismatch,
    BiosAcmIdMismatch,
    MleHashMismatch,
    PolicyMleDigestMismatch,
    OsSinitDigestMismatch,
    PolicyControlMismatch,
    Pcr17Mismatch,
    Pcr18Mismatch,
};

struct Issue {
    IssueCode code = IssueCode::InvalidSnapshot;
    std::string detail;
};

const char* issue_code_name(IssueCode code);

struct AddressRange {
    std::uint64_t base = 0;
    std::uint64_t size = 0;
    std::uint64_t end = 0;
    bool overflow = false;
};

bool make_range(std::uint64_t base, std::uint64_t size, AddressRange& range);

struct SinitAcmHeader {
    std::uint32_t module_type = 0;
    std::uint32_t module_sub_type = 0;
    std::uint32_t header_len_dwords = 0;
    std::uint32_t header_version = 0;
    std::uint32_t chipset_id = 0;
    std::uint32_t flags = 0;
    std::uint32_t module_vendor = 0;
    std::uint32_t size_dwords = 0;
    std::uint32_t key_size_dwords = 0;
    std::uint32_t scratch_size_dwords = 0;
    std::array<std::uint8_t, 16> info_table_uuid{};
    std::uint32_t sinit_min_mle_hdr_ver = 0;
    std::uint32_t capabilities = 0;
};

struct AcmParseResult {
    bool valid = false;
    SinitAcmHeader header{};
    std::uint64_t header_len_bytes = 0;
    std::uint64_t declared_size_bytes = 0;
    std::uint64_t body_offset = 0;
    std::uint64_t body_length = 0;
    std::vector<Issue> issues;
};

AcmParseResult parse_sinit_acm(const std::uint8_t* data, std::size_t size);

struct DprRegister {
    bool lock = false;
    std::uint32_t size_mb = 0;
    std::uint64_t top = 0;

    static DprRegister decode(std::uint32_t raw);
    AddressRange protected_range() const;
};

struct TxtRegisterSnapshot {
    std::uint32_t dpr_raw = 0;
    std::uint64_t vtd_pmrl_base = 0;
    std::uint64_t vtd_pmrl_size = 0;
    std::uint64_t vtd_pmrh_base = 0;
    std::uint64_t vtd_pmrh_size = 0;
};

struct OsSinitData {
    std::uint32_t version = 0;
    std::uint64_t mle_page_table_base = 0;
    std::uint64_t mle_size = 0;
    std::uint64_t mle_hdr_base = 0;
    std::uint64_t vtd_pmrl_base = 0;
    std::uint64_t vtd_pmrl_limit = 0;
    std::uint64_t vtd_pmrh_base = 0;
    std::uint64_t vtd_pmrh_limit = 0;
    std::uint64_t lcp_po_base = 0;
    std::uint64_t lcp_po_size = 0;
};

struct SinitMleData {
    std::uint64_t sinit_mle_data_size = 0;
    Digest bios_acm_id{};
    Digest mle_hash{};
    std::uint32_t policy_control = 0;
};

struct TxtHeapTables {
    std::uint64_t bios_data_offset = 0;
    std::uint64_t bios_data_size = 0;
    std::uint64_t os_mle_data_offset = 0;
    std::uint64_t os_mle_data_size = 0;
    std::uint64_t os_sinit_data_offset = 0;
    std::uint64_t os_sinit_data_size = 0;
    std::uint64_t sinit_mle_data_offset = 0;
    std::uint64_t sinit_mle_data_size = 0;
    OsSinitData os_sinit_data{};
    SinitMleData sinit_mle_data{};
};

struct HeapParseResult {
    bool valid = false;
    TxtHeapTables tables{};
    std::vector<Issue> issues;
};

HeapParseResult parse_txt_heap(std::uint64_t heap_base,
                               std::uint64_t heap_size,
                               const std::uint8_t* data,
                               std::size_t data_size);

struct SinitAcmImage {
    std::uint64_t load_base = 0;
    std::vector<std::uint8_t> bytes;
};

struct TxtHeapImage {
    std::uint64_t base = 0;
    std::uint64_t size = 0;
    std::vector<std::uint8_t> bytes;
};

struct MleImageSnapshot {
    std::vector<std::uint8_t> bytes;
    std::size_t page_size = 4096;
};

struct ExpectedPolicy {
    Digest acm_body_digest{};
    Digest bios_acm_id{};
    Digest mle_digest{};
    Digest os_sinit_digest{};
    Digest pcr17{};
    Digest pcr18{};
    std::uint32_t policy_control = 0;
};

struct LaunchSnapshot {
    SinitAcmImage sinit_acm;
    TxtHeapImage heap;
    MleImageSnapshot mle;
    TxtRegisterSnapshot registers;
    ExpectedPolicy expected;

    // MLE header version read from the MLE header. If left at zero, Version
    // from OsSinitData is used as a compatibility fallback.
    std::uint32_t mle_hdr_version = 0;
};

struct VerificationOptions {
    bool production_mode = true;
};

struct Measurements {
    Digest acm_body_digest{};
    Digest mle_digest{};
    Digest os_sinit_digest{};
    Digest pcr17{};
    Digest pcr18{};
    bool acm_body_digest_valid = false;
    bool mle_digest_valid = false;
    bool os_sinit_digest_valid = false;
    bool pcr17_valid = false;
    bool pcr18_valid = false;
};

struct VerificationReport {
    std::vector<Issue> issues;
    Measurements measurements{};

    bool ok() const { return issues.empty(); }
    bool has(IssueCode code) const;
};

VerificationReport verify_launch(const LaunchSnapshot& snapshot,
                                const VerificationOptions& options = {});

Digest compute_acm_body_digest(const std::uint8_t* module,
                               std::size_t module_size,
                               std::uint32_t header_len_dwords,
                               std::uint32_t size_dwords);

Digest compute_mle_digest(const std::uint8_t* data,
                          std::size_t size,
                          std::size_t page_size);
Digest compute_mle_digest(const std::vector<std::uint8_t>& data,
                          std::size_t page_size);

Digest compute_os_sinit_digest(const OsSinitData& os_sinit_data);

Digest extend_pcr(const Digest& previous, const Digest& measured);

} // namespace txtv

#endif // TXT_VERIFY_TXT_VERIFY_HPP
