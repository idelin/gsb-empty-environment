#include "nvme_guard/nvme_guard.hpp"

#include <algorithm>
#include <limits>

namespace nvme_guard {

namespace {

constexpr std::uint64_t kU64Max = std::numeric_limits<std::uint64_t>::max();

std::uint8_t le_u8(const std::uint8_t* p) { return p[0]; }

std::uint16_t le_u16(const std::uint8_t* p) {
    return static_cast<std::uint16_t>(
        static_cast<std::uint16_t>(p[0]) |
        (static_cast<std::uint16_t>(p[1]) << 8));
}

std::uint32_t le_u32(const std::uint8_t* p) {
    return static_cast<std::uint32_t>(p[0]) |
           (static_cast<std::uint32_t>(p[1]) << 8) |
           (static_cast<std::uint32_t>(p[2]) << 16) |
           (static_cast<std::uint32_t>(p[3]) << 24);
}

std::uint64_t le_u64(const std::uint8_t* p) {
    std::uint64_t value = 0;
    for (int i = 0; i < 8; ++i) {
        value |= static_cast<std::uint64_t>(p[i]) << (8 * i);
    }
    return value;
}

// Unsigned checked addition. Returns true on wraparound; *out is always
// the wrapped sum but callers must treat the error as fatal.
bool add_u64_overflow(std::uint64_t a, std::uint64_t b, std::uint64_t* out) {
    *out = a + b;
    return b > (kU64Max - a);
}

bool mul_u64_overflow(std::uint64_t a, std::uint64_t b, std::uint64_t* out) {
    if (a != 0 && b > (kU64Max / a)) {
        return true;
    }
    *out = a * b;
    return false;
}

Error fail_report(VerificationReport& report, Error code, const char* message) {
    report.error = code;
    report.message = message != nullptr ? message : error_string(code);
    return code;
}

bool range_covers_page(const DmaRange& range, std::uint64_t page_base) {
    if (range.size == 0) {
        return false;
    }
    if (range.base > page_base) {
        return false;
    }
    std::uint64_t range_end = range.base + range.size; // policy validated
    return range_end >= page_base + kPageSize;
}

} // namespace

const char* error_string(Error error) {
    switch (error) {
    case Error::kOk:
        return "ok";
    case Error::kNullSqe:
        return "null SQE pointer";
    case Error::kReservedPsdt:
        return "reserved PSDT=0b11";
    case Error::kFusedReserved:
        return "reserved FUSE=0b11";
    case Error::kOpcodeBlockedAdmin:
        return "privileged admin/dangerous opcode injected into I/O queue";
    case Error::kVendorOpcodeDenied:
        return "vendor-specific opcode not present in tenant whitelist";
    case Error::kOpcodeNotWhitelisted:
        return "opcode not allowed by tenant I/O policy";
    case Error::kNsidInvalid:
        return "NSID 0 or broadcast 0xFFFFFFFF is not valid for I/O";
    case Error::kNsidNotAuthorized:
        return "NSID not authorized for this tenant (cross-tenant access)";
    case Error::kPolicyInvalid:
        return "invalid tenant policy configuration";
    case Error::kLbaOverflow:
        return "SLBA + block count overflows 64-bit LBA space";
    case Error::kLbaRangeDenied:
        return "LBA interval outside tenant approved partition";
    case Error::kTransferLengthOverflow:
        return "(NLB+1)*block_size overflows 64-bit";
    case Error::kPrpAddressUnaligned:
        return "PRP list/chain pointer is not 4KiB aligned";
    case Error::kPrpListCycle:
        return "PRP list chain contains a cycle";
    case Error::kPrpListTooDeep:
        return "PRP list chain exceeds configured page depth";
    case Error::kPrpPageNotAuthorized:
        return "PRP page not registered in tenant GPA/DMA whitelist";
    case Error::kPrpListTruncated:
        return "PRP list chain ends before all data pages are described";
    case Error::kDmaMemoryFault:
        return "failed to read PRP/SGL memory through DmaMemory";
    case Error::kSglDescriptorTruncated:
        return "SGL segment length is zero or not a multiple of 16";
    case Error::kSglBadType:
        return "reserved/unsupported SGL descriptor type";
    case Error::kSglPsdtTypeMismatch:
        return "PSDT encoding does not match inline SGL1 descriptor type";
    case Error::kSglCycle:
        return "SGL segment chain contains a cycle";
    case Error::kSglTooDeep:
        return "SGL chain depth or descriptor count exceeds policy limit";
    case Error::kSglLengthMismatch:
        return "sum of SGL payload lengths does not match (NLB+1)*block_size";
    case Error::kSglAddressUnauthorized:
        return "SGL descriptor references memory outside tenant DMA whitelist";
    case Error::kSglAddressOverflow:
        return "SGL address + length overflows 64-bit";
    }
    return "unknown error";
}

ParsedSqe parse_sqe(const std::uint8_t* sqe) {
    ParsedSqe parsed;
    parsed.opcode = le_u8(sqe + 0);
    parsed.fuse = static_cast<std::uint8_t>(sqe[1] & 0x03u);
    parsed.psdt = static_cast<std::uint8_t>((sqe[1] >> 6) & 0x03u);
    parsed.command_id = le_u16(sqe + 2);
    parsed.nsid = le_u32(sqe + 4);
    parsed.mptr = le_u64(sqe + 16);
    parsed.prp1 = le_u64(sqe + 24);
    parsed.prp2 = le_u64(sqe + 32);
    parsed.cdw10 = le_u32(sqe + 40);
    parsed.cdw11 = le_u32(sqe + 44);
    parsed.cdw12 = le_u32(sqe + 48);
    parsed.cdw13 = le_u32(sqe + 52);
    parsed.cdw14 = le_u32(sqe + 56);
    parsed.cdw15 = le_u32(sqe + 60);
    return parsed;
}

SglDescriptor parse_sgl_descriptor(const std::uint8_t* bytes) {
    SglDescriptor descriptor;
    descriptor.address = le_u64(bytes + 0);
    descriptor.length = le_u32(bytes + 8);
    const std::uint8_t identifier = bytes[15];
    descriptor.type = static_cast<std::uint8_t>((identifier >> 4) & 0x0Fu);
    descriptor.subtype = static_cast<std::uint8_t>(identifier & 0x0Fu);
    return descriptor;
}

const NamespacePolicy* PolicyView::find_namespace(std::uint32_t nsid) const {
    for (const NamespacePolicy& ns : policy_.namespaces) {
        if (ns.nsid == nsid) {
            return &ns;
        }
    }
    return nullptr;
}

bool PolicyView::is_page_authorized(std::uint64_t page_base) const {
    for (std::uint64_t registered : policy_.dma_pages) {
        if (registered == page_base) {
            return true;
        }
    }
    for (const DmaRange& range : policy_.dma_ranges) {
        if (range_covers_page(range, page_base)) {
            return true;
        }
    }
    return false;
}

bool PolicyView::is_range_authorized(std::uint64_t address,
                                     std::uint64_t length) const {
    if (length == 0) {
        return true;
    }
    std::uint64_t end = 0;
    if (add_u64_overflow(address, length, &end)) {
        return false;
    }

    // Fast path: the whole interval lies inside one registered region.
    for (const DmaRange& range : policy_.dma_ranges) {
        if (range.size == 0) {
            continue;
        }
        std::uint64_t range_end = range.base + range.size; // validated
        if (range.base <= address && end <= range_end) {
            return true;
        }
    }

    // Slow path: every 4KiB page touched by the interval must be a
    // registered page or fully covered by a registered region.
    const std::uint64_t mask = static_cast<std::uint64_t>(kPageSize - 1);
    std::uint64_t first_page = address & ~mask;
    std::uint64_t last_page = (end - 1) & ~mask;
    for (std::uint64_t page = first_page;; page += kPageSize) {
        if (!is_page_authorized(page)) {
            return false;
        }
        if (page == last_page) {
            break;
        }
    }
    return true;
}

Error PolicyView::classify_opcode(std::uint8_t opcode) const {
    // Privileged admin/dangerous opcodes have no legitimate meaning on a
    // tenant I/O queue and are blocked unconditionally, even if a policy
    // mistakenly lists them.
    switch (static_cast<Opcode>(opcode)) {
    case Opcode::kFirmwareCommit:
    case Opcode::kDeviceSelfTest:
    case Opcode::kFormatNvm:
    case Opcode::kSecuritySend:
    case Opcode::kSecurityReceive:
    case Opcode::kSanitize:
        return Error::kOpcodeBlockedAdmin;
    default:
        break;
    }

    if (opcode >= static_cast<std::uint8_t>(Opcode::kVendorSpecificBase)) {
        const auto& allowed = policy_.allowed_opcodes;
        if (std::find(allowed.begin(), allowed.end(), opcode) != allowed.end()) {
            return Error::kOk;
        }
        return Error::kVendorOpcodeDenied;
    }

    if (!policy_.allowed_opcodes.empty()) {
        const auto& allowed = policy_.allowed_opcodes;
        return std::find(allowed.begin(), allowed.end(), opcode) != allowed.end()
                   ? Error::kOk
                   : Error::kOpcodeNotWhitelisted;
    }

    static const std::uint8_t kDefaultSafeIoOpcodes[] = {
        static_cast<std::uint8_t>(Opcode::kFlush),
        static_cast<std::uint8_t>(Opcode::kWrite),
        static_cast<std::uint8_t>(Opcode::kRead),
        static_cast<std::uint8_t>(Opcode::kCompare),
        static_cast<std::uint8_t>(Opcode::kWriteZeroes),
    };
    return std::find(std::begin(kDefaultSafeIoOpcodes),
                     std::end(kDefaultSafeIoOpcodes), opcode) !=
                   std::end(kDefaultSafeIoOpcodes)
               ? Error::kOk
               : Error::kOpcodeNotWhitelisted;
}

Error PolicyView::validate() const {
    const TenantPolicy& policy = policy_;
    if (policy.max_prp_list_pages == 0 || policy.max_sgl_chain_depth == 0 ||
        policy.max_sgl_descriptors == 0) {
        return Error::kPolicyInvalid;
    }
    for (const NamespacePolicy& ns : policy.namespaces) {
        if (ns.nsid == 0 || ns.block_size == 0) {
            return Error::kPolicyInvalid;
        }
        for (const LbaRange& range : ns.lba_ranges) {
            if (!range.valid()) {
                return Error::kPolicyInvalid;
            }
        }
    }
    for (const DmaRange& range : policy.dma_ranges) {
        if (range.size == 0 ||
            range.size > (kU64Max - range.base)) {
            return Error::kPolicyInvalid;
        }
    }
    return Error::kOk;
}

Error check_lba_containment(const NamespacePolicy& ns,
                           std::uint64_t slba,
                           std::uint32_t block_count,
                           std::uint64_t* begin,
                           std::uint64_t* end_exclusive) {
    if (block_count == 0) {
        return Error::kPolicyInvalid;
    }
    std::uint64_t end = 0;
    // The overflow check MUST precede any upper-bound comparison so that
    // SLBA = UINT64_MAX wrapping to a small end cannot bypass the check.
    if (add_u64_overflow(slba, static_cast<std::uint64_t>(block_count), &end)) {
        return Error::kLbaOverflow;
    }
    if (begin != nullptr) {
        *begin = slba;
    }
    if (end_exclusive != nullptr) {
        *end_exclusive = end;
    }
    for (const LbaRange& range : ns.lba_ranges) {
        if (!range.valid()) {
            return Error::kPolicyInvalid;
        }
        if (slba >= range.start_lba && end <= range.end_lba_exclusive) {
            return Error::kOk;
        }
    }
    return Error::kLbaRangeDenied;
}

Error verify_prp_data(const ParsedSqe& sqe,
                      std::uint64_t transfer_bytes,
                      const PolicyView& view,
                      const DmaMemory& memory,
                      VerificationReport& report) {
    const TenantPolicy& policy = view.policy();
    const std::uint64_t offset_mask = static_cast<std::uint64_t>(kPageSize - 1);
    const std::uint64_t page_base_mask = ~offset_mask;

    const std::uint64_t prp1 = sqe.prp1;
    const std::uint64_t prp1_offset = prp1 & offset_mask;
    const std::uint64_t first_page_base = prp1 & page_base_mask;

    if (!view.is_page_authorized(first_page_base)) {
        return fail_report(report, Error::kPrpPageNotAuthorized,
                           "PRP1 physical page is not in tenant DMA whitelist");
    }

    // PRP1 may carry an in-page offset: the first page contributes the
    // bytes from that offset to the end of the 4KiB page.
    const std::uint64_t first_page_capacity =
        static_cast<std::uint64_t>(kPageSize) - prp1_offset;
    const std::uint64_t first_len =
        transfer_bytes < first_page_capacity ? transfer_bytes : first_page_capacity;
    const std::uint64_t remaining = transfer_bytes - first_len;
    report.prp_list_pages_walked = 0;

    if (remaining == 0) {
        report.error = Error::kOk;
        report.message = "ok";
        return Error::kOk;
    }

    // The remainder fits in one page: PRP2 is a direct, page-aligned data
    // page address.
    if (remaining <= static_cast<std::uint64_t>(kPageSize)) {
        const std::uint64_t prp2 = sqe.prp2;
        if ((prp2 & offset_mask) != 0) {
            return fail_report(report, Error::kPrpAddressUnaligned,
                               "direct PRP2 entry is not 4KiB aligned");
        }
        if (!view.is_page_authorized(prp2)) {
            return fail_report(report, Error::kPrpPageNotAuthorized,
                               "PRP2 physical page is not in tenant DMA whitelist");
        }
        report.error = Error::kOk;
        report.message = "ok";
        return Error::kOk;
    }

    // More than one additional page: PRP2 addresses a chained PRP list.
    // Contract: each 4KiB list page holds 511 data PRP entries in slots
    // 0..510; slot 511 is the 4KiB-aligned GPA of the next list page
    // (0 terminates the chain). The walker consumes exactly
    // ceil(remaining / 4KiB) data pages.
    std::uint64_t list_page = sqe.prp2;
    if ((list_page & offset_mask) != 0) {
        return fail_report(report, Error::kPrpAddressUnaligned,
                           "PRP list pointer PRP2 is not 4KiB aligned");
    }

    const std::uint64_t needed_data_pages =
        (remaining + static_cast<std::uint64_t>(kPageSize) - 1) /
        static_cast<std::uint64_t>(kPageSize);

    std::vector<std::uint64_t> visited_pages;
    std::vector<std::uint8_t> page_buffer(kPageSize, 0);
    std::uint64_t consumed_data_pages = 0;
    std::uint32_t chain_pages = 0;

    while (consumed_data_pages < needed_data_pages) {
        if (chain_pages >= policy.max_prp_list_pages) {
            return fail_report(report, Error::kPrpListTooDeep,
                               "PRP list chain exceeds max_prp_list_pages");
        }
        if (std::find(visited_pages.begin(), visited_pages.end(), list_page) !=
            visited_pages.end()) {
            return fail_report(report, Error::kPrpListCycle,
                               "PRP list chain revisits a list page");
        }
        visited_pages.push_back(list_page);

        if (!view.is_page_authorized(list_page)) {
            return fail_report(report, Error::kPrpPageNotAuthorized,
                               "PRP list page is not in tenant DMA whitelist");
        }
        if (!memory.read(list_page, page_buffer.data(), kPageSize)) {
            return fail_report(report, Error::kDmaMemoryFault,
                               "unable to read PRP list page from DMA memory");
        }

        ++chain_pages;
        report.prp_list_pages_walked = chain_pages;

        const std::uint32_t data_slots = kPrpEntriesPerPage - 1U;
        for (std::uint32_t slot = 0;
             slot < data_slots && consumed_data_pages < needed_data_pages;
             ++slot) {
            const std::size_t offset =
                static_cast<std::size_t>(slot) * kPrpEntrySize;
            const std::uint64_t entry = le_u64(page_buffer.data() + offset);
            if ((entry & offset_mask) != 0) {
                return fail_report(report, Error::kPrpAddressUnaligned,
                                   "PRP data entry is not 4KiB aligned");
            }
            if (!view.is_page_authorized(entry)) {
                return fail_report(report, Error::kPrpPageNotAuthorized,
                                   "PRP data page is not in tenant DMA whitelist");
            }
            ++consumed_data_pages;
        }

        if (consumed_data_pages >= needed_data_pages) {
            break;
        }

        const std::size_t chain_slot_offset =
            static_cast<std::size_t>(kPrpEntriesPerPage - 1U) * kPrpEntrySize;
        const std::uint64_t next_list_page =
            le_u64(page_buffer.data() + chain_slot_offset);
        if (next_list_page == 0) {
            return fail_report(report, Error::kPrpListTruncated,
                               "PRP list chain ended before all data pages");
        }
        if ((next_list_page & offset_mask) != 0) {
            return fail_report(report, Error::kPrpAddressUnaligned,
                               "PRP list next-page pointer is not 4KiB aligned");
        }
        list_page = next_list_page;
    }

    report.error = Error::kOk;
    report.message = "ok";
    return Error::kOk;
}

Error verify_sgl_data(const SglDescriptor& first,
                      Psdt psdt,
                      std::uint64_t transfer_bytes,
                      const PolicyView& view,
                      const DmaMemory& memory,
                      VerificationReport& report) {
    const TenantPolicy& policy = view.policy();

    const bool first_is_leaf =
        first.type == static_cast<std::uint8_t>(SglType::kDataBlock) ||
        first.type == static_cast<std::uint8_t>(SglType::kBitBucket);
    const bool first_is_link =
        first.type == static_cast<std::uint8_t>(SglType::kSegment) ||
        first.type == static_cast<std::uint8_t>(SglType::kLastSegment);

    if (psdt == Psdt::kSglDataBlock) {
        if (!first_is_leaf) {
            return fail_report(report, Error::kSglPsdtTypeMismatch,
                               "PSDT=01 expects inline Data/Bit Bucket SGL1");
        }
    } else if (psdt == Psdt::kSglSegment) {
        if (!first_is_link) {
            return fail_report(report, Error::kSglPsdtTypeMismatch,
                               "PSDT=10 expects inline Segment/Last Segment SGL1");
        }
    } else {
        return fail_report(report, Error::kReservedPsdt,
                           "PSDT must be 01 or 10 for SGL verification");
    }

    // Explicit stack of descriptor arrays to walk. The inline SGL1 is the
    // first singleton array; every Segment/Last Segment descriptor pushes
    // the array it references in guest physical memory.
    std::vector<std::vector<SglDescriptor>> pending_lists;
    pending_lists.push_back(std::vector<SglDescriptor>{first});

    std::vector<std::uint64_t> visited_segments;
    std::uint64_t accounted_bytes = 0;
    std::uint32_t descriptors_walked = 0;
    std::uint32_t chain_depth = 0;

    while (!pending_lists.empty()) {
        std::vector<SglDescriptor> current = std::move(pending_lists.back());
        pending_lists.pop_back();

        for (const SglDescriptor& descriptor : current) {
            if (descriptors_walked >= policy.max_sgl_descriptors) {
                return fail_report(report, Error::kSglTooDeep,
                                   "SGL descriptor count exceeds policy limit");
            }
            ++descriptors_walked;
            report.sgl_descriptors_walked = descriptors_walked;

            switch (static_cast<SglType>(descriptor.type)) {
            case SglType::kDataBlock: {
                std::uint64_t range_end = 0;
                if (add_u64_overflow(descriptor.address,
                                     static_cast<std::uint64_t>(descriptor.length),
                                     &range_end)) {
                    return fail_report(report, Error::kSglAddressOverflow,
                                       "SGL data block address + length wraps");
                }
                if (!view.is_range_authorized(descriptor.address,
                                              static_cast<std::uint64_t>(
                                                  descriptor.length))) {
                    return fail_report(report, Error::kSglAddressUnauthorized,
                                        "SGL data block targets unauthorized "
                                        "guest/host physical memory");
                }
                if (add_u64_overflow(accounted_bytes,
                                     static_cast<std::uint64_t>(descriptor.length),
                                     &accounted_bytes)) {
                    return fail_report(report, Error::kSglLengthMismatch,
                                       "SGL payload length accounting overflow");
                }
                break;
            }
            case SglType::kBitBucket:
                // Bit buckets consume transfer bytes (discarded/zeroed data)
                // but reference no host data buffer.
                if (add_u64_overflow(accounted_bytes,
                                     static_cast<std::uint64_t>(descriptor.length),
                                     &accounted_bytes)) {
                    return fail_report(report, Error::kSglLengthMismatch,
                                       "SGL payload length accounting overflow");
                }
                break;
            case SglType::kSegment:
            case SglType::kLastSegment: {
                ++chain_depth;
                report.sgl_chain_depth = chain_depth;
                if (chain_depth > policy.max_sgl_chain_depth) {
                    return fail_report(report, Error::kSglTooDeep,
                                       "SGL segment chain depth exceeds policy limit");
                }
                if (descriptor.length == 0 ||
                    (descriptor.length % static_cast<std::uint32_t>(kSglDescSize)) != 0) {
                    return fail_report(report, Error::kSglDescriptorTruncated,
                                       "SGL segment length must be a positive "
                                       "multiple of 16");
                }
                const std::uint32_t descriptor_count =
                    descriptor.length / static_cast<std::uint32_t>(kSglDescSize);
                const std::uint64_t projected =
                    static_cast<std::uint64_t>(descriptors_walked) +
                    static_cast<std::uint64_t>(descriptor_count);
                if (projected > static_cast<std::uint64_t>(policy.max_sgl_descriptors)) {
                    return fail_report(report, Error::kSglTooDeep,
                                       "SGL descriptor count exceeds policy limit");
                }
                std::uint64_t segment_end = 0;
                if (add_u64_overflow(descriptor.address,
                                    static_cast<std::uint64_t>(descriptor.length),
                                    &segment_end)) {
                    return fail_report(report, Error::kSglAddressOverflow,
                                       "SGL segment address + length wraps");
                }
                if (std::find(visited_segments.begin(), visited_segments.end(),
                              descriptor.address) != visited_segments.end()) {
                    return fail_report(report, Error::kSglCycle,
                                       "SGL segment chain revisits a segment");
                }
                visited_segments.push_back(descriptor.address);

                // The descriptor array itself lives in DMA memory and must
                // belong to the tenant whitelist (blocks host-page escape
                // through the SGL segment pointer).
                if (!view.is_range_authorized(
                        descriptor.address,
                        static_cast<std::uint64_t>(descriptor.length))) {
                    return fail_report(report, Error::kSglAddressUnauthorized,
                                       "SGL segment descriptor array is outside "
                                       "tenant DMA whitelist");
                }

                std::vector<std::uint8_t> segment_buffer(
                    static_cast<std::size_t>(descriptor.length));
                if (!memory.read(descriptor.address, segment_buffer.data(),
                                 static_cast<std::size_t>(descriptor.length))) {
                    return fail_report(report, Error::kDmaMemoryFault,
                                       "unable to read SGL segment descriptors");
                }

                std::vector<SglDescriptor> group;
                group.reserve(static_cast<std::size_t>(descriptor_count));
                for (std::uint32_t index = 0; index < descriptor_count; ++index) {
                    const std::size_t offset =
                        static_cast<std::size_t>(index) * kSglDescSize;
                    group.push_back(
                        parse_sgl_descriptor(segment_buffer.data() + offset));
                }
                pending_lists.push_back(std::move(group));
                break;
            }
            default:
                return fail_report(report, Error::kSglBadType,
                                   "reserved/unsupported SGL descriptor type");
            }
        }
    }

    if (accounted_bytes != transfer_bytes) {
        return fail_report(report, Error::kSglLengthMismatch,
                           "SGL total payload length does not match "
                           "(NLB+1)*block_size");
    }

    report.error = Error::kOk;
    report.message = "ok";
    return Error::kOk;
}

VerificationReport verify_io_sqe(const std::uint8_t* sqe,
                                 const TenantPolicy& policy,
                                 const DmaMemory& memory) {
    VerificationReport report;
    auto fail = [&](Error code, const char* message) -> VerificationReport {
        fail_report(report, code, message);
        return report;
    };

    if (sqe == nullptr) {
        return fail(Error::kNullSqe, "sqe pointer is null");
    }

    PolicyView view(policy);
    const Error policy_error = view.validate();
    if (policy_error != Error::kOk) {
        return fail(policy_error, "tenant policy failed validation");
    }

    ParsedSqe parsed = parse_sqe(sqe);
    report.sqe = parsed;

    if (parsed.psdt == static_cast<std::uint8_t>(Psdt::kReserved)) {
        return fail(Error::kReservedPsdt, "PSDT=0b11 is reserved");
    }
    if (parsed.fuse == 0b11U) {
        return fail(Error::kFusedReserved, "FUSE=0b11 is reserved");
    }

    const Error opcode_error = view.classify_opcode(parsed.opcode);
    if (opcode_error != Error::kOk) {
        return fail(opcode_error, error_string(opcode_error));
    }

    if (parsed.nsid == 0U || parsed.nsid == std::numeric_limits<std::uint32_t>::max()) {
        return fail(Error::kNsidInvalid,
                    "NSID is reserved/invalid for an I/O command");
    }
    const NamespacePolicy* ns = view.find_namespace(parsed.nsid);
    if (ns == nullptr) {
        return fail(Error::kNsidNotAuthorized, "NSID is not assigned to this tenant");
    }

    const bool is_lba_command =
        parsed.opcode == static_cast<std::uint8_t>(Opcode::kWrite) ||
        parsed.opcode == static_cast<std::uint8_t>(Opcode::kRead) ||
        parsed.opcode == static_cast<std::uint8_t>(Opcode::kCompare) ||
        parsed.opcode == static_cast<std::uint8_t>(Opcode::kWriteZeroes);

    if (!is_lba_command) {
        // Allowed non-LBA I/O opcode (e.g. Flush) or explicitly
        // whitelisted tenant opcode: authorization checks above suffice.
        report.error = Error::kOk;
        report.message = "ok";
        return report;
    }

    const Error lba_error = check_lba_containment(
        *ns, parsed.slba(), parsed.block_count(),
        &report.lba_begin, &report.lba_end_exclusive);
    if (lba_error != Error::kOk) {
        return fail(lba_error, error_string(lba_error));
    }

    std::uint64_t transfer_bytes = 0;
    if (mul_u64_overflow(static_cast<std::uint64_t>(parsed.block_count()),
                         static_cast<std::uint64_t>(ns->block_size),
                         &transfer_bytes)) {
        return fail(Error::kTransferLengthOverflow,
                    "block_count * block_size overflows u64");
    }
    report.transfer_bytes = transfer_bytes;

    if (parsed.psdt == static_cast<std::uint8_t>(Psdt::kPrp)) {
        const Error prp_error =
            verify_prp_data(parsed, transfer_bytes, view, memory, report);
        if (prp_error != Error::kOk) {
            return report;
        }
    } else {
        const SglDescriptor first_sgl = parse_sgl_descriptor(sqe + 24);
        const Psdt psdt_mode = static_cast<Psdt>(parsed.psdt);
        const Error sgl_error =
            verify_sgl_data(first_sgl, psdt_mode, transfer_bytes, view, memory,
                            report);
        if (sgl_error != Error::kOk) {
            return report;
        }
    }

    report.error = Error::kOk;
    report.message = "ok";
    return report;
}

VerificationReport verify_io_sqe(const std::array<std::uint8_t, kSqeSize>& sqe,
                                 const TenantPolicy& policy,
                                 const DmaMemory& memory) {
    return verify_io_sqe(sqe.data(), policy, memory);
}

} // namespace nvme_guard
