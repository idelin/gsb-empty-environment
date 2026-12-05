#include "txt_verify/txt_verify.hpp"

#include <algorithm>
#include <cstring>
#include <utility>
#include <vector>

namespace txtv {
namespace {

constexpr std::size_t kAcmHeaderBytes = 0x40;
constexpr std::uint64_t kDprSizeUnit = kMiB;
constexpr std::uint64_t kDprTopMask = 0xFFF00000ULL;
constexpr std::uint64_t kDprSizeMask = 0x0FULL;

constexpr std::uint64_t kBiosDataMinSize = 8;
constexpr std::uint64_t kOsMleDataMinSize = 8;
constexpr std::uint64_t kOsSinitDataMinSize = 0x58;
constexpr std::uint64_t kSinitMleDataMinSize = 0x4C;

void add_issue(std::vector<Issue>& issues, IssueCode code, const std::string& detail)
{
    issues.push_back(Issue{code, detail});
}

bool checked_add(std::uint64_t lhs, std::uint64_t rhs, std::uint64_t& result)
{
    if (rhs > UINT64_MAX - lhs) {
        return false;
    }
    result = lhs + rhs;
    return true;
}

std::uint32_t load_le32(const std::uint8_t* data)
{
    return static_cast<std::uint32_t>(data[0]) |
           (static_cast<std::uint32_t>(data[1]) << 8U) |
           (static_cast<std::uint32_t>(data[2]) << 16U) |
           (static_cast<std::uint32_t>(data[3]) << 24U);
}

std::uint64_t load_le64(const std::uint8_t* data)
{
    return static_cast<std::uint64_t>(load_le32(data)) |
           (static_cast<std::uint64_t>(load_le32(data + 4)) << 32U);
}

void store_le32(std::uint8_t* data, std::uint32_t value)
{
    data[0] = static_cast<std::uint8_t>(value);
    data[1] = static_cast<std::uint8_t>(value >> 8U);
    data[2] = static_cast<std::uint8_t>(value >> 16U);
    data[3] = static_cast<std::uint8_t>(value >> 24U);
}

void store_le64(std::uint8_t* data, std::uint64_t value)
{
    store_le32(data, static_cast<std::uint32_t>(value));
    store_le32(data + 4, static_cast<std::uint32_t>(value >> 32U));
}

bool ranges_overlap(const AddressRange& lhs, const AddressRange& rhs)
{
    const std::uint64_t low = std::max(lhs.base, rhs.base);
    const std::uint64_t high = std::min(lhs.end, rhs.end);
    return low < high;
}

std::vector<AddressRange> merge_ranges(std::vector<AddressRange> ranges)
{
    std::sort(ranges.begin(), ranges.end(),
              [](const AddressRange& lhs, const AddressRange& rhs) {
                  return lhs.base < rhs.base;
              });

    std::vector<AddressRange> merged;
    for (const AddressRange& range : ranges) {
        if (range.size == 0 || range.overflow) {
            continue;
        }
        if (merged.empty() || range.base > merged.back().end) {
            merged.push_back(range);
        } else if (range.end > merged.back().end) {
            merged.back().end = range.end;
            merged.back().size = merged.back().end - merged.back().base;
        }
    }
    return merged;
}

bool covered_by(const AddressRange& required, const std::vector<AddressRange>& coverage)
{
    if (required.size == 0 || required.overflow) {
        return true;
    }
    for (const AddressRange& range : coverage) {
        if (range.base <= required.base && range.end >= required.end) {
            return true;
        }
    }
    return false;
}

bool pmr_pair_matches(const std::uint64_t register_base,
                      const std::uint64_t register_size,
                      const std::uint64_t os_base,
                      const std::uint64_t os_limit,
                      std::string& detail)
{
    const bool active = register_base != 0 || register_size != 0 ||
                        os_base != 0 || os_limit != 0;
    if (!active) {
        return true;
    }

    if (register_base != os_base) {
        detail = "register base " + std::to_string(register_base) +
                 " differs from OsSinitData base " + std::to_string(os_base);
        return false;
    }

    std::uint64_t expected_end = 0;
    if (!checked_add(register_base, register_size, expected_end)) {
        detail = "register base plus size overflows";
        return false;
    }

    // Accept either an exclusive end or an inclusive last-byte limit.
    if (os_limit != expected_end &&
        !(expected_end != 0 && os_limit == expected_end - 1)) {
        detail = "OsSinitData limit " + std::to_string(os_limit) +
                 " does not describe the register range";
        return false;
    }
    return true;
}

} // namespace

const char* issue_code_name(IssueCode code)
{
    switch (code) {
    case IssueCode::InvalidSnapshot:
        return "InvalidSnapshot";
    case IssueCode::AcmBufferTooSmall:
        return "AcmBufferTooSmall";
    case IssueCode::AcmModuleTypeInvalid:
        return "AcmModuleTypeInvalid";
    case IssueCode::AcmModuleVendorInvalid:
        return "AcmModuleVendorInvalid";
    case IssueCode::AcmHeaderLengthInvalid:
        return "AcmHeaderLengthInvalid";
    case IssueCode::AcmSizeInvalid:
        return "AcmSizeInvalid";
    case IssueCode::AcmDebugSignedRejected:
        return "AcmDebugSignedRejected";
    case IssueCode::MleHeaderVersionRollback:
        return "MleHeaderVersionRollback";
    case IssueCode::HeapRangeOverflow:
        return "HeapRangeOverflow";
    case IssueCode::HeapBufferTooSmall:
        return "HeapBufferTooSmall";
    case IssueCode::HeapSegmentTooSmall:
        return "HeapSegmentTooSmall";
    case IssueCode::HeapSegmentOutOfBounds:
        return "HeapSegmentOutOfBounds";
    case IssueCode::HeapLengthOverflow:
        return "HeapLengthOverflow";
    case IssueCode::PmrAlignmentInvalid:
        return "PmrAlignmentInvalid";
    case IssueCode::PmrRangeOverflow:
        return "PmrRangeOverflow";
    case IssueCode::PmrRegisterMismatch:
        return "PmrRegisterMismatch";
    case IssueCode::DprUnlocked:
        return "DprUnlocked";
    case IssueCode::DprInvalid:
        return "DprInvalid";
    case IssueCode::AddressRangeOverflow:
        return "AddressRangeOverflow";
    case IssueCode::MleSizeMismatch:
        return "MleSizeMismatch";
    case IssueCode::MleMeasurementUnavailable:
        return "MleMeasurementUnavailable";
    case IssueCode::MemoryNotCovered:
        return "MemoryNotCovered";
    case IssueCode::RegionOverlap:
        return "RegionOverlap";
    case IssueCode::AcmDigestMismatch:
        return "AcmDigestMismatch";
    case IssueCode::BiosAcmIdMismatch:
        return "BiosAcmIdMismatch";
    case IssueCode::MleHashMismatch:
        return "MleHashMismatch";
    case IssueCode::PolicyMleDigestMismatch:
        return "PolicyMleDigestMismatch";
    case IssueCode::OsSinitDigestMismatch:
        return "OsSinitDigestMismatch";
    case IssueCode::PolicyControlMismatch:
        return "PolicyControlMismatch";
    case IssueCode::Pcr17Mismatch:
        return "Pcr17Mismatch";
    case IssueCode::Pcr18Mismatch:
        return "Pcr18Mismatch";
    }
    return "UnknownIssue";
}

bool make_range(std::uint64_t base, std::uint64_t size, AddressRange& range)
{
    range.base = base;
    range.size = size;
    range.end = 0;
    range.overflow = false;

    std::uint64_t end = 0;
    if (!checked_add(base, size, end)) {
        range.overflow = true;
        return false;
    }
    range.end = end;
    return true;
}

AcmParseResult parse_sinit_acm(const std::uint8_t* data, std::size_t size)
{
    AcmParseResult result;
    if (data == nullptr || size == 0) {
        add_issue(result.issues, IssueCode::InvalidSnapshot,
                  "SINIT ACM image is missing");
        return result;
    }
    if (size < kAcmHeaderBytes) {
        add_issue(result.issues, IssueCode::AcmBufferTooSmall,
                  "SINIT ACM is shorter than the 64-byte header");
        return result;
    }

    result.header.module_type = load_le32(data + 0x00);
    result.header.module_sub_type = load_le32(data + 0x04);
    result.header.header_len_dwords = load_le32(data + 0x08);
    result.header.header_version = load_le32(data + 0x0C);
    result.header.chipset_id = load_le32(data + 0x10);
    result.header.flags = load_le32(data + 0x14);
    result.header.module_vendor = load_le32(data + 0x18);
    result.header.size_dwords = load_le32(data + 0x1C);
    result.header.key_size_dwords = load_le32(data + 0x20);
    result.header.scratch_size_dwords = load_le32(data + 0x24);
    std::memcpy(result.header.info_table_uuid.data(), data + 0x28,
                result.header.info_table_uuid.size());
    result.header.sinit_min_mle_hdr_ver = load_le32(data + 0x38);
    result.header.capabilities = load_le32(data + 0x3C);

    if (result.header.module_type != kAcmModuleTypeSinit) {
        add_issue(result.issues, IssueCode::AcmModuleTypeInvalid,
                  "ModuleType must be 2 (SINIT)");
    }
    if (result.header.module_vendor != kAcmModuleVendorIntel) {
        add_issue(result.issues, IssueCode::AcmModuleVendorInvalid,
                  "ModuleVendor must be 0x8086");
    }

    result.header_len_bytes =
        static_cast<std::uint64_t>(result.header.header_len_dwords) * 4ULL;
    result.declared_size_bytes =
        static_cast<std::uint64_t>(result.header.size_dwords) * 4ULL;

    if (result.header.header_len_dwords < kAcmHeaderBytes / 4U) {
        add_issue(result.issues, IssueCode::AcmHeaderLengthInvalid,
                  "HeaderLen is smaller than the required header");
    }
    if (result.header_len_bytes > static_cast<std::uint64_t>(size)) {
        add_issue(result.issues, IssueCode::AcmHeaderLengthInvalid,
                  "HeaderLen points beyond the supplied ACM image");
    }
    if (result.declared_size_bytes == 0 ||
        result.declared_size_bytes > static_cast<std::uint64_t>(size)) {
        add_issue(result.issues, IssueCode::AcmSizeInvalid,
                  "Size does not fit inside the supplied ACM image");
    }
    if (result.declared_size_bytes < result.header_len_bytes) {
        add_issue(result.issues, IssueCode::AcmSizeInvalid,
                  "Size is smaller than HeaderLen");
    }
    if (result.declared_size_bytes == result.header_len_bytes) {
        add_issue(result.issues, IssueCode::AcmSizeInvalid,
                  "ACM declares an empty authenticated body");
    }

    if (result.declared_size_bytes >= result.header_len_bytes &&
        result.declared_size_bytes <= static_cast<std::uint64_t>(size)) {
        result.body_offset = result.header_len_bytes;
        result.body_length =
            result.declared_size_bytes - result.header_len_bytes;
    }

    result.valid = result.issues.empty();
    return result;
}

DprRegister DprRegister::decode(std::uint32_t raw)
{
    DprRegister result;
    result.lock = (raw & 0x01U) != 0;
    result.size_mb =
        static_cast<std::uint32_t>((raw & (kDprSizeMask << 4U)) >> 4U);
    result.top = static_cast<std::uint64_t>(raw & kDprTopMask);
    return result;
}

AddressRange DprRegister::protected_range() const
{
    AddressRange result;
    const std::uint64_t range_size =
        static_cast<std::uint64_t>(size_mb) * kDprSizeUnit;
    if (range_size > top) {
        result.size = range_size;
        result.overflow = true;
        return result;
    }

    result.base = top - range_size;
    result.size = range_size;
    result.end = top;
    result.overflow = false;
    return result;
}

HeapParseResult parse_txt_heap(std::uint64_t heap_base,
                               std::uint64_t heap_size,
                               const std::uint8_t* data,
                               std::size_t data_size)
{
    HeapParseResult result;
    AddressRange heap_range;
    if (!make_range(heap_base, heap_size, heap_range)) {
        add_issue(result.issues, IssueCode::HeapRangeOverflow,
                  "TXT_HEAP_BASE + TXT_HEAP_SIZE overflows 64 bits");
        return result;
    }
    if (heap_size == 0) {
        add_issue(result.issues, IssueCode::HeapRangeOverflow,
                  "TXT_HEAP_SIZE must be non-zero");
        return result;
    }
    if (data == nullptr ||
        static_cast<std::uint64_t>(data_size) < heap_size) {
        add_issue(result.issues, IssueCode::HeapBufferTooSmall,
                  "heap snapshot does not contain TXT_HEAP_SIZE bytes");
        return result;
    }

    const struct SegmentSpec {
        const char* name;
        std::uint64_t minimum_size;
    } segment_specs[] = {
        {"BiosData", kBiosDataMinSize},
        {"OsMleData", kOsMleDataMinSize},
        {"OsSinitData", kOsSinitDataMinSize},
        {"SinitMleData", kSinitMleDataMinSize},
    };

    std::uint64_t cursor = 0;
    for (std::size_t index = 0; index < 4; ++index) {
        const SegmentSpec& spec = segment_specs[index];
        if (cursor >= heap_size || heap_size - cursor < 8) {
            add_issue(result.issues, IssueCode::HeapSegmentOutOfBounds,
                      std::string(spec.name) +
                          " length prefix lies outside the TXT heap");
            return result;
        }

        std::uint64_t absolute_start = 0;
        if (!checked_add(heap_base, cursor, absolute_start)) {
            add_issue(result.issues, IssueCode::HeapLengthOverflow,
                      std::string(spec.name) + " start offset overflows");
            return result;
        }

        const std::uint64_t segment_size = load_le64(data + cursor);
        if (segment_size < 8) {
            add_issue(result.issues, IssueCode::HeapSegmentTooSmall,
                      std::string(spec.name) + " is smaller than its length prefix");
            return result;
        }
        if (segment_size < spec.minimum_size) {
            add_issue(result.issues, IssueCode::HeapSegmentTooSmall,
                      std::string(spec.name) + " is smaller than its required layout");
            return result;
        }

        std::uint64_t absolute_end = 0;
        if (!checked_add(absolute_start, segment_size, absolute_end)) {
            add_issue(result.issues, IssueCode::HeapLengthOverflow,
                      std::string(spec.name) +
                          " length wraps around the 64-bit address space");
            return result;
        }
        if (absolute_end > heap_range.end) {
            add_issue(result.issues, IssueCode::HeapSegmentOutOfBounds,
                      std::string(spec.name) +
                          " extends beyond TXT_HEAP_BASE + TXT_HEAP_SIZE");
            return result;
        }

        switch (index) {
        case 0:
            result.tables.bios_data_offset = absolute_start;
            result.tables.bios_data_size = segment_size;
            break;
        case 1:
            result.tables.os_mle_data_offset = absolute_start;
            result.tables.os_mle_data_size = segment_size;
            break;
        case 2: {
            result.tables.os_sinit_data_offset = absolute_start;
            result.tables.os_sinit_data_size = segment_size;
            const std::uint8_t* segment = data + cursor;
            result.tables.os_sinit_data.version = load_le32(segment + 0x08);
            result.tables.os_sinit_data.mle_page_table_base =
                load_le64(segment + 0x10);
            result.tables.os_sinit_data.mle_size = load_le64(segment + 0x18);
            result.tables.os_sinit_data.mle_hdr_base =
                load_le64(segment + 0x20);
            result.tables.os_sinit_data.vtd_pmrl_base =
                load_le64(segment + 0x28);
            result.tables.os_sinit_data.vtd_pmrl_limit =
                load_le64(segment + 0x30);
            result.tables.os_sinit_data.vtd_pmrh_base =
                load_le64(segment + 0x38);
            result.tables.os_sinit_data.vtd_pmrh_limit =
                load_le64(segment + 0x40);
            result.tables.os_sinit_data.lcp_po_base =
                load_le64(segment + 0x48);
            result.tables.os_sinit_data.lcp_po_size =
                load_le64(segment + 0x50);
            break;
        }
        case 3: {
            result.tables.sinit_mle_data_offset = absolute_start;
            result.tables.sinit_mle_data_size = segment_size;
            const std::uint8_t* segment = data + cursor;
            result.tables.sinit_mle_data.sinit_mle_data_size = segment_size;
            std::memcpy(result.tables.sinit_mle_data.bios_acm_id.data(),
                        segment + 0x08,
                        result.tables.sinit_mle_data.bios_acm_id.size());
            std::memcpy(result.tables.sinit_mle_data.mle_hash.data(),
                        segment + 0x28,
                        result.tables.sinit_mle_data.mle_hash.size());
            result.tables.sinit_mle_data.policy_control =
                load_le32(segment + 0x48);
            break;
        }
        default:
            break;
        }

        cursor = absolute_end - heap_base;
    }

    result.valid = result.issues.empty();
    return result;
}

bool VerificationReport::has(IssueCode code) const
{
    for (const Issue& issue : issues) {
        if (issue.code == code) {
            return true;
        }
    }
    return false;
}

Digest compute_acm_body_digest(const std::uint8_t* module,
                               std::size_t module_size,
                               std::uint32_t header_len_dwords,
                               std::uint32_t size_dwords)
{
    const std::uint64_t header_len =
        static_cast<std::uint64_t>(header_len_dwords) * 4ULL;
    const std::uint64_t declared_size =
        static_cast<std::uint64_t>(size_dwords) * 4ULL;
    if (module == nullptr || header_len > declared_size ||
        declared_size > static_cast<std::uint64_t>(module_size)) {
        return Digest{};
    }
    return sha256(module + header_len,
                  static_cast<std::size_t>(declared_size - header_len));
}

Digest compute_mle_digest(const std::uint8_t* data,
                          std::size_t size,
                          std::size_t page_size)
{
    if (page_size == 0 || (data == nullptr && size != 0)) {
        return Digest{};
    }

    Sha256 aggregate;
    std::size_t offset = 0;
    while (offset < size) {
        const std::size_t chunk =
            std::min(page_size, static_cast<std::size_t>(size - offset));
        const Digest page_digest = sha256(data + offset, chunk);
        aggregate.update(page_digest.data(), page_digest.size());
        offset += chunk;
    }
    return aggregate.finalize();
}

Digest compute_mle_digest(const std::vector<std::uint8_t>& data,
                          std::size_t page_size)
{
    return compute_mle_digest(data.data(), data.size(), page_size);
}

Digest compute_os_sinit_digest(const OsSinitData& os_sinit_data)
{
    std::array<std::uint8_t, 4 + 4 + 9 * 8> canonical{};
    store_le32(canonical.data(), os_sinit_data.version);
    store_le32(canonical.data() + 4, 0);

    const std::array<std::uint64_t, 9> fields = {
        os_sinit_data.mle_page_table_base,
        os_sinit_data.mle_size,
        os_sinit_data.mle_hdr_base,
        os_sinit_data.vtd_pmrl_base,
        os_sinit_data.vtd_pmrl_limit,
        os_sinit_data.vtd_pmrh_base,
        os_sinit_data.vtd_pmrh_limit,
        os_sinit_data.lcp_po_base,
        os_sinit_data.lcp_po_size,
    };
    for (std::size_t index = 0; index < fields.size(); ++index) {
        store_le64(canonical.data() + 8 + index * 8, fields[index]);
    }
    return sha256(canonical.data(), canonical.size());
}

Digest extend_pcr(const Digest& previous, const Digest& measured)
{
    Sha256 hash;
    hash.update(previous.data(), previous.size());
    hash.update(measured.data(), measured.size());
    return hash.finalize();
}

VerificationReport verify_launch(const LaunchSnapshot& snapshot,
                                const VerificationOptions& options)
{
    VerificationReport report;

    const AcmParseResult acm =
        parse_sinit_acm(snapshot.sinit_acm.bytes.data(),
                        snapshot.sinit_acm.bytes.size());
    report.issues.insert(report.issues.end(), acm.issues.begin(),
                         acm.issues.end());

    const HeapParseResult heap =
        parse_txt_heap(snapshot.heap.base, snapshot.heap.size,
                       snapshot.heap.bytes.data(), snapshot.heap.bytes.size());
    report.issues.insert(report.issues.end(), heap.issues.begin(),
                         heap.issues.end());

    if (acm.valid && options.production_mode &&
        (acm.header.flags & kAcmDebugSignedFlag) != 0) {
        add_issue(report.issues, IssueCode::AcmDebugSignedRejected,
                  "production policy rejects a DEBUG_SIGNED SINIT ACM");
    }

    if (acm.valid) {
        std::uint32_t mle_header_version = snapshot.mle_hdr_version;
        if (mle_header_version == 0 && heap.valid) {
            mle_header_version = heap.tables.os_sinit_data.version;
        }
        if (mle_header_version < acm.header.sinit_min_mle_hdr_ver) {
            add_issue(report.issues, IssueCode::MleHeaderVersionRollback,
                      "MleHdrVersion " + std::to_string(mle_header_version) +
                          " is below SinitMinMleHdrVer " +
                          std::to_string(acm.header.sinit_min_mle_hdr_ver));
        }
    }

    AddressRange acm_range;
    const bool acm_range_valid =
        acm.valid &&
        make_range(snapshot.sinit_acm.load_base, acm.declared_size_bytes,
                   acm_range);
    if (acm.valid && !acm_range_valid) {
        add_issue(report.issues, IssueCode::AddressRangeOverflow,
                  "SINIT ACM load range overflows 64 bits");
    }

    AddressRange heap_range;
    const bool heap_range_valid =
        make_range(snapshot.heap.base, snapshot.heap.size, heap_range);
    if (!heap_range_valid && !report.has(IssueCode::HeapRangeOverflow)) {
        add_issue(report.issues, IssueCode::HeapRangeOverflow,
                  "TXT heap range overflows 64 bits");
    }

    AddressRange mle_range;
    AddressRange page_table_range;
    AddressRange lcp_range;
    bool mle_range_valid = false;
    bool page_table_range_valid = false;
    bool lcp_range_valid = false;

    if (heap.valid) {
        const OsSinitData& os = heap.tables.os_sinit_data;
        if (make_range(os.mle_hdr_base, os.mle_size, mle_range)) {
            mle_range_valid = true;
        } else {
            add_issue(report.issues, IssueCode::AddressRangeOverflow,
                      "MLE image range overflows 64 bits");
        }
        if (make_range(os.mle_page_table_base, os.mle_size, page_table_range)) {
            page_table_range_valid = true;
        } else {
            add_issue(report.issues, IssueCode::AddressRangeOverflow,
                      "MLE page table range overflows 64 bits");
        }
        if (make_range(os.lcp_po_base, os.lcp_po_size, lcp_range)) {
            lcp_range_valid = true;
        } else {
            add_issue(report.issues, IssueCode::AddressRangeOverflow,
                      "LCP policy range overflows 64 bits");
        }

        if (os.mle_size == 0) {
            add_issue(report.issues, IssueCode::MleSizeMismatch,
                      "OsSinitData MleSize must be non-zero");
        } else if (os.mle_size !=
                   static_cast<std::uint64_t>(snapshot.mle.bytes.size())) {
            add_issue(report.issues, IssueCode::MleSizeMismatch,
                      "OsSinitData MleSize does not match the MLE snapshot");
        }
        if (snapshot.mle.page_size == 0) {
            add_issue(report.issues, IssueCode::MleMeasurementUnavailable,
                      "MLE page size must be non-zero for page measurement");
        }
    }

    if ((snapshot.registers.vtd_pmrl_base % kTwoMiB) != 0) {
        add_issue(report.issues, IssueCode::PmrAlignmentInvalid,
                  "VTD_PMRL_BASE is not 2 MiB aligned");
    }
    if ((snapshot.registers.vtd_pmrl_size % kTwoMiB) != 0) {
        add_issue(report.issues, IssueCode::PmrAlignmentInvalid,
                  "VTD_PMRL_SIZE is not 2 MiB aligned");
    }
    if ((snapshot.registers.vtd_pmrh_base % kTwoMiB) != 0) {
        add_issue(report.issues, IssueCode::PmrAlignmentInvalid,
                  "VTD_PMRH_BASE is not 2 MiB aligned");
    }
    if ((snapshot.registers.vtd_pmrh_size % kTwoMiB) != 0) {
        add_issue(report.issues, IssueCode::PmrAlignmentInvalid,
                  "VTD_PMRH_SIZE is not 2 MiB aligned");
    }

    AddressRange pmrl_range;
    const bool pmrl_range_valid =
        make_range(snapshot.registers.vtd_pmrl_base,
                   snapshot.registers.vtd_pmrl_size, pmrl_range);
    if (!pmrl_range_valid) {
        add_issue(report.issues, IssueCode::PmrRangeOverflow,
                  "VTD PMRL range overflows 64 bits");
    }

    AddressRange pmrh_range;
    const bool pmrh_range_valid =
        make_range(snapshot.registers.vtd_pmrh_base,
                   snapshot.registers.vtd_pmrh_size, pmrh_range);
    if (!pmrh_range_valid) {
        add_issue(report.issues, IssueCode::PmrRangeOverflow,
                  "VTD PMRH range overflows 64 bits");
    }

    if (heap.valid) {
        std::string mismatch_detail;
        if (!pmr_pair_matches(snapshot.registers.vtd_pmrl_base,
                              snapshot.registers.vtd_pmrl_size,
                              heap.tables.os_sinit_data.vtd_pmrl_base,
                              heap.tables.os_sinit_data.vtd_pmrl_limit,
                              mismatch_detail)) {
            add_issue(report.issues, IssueCode::PmrRegisterMismatch,
                      "PMRL: " + mismatch_detail);
        }
        mismatch_detail.clear();
        if (!pmr_pair_matches(snapshot.registers.vtd_pmrh_base,
                              snapshot.registers.vtd_pmrh_size,
                              heap.tables.os_sinit_data.vtd_pmrh_base,
                              heap.tables.os_sinit_data.vtd_pmrh_limit,
                              mismatch_detail)) {
            add_issue(report.issues, IssueCode::PmrRegisterMismatch,
                      "PMRH: " + mismatch_detail);
        }
    }

    const DprRegister dpr = DprRegister::decode(snapshot.registers.dpr_raw);
    const AddressRange dpr_range = dpr.protected_range();
    bool dpr_range_valid = false;
    if (!dpr.lock) {
        add_issue(report.issues, IssueCode::DprUnlocked,
                  "DPR lock bit is clear; DMA isolation is not authoritative");
    } else {
        if (dpr.size_mb == 0) {
            add_issue(report.issues, IssueCode::DprInvalid,
                      "locked DPR declares a zero-sized protected range");
        } else if (dpr_range.overflow) {
            add_issue(report.issues, IssueCode::DprInvalid,
                      "DPR TOP is below its protected size");
        } else if ((dpr.top % kMiB) != 0) {
            add_issue(report.issues, IssueCode::DprInvalid,
                      "DPR TOP is not 1 MiB aligned");
        } else {
            dpr_range_valid = true;
        }
    }

    std::vector<AddressRange> coverage;
    if (pmrl_range_valid && pmrl_range.size != 0) {
        coverage.push_back(pmrl_range);
    }
    if (pmrh_range_valid && pmrh_range.size != 0) {
        coverage.push_back(pmrh_range);
    }
    if (dpr_range_valid && dpr_range.size != 0) {
        coverage.push_back(dpr_range);
    }
    const std::vector<AddressRange> merged_coverage = merge_ranges(coverage);

    if (heap.valid) {
        const OsSinitData& os = heap.tables.os_sinit_data;
        if (os.mle_size != 0 && mle_range_valid &&
            !covered_by(mle_range, merged_coverage)) {
            add_issue(report.issues, IssueCode::MemoryNotCovered,
                      "MLE image is not fully covered by PMR/DPR");
        }
        if (os.mle_size != 0 && page_table_range_valid &&
            !covered_by(page_table_range, merged_coverage)) {
            add_issue(report.issues, IssueCode::MemoryNotCovered,
                      "MLE page table is not fully covered by PMR/DPR");
        }
    }

    std::vector<std::pair<std::string, AddressRange>> regions;
    if (acm_range_valid && acm_range.size != 0) {
        regions.emplace_back("SINIT ACM", acm_range);
    }
    if (heap_range_valid && heap_range.size != 0) {
        regions.emplace_back("TXT heap", heap_range);
    }
    if (heap.valid && mle_range_valid && mle_range.size != 0) {
        regions.emplace_back("MLE image", mle_range);
    }
    if (heap.valid && lcp_range_valid && lcp_range.size != 0) {
        regions.emplace_back("LCP policy", lcp_range);
    }
    for (std::size_t lhs = 0; lhs < regions.size(); ++lhs) {
        for (std::size_t rhs = lhs + 1; rhs < regions.size(); ++rhs) {
            if (ranges_overlap(regions[lhs].second, regions[rhs].second)) {
                add_issue(report.issues, IssueCode::RegionOverlap,
                          regions[lhs].first + " overlaps " +
                              regions[rhs].first);
            }
        }
    }

    if (acm.valid) {
        report.measurements.acm_body_digest =
            compute_acm_body_digest(snapshot.sinit_acm.bytes.data(),
                                    snapshot.sinit_acm.bytes.size(),
                                    acm.header.header_len_dwords,
                                    acm.header.size_dwords);
        report.measurements.acm_body_digest_valid = true;
    }

    if (heap.valid) {
        report.measurements.os_sinit_digest =
            compute_os_sinit_digest(heap.tables.os_sinit_data);
        report.measurements.os_sinit_digest_valid = true;

        if (snapshot.mle.page_size != 0 &&
            heap.tables.os_sinit_data.mle_size != 0 &&
            heap.tables.os_sinit_data.mle_size ==
                static_cast<std::uint64_t>(snapshot.mle.bytes.size())) {
            report.measurements.mle_digest =
                compute_mle_digest(snapshot.mle.bytes.data(),
                                   snapshot.mle.bytes.size(),
                                   snapshot.mle.page_size);
            report.measurements.mle_digest_valid = true;
        }
    }

    if (report.measurements.acm_body_digest_valid &&
        report.measurements.os_sinit_digest_valid) {
        const Digest zero_pcr{};
        report.measurements.pcr17 =
            extend_pcr(extend_pcr(zero_pcr,
                                  report.measurements.acm_body_digest),
                       report.measurements.os_sinit_digest);
        report.measurements.pcr17_valid = true;
        if (report.measurements.mle_digest_valid) {
            report.measurements.pcr18 =
                extend_pcr(report.measurements.pcr17,
                           report.measurements.mle_digest);
            report.measurements.pcr18_valid = true;
        }
    }

    if (report.measurements.acm_body_digest_valid &&
        !constant_time_equal(report.measurements.acm_body_digest,
                             snapshot.expected.acm_body_digest)) {
        add_issue(report.issues, IssueCode::AcmDigestMismatch,
                  "SINIT ACM body digest does not match the policy");
    }
    if (report.measurements.os_sinit_digest_valid &&
        !constant_time_equal(report.measurements.os_sinit_digest,
                             snapshot.expected.os_sinit_digest)) {
        add_issue(report.issues, IssueCode::OsSinitDigestMismatch,
                  "OsSinitData parameter digest does not match the policy");
    }
    if (heap.valid) {
        if (!constant_time_equal(heap.tables.sinit_mle_data.mle_hash,
                                 snapshot.expected.mle_digest)) {
            add_issue(report.issues, IssueCode::PolicyMleDigestMismatch,
                      "SinitMleData MleHash does not match the policy");
        }
        if (!constant_time_equal(heap.tables.sinit_mle_data.bios_acm_id,
                                 snapshot.expected.bios_acm_id)) {
            add_issue(report.issues, IssueCode::BiosAcmIdMismatch,
                      "SinitMleData BiosAcmId does not match the policy");
        }
        if (heap.tables.sinit_mle_data.policy_control !=
            snapshot.expected.policy_control) {
            add_issue(report.issues, IssueCode::PolicyControlMismatch,
                      "SinitMleData PolicyControl does not match the policy");
        }
    }
    if (report.measurements.mle_digest_valid) {
        if (!constant_time_equal(report.measurements.mle_digest,
                                 heap.tables.sinit_mle_data.mle_hash)) {
            add_issue(report.issues, IssueCode::MleHashMismatch,
                      "recomputed MLE digest does not match SinitMleData");
        }
        if (!constant_time_equal(report.measurements.mle_digest,
                                 snapshot.expected.mle_digest)) {
            add_issue(report.issues, IssueCode::PolicyMleDigestMismatch,
                      "recomputed MLE digest does not match the policy");
        }
    }
    if (report.measurements.pcr17_valid &&
        !constant_time_equal(report.measurements.pcr17,
                             snapshot.expected.pcr17)) {
        add_issue(report.issues, IssueCode::Pcr17Mismatch,
                  "recomputed PCR17 does not match the policy");
    }
    if (report.measurements.pcr18_valid &&
        !constant_time_equal(report.measurements.pcr18,
                             snapshot.expected.pcr18)) {
        add_issue(report.issues, IssueCode::Pcr18Mismatch,
                  "recomputed PCR18 does not match the policy");
    }

    return report;
}

} // namespace txtv
