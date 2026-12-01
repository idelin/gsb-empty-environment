// SPDX-License-Identifier: MIT
//
// nvme_guard: zero-dependency C++17 verification component for a tenant
// NVMe I/O submission queue gate inside a cloud storage virtualization
// data plane (SPDK/vDPA style backend).
//
// It parses a raw 64-byte NVMe Submission Queue Entry (SQE), walks the
// PRP list or the 16-byte SGL descriptor chain referenced by DPTR, and
// enforces:
//   * opcode / queue-context policy (no admin command smuggling),
//   * per-tenant, per-namespace LBA partition containment with u64
//     overflow protection (NLB is 0-based),
//   * exact PRP / SGL transfer-length accounting and DMA page
//     authorization against the tenant GPA/DMA whitelist,
//   * PRP-list / SGL segment chain alignment, cycle and depth limits.
//
// The component only depends on the C++17 standard library and never
// performs I/O itself: descriptor/list memory is read through the
// DmaMemory abstraction so the same code runs against a real vDPA/SPDK
// memory map or a host-side unit-test fake.

#ifndef NVME_GUARD_NVME_GUARD_HPP
#define NVME_GUARD_NVME_GUARD_HPP

#include <cstddef>
#include <cstdint>
#include <array>
#include <string>
#include <vector>

namespace nvme_guard {

// ---------------------------------------------------------------------------
// Wire constants (NVMe NVM Express, little-endian SQE layout)
//
//   bytes  0      CDW0 byte 0 : OPC (opcode)
//   bytes  1      CDW0 byte 1 : FUSE[1:0], reserved[5:2], PSDT[7:6]
//   bytes  2..3   CDW0 bits 31:16 : CID (command id)
//   bytes  4..7   NSID
//   bytes  8..15  reserved (CDW2/CDW3)
//   bytes 16..23  MPTR (metadata pointer; out of scope for this component)
//   bytes 24..31  DPTR qword 0 : PRP1 (PSDT=00) / SGL1.address (PSDT=01/10)
//   bytes 32..39  DPTR qword 1 : PRP2 / PRP-list pointer (PSDT=00) or
//                                SGL1.length(32..35) + reserved(36..38) +
//                                SGL identifier byte (39: type[7:4],
//                                subtype[3:0])
//   bytes 40..43  CDW10 : SLBA[31:0]
//   bytes 44..47  CDW11 : SLBA[63:32]
//   bytes 48..51  CDW12 : NLB[15:0] (0-based number of blocks minus one)
//   bytes 52..63  CDW13..CDW15
// ---------------------------------------------------------------------------
constexpr std::size_t kSqeSize = 64;
constexpr std::size_t kSglDescSize = 16;
constexpr std::size_t kPrpEntrySize = 8;
constexpr std::uint32_t kPageSize = 4096;
constexpr std::uint32_t kPrpEntriesPerPage = kPageSize / kPrpEntrySize; // 512

// NVMe opcode values relevant to the I/O queue gate.
enum class Opcode : std::uint8_t {
    kFlush = 0x00,
    kWrite = 0x01,
    kRead = 0x02,
    kWriteUncorrectable = 0x04,
    kCompare = 0x05,
    kWriteZeroes = 0x08,
    kDatasetManagement = 0x09,
    kReservationRegister = 0x0D,
    kReservationReport = 0x0E,
    kReservationAcquire = 0x11,
    kReservationRelease = 0x15,
    // Admin-only / privileged opcodes that must never be accepted on a
    // tenant I/O submission queue.
    kFirmwareCommit = 0x10,
    kDeviceSelfTest = 0x14,
    kFormatNvm = 0x80,
    kSecuritySend = 0x81,
    kSecurityReceive = 0x82,
    kSanitize = 0x84,
    // Vendor specific opcodes occupy 0xC0..0xFF and require an explicit
    // tenant policy allow entry.
    kVendorSpecificBase = 0xC0,
};

// PSDT (CDW0[15:14]) encoding.
enum class Psdt : std::uint8_t {
    kPrp = 0b00,
    kSglDataBlock = 0b01, // SGL1 is a Data Block / Bit Bucket descriptor
    kSglSegment = 0b10,  // SGL1 is a Segment / Last Segment descriptor
    kReserved = 0b11,
};

// SGL descriptor type (identifier byte high nibble).
enum class SglType : std::uint8_t {
    kDataBlock = 0x0,
    kBitBucket = 0x1,
    kSegment = 0x2,
    kLastSegment = 0x3,
    kKeyedDataBlock = 0x4,
    kTransportDataBlock = 0x5,
    kVendorSpecific = 0xF,
};

// Verification result codes. `kOk` means the SQE is safe to forward.
enum class Error : int {
    kOk = 0,
    kNullSqe,
    kReservedPsdt,
    kFusedReserved,
    kOpcodeBlockedAdmin,
    kVendorOpcodeDenied,
    kOpcodeNotWhitelisted,
    kNsidInvalid,
    kNsidNotAuthorized,
    kPolicyInvalid,
    kLbaOverflow,
    kLbaRangeDenied,
    kTransferLengthOverflow,
    kPrpAddressUnaligned,
    kPrpListCycle,
    kPrpListTooDeep,
    kPrpPageNotAuthorized,
    kPrpListTruncated,
    kDmaMemoryFault,
    kSglDescriptorTruncated,
    kSglBadType,
    kSglPsdtTypeMismatch,
    kSglCycle,
    kSglTooDeep,
    kSglLengthMismatch,
    kSglAddressUnauthorized,
    kSglAddressOverflow,
};

// Human-readable, stable description of an error code (never throws).
const char* error_string(Error error);

// ---------------------------------------------------------------------------
// Policy model
// ---------------------------------------------------------------------------

// Half-open LBA interval [start_lba, end_lba_exclusive) granted to a tenant
// inside one namespace. LBA units are the namespace logical block size.
struct LbaRange {
    std::uint64_t start_lba = 0;
    std::uint64_t end_lba_exclusive = 0;

    bool valid() const noexcept { return end_lba_exclusive > start_lba; }
};

// Policy for one authorized namespace of one tenant.
struct NamespacePolicy {
    std::uint32_t nsid = 0;
    // Logical block size in bytes (NVMe LBAF LBADS encoded as 2^LBADS;
    // 512 and 4096 are the common values). Must be non-zero.
    std::uint32_t block_size = 512;
    // Approved partition intervals; every access must be fully contained
    // in at least one of these ranges.
    std::vector<LbaRange> lba_ranges;
};

// Contiguous guest-physical-address whitelist interval [base, base+size).
struct DmaRange {
    std::uint64_t base = 0;
    std::uint64_t size = 0;
};

// Per-tenant verification policy. The gate is default-deny: an opcode not
// listed in `allowed_opcodes` (and not one of the built-in safe I/O
// opcodes when the list is empty) is rejected, and every DMA page touched
// by PRP/SGL descriptors must be backed by `dma_pages` or `dma_ranges`.
struct TenantPolicy {
    std::uint32_t tenant_id = 0;

    std::vector<NamespacePolicy> namespaces;

    // Registered 4KiB GPA page bases owned by the tenant.
    std::vector<std::uint64_t> dma_pages;
    // Registered contiguous GPA regions owned by the tenant.
    std::vector<DmaRange> dma_ranges;

    // Explicit I/O opcode allow-list. Empty => built-in safe set
    // {Flush(0x00), Write(0x01), Read(0x02), Compare(0x05),
    // WriteZeroes(0x08)}. Vendor opcodes (0xC0..0xFF) must be listed
    // explicitly here to be accepted.
    std::vector<std::uint8_t> allowed_opcodes;

    // PRP list chain limits (each chain node is one 4KiB list page).
    std::uint32_t max_prp_list_pages = 16;
    // SGL segment-link depth limit.
    std::uint32_t max_sgl_chain_depth = 64;
    // Total number of 16-byte SGL descriptors walked per command.
    std::uint32_t max_sgl_descriptors = 4096;
};

// Read-only view over a TenantPolicy with lookup/authorization helpers.
// Constructed per verification call; it does not own the policy.
class PolicyView {
public:
    explicit PolicyView(const TenantPolicy& policy) noexcept : policy_(policy) {}

    const TenantPolicy& policy() const noexcept { return policy_; }

    // Returns nullptr when nsid is not authorized for this tenant.
    const NamespacePolicy* find_namespace(std::uint32_t nsid) const;

    // True when the 4KiB page frame starting at `page_base` is fully
    // covered by the tenant GPA/DMA whitelist. `page_base` must be
    // 4KiB aligned.
    bool is_page_authorized(std::uint64_t page_base) const;

    // True when the whole byte interval [address, address+length) is backed
    // by the tenant whitelist (checked for overflow).
    bool is_range_authorized(std::uint64_t address, std::uint64_t length) const;

    // Opcode decision for an I/O queue context. Returns kOk when allowed,
    // otherwise the precise rejection code.
    Error classify_opcode(std::uint8_t opcode) const;

    // Validates policy invariants (block size, limits, ranges).
    Error validate() const;

private:
    const TenantPolicy& policy_;
};

// ---------------------------------------------------------------------------
// DMA memory abstraction
// ---------------------------------------------------------------------------

// Abstraction over the guest physical memory visible to the controller
// model. Implementations must serve PRP list pages and SGL descriptor
// segments. `read` copies exactly `size` bytes from GPA `gpa` and returns
// false when the interval is not backed / faults.
class DmaMemory {
public:
    virtual ~DmaMemory() = default;

    virtual bool read(std::uint64_t gpa, void* destination,
                      std::size_t size) const = 0;
};

// ---------------------------------------------------------------------------
// Parsed SQE / SGL representation
// ---------------------------------------------------------------------------

struct ParsedSqe {
    std::uint8_t opcode = 0;
    std::uint8_t fuse = 0;   // FUSE[1:0]
    std::uint8_t psdt = 0;   // PSDT[1:0]
    std::uint16_t command_id = 0;
    std::uint32_t nsid = 0;
    std::uint64_t mptr = 0;  // bytes 16..23
    std::uint64_t prp1 = 0;  // bytes 24..31
    std::uint64_t prp2 = 0;  // bytes 32..39
    std::uint32_t cdw10 = 0;
    std::uint32_t cdw11 = 0;
    std::uint32_t cdw12 = 0;
    std::uint32_t cdw13 = 0;
    std::uint32_t cdw14 = 0;
    std::uint32_t cdw15 = 0;

    // Derived NVM fields.
    std::uint64_t slba() const noexcept {
        return (static_cast<std::uint64_t>(cdw11) << 32) | cdw10;
    }
    // NLB is 0-based: number of logical blocks = nlb + 1.
    std::uint32_t block_count() const noexcept {
        return static_cast<std::uint32_t>(cdw12 & 0xFFFFu) + 1U;
    }
    std::uint16_t nlb_raw() const noexcept {
        return static_cast<std::uint16_t>(cdw12 & 0xFFFFu);
    }
};

struct SglDescriptor {
    std::uint64_t address = 0;
    std::uint32_t length = 0;
    std::uint8_t type = 0;    // high nibble of identifier byte
    std::uint8_t subtype = 0; // low nibble of identifier byte
};

// Parse a 64-byte SQE. The caller guarantees `sqe` points at least 64
// readable bytes; this never throws and never accesses memory beyond it.
ParsedSqe parse_sqe(const std::uint8_t* sqe);

// Parse one 16-byte SGL descriptor. `bytes` must point at 16 readable
// bytes in little-endian wire format.
SglDescriptor parse_sgl_descriptor(const std::uint8_t* bytes);

// ---------------------------------------------------------------------------
// Verification report
// ---------------------------------------------------------------------------

struct VerificationReport {
    Error error = Error::kNullSqe;
    std::string message;
    ParsedSqe sqe;

    // Computed LBA interval [lba_begin, lba_end_exclusive).
    std::uint64_t lba_begin = 0;
    std::uint64_t lba_end_exclusive = 0;
    // Exact transfer length in bytes = block_count * block_size.
    std::uint64_t transfer_bytes = 0;

    // Walk statistics useful for telemetry / tests.
    std::uint32_t prp_list_pages_walked = 0;
    std::uint32_t sgl_descriptors_walked = 0;
    std::uint32_t sgl_chain_depth = 0;

    bool ok() const noexcept { return error == Error::kOk; }
};

// ---------------------------------------------------------------------------
// Main entry point
// ---------------------------------------------------------------------------

// Verify one tenant I/O Submission Queue Entry before it is forwarded to
// the physical NVMe device or NVMe-oF target.
//
// `sqe`  : raw 64-byte SQE (little-endian wire encoding).
// `policy`: tenant authorization / DMA whitelist / limits.
// `memory`: access to PRP list pages and SGL descriptor segments.
//
// Returns a report whose `error` is kOk only when every check passes.
// This function is allocation-light (small heap buffers only for SGL
// segments) and exception-safe against malformed wire data.
VerificationReport verify_io_sqe(const std::uint8_t* sqe,
                                 const TenantPolicy& policy,
                                 const DmaMemory& memory);

// Convenience overload for a fixed byte array.
VerificationReport verify_io_sqe(const std::array<std::uint8_t, kSqeSize>& sqe,
                                 const TenantPolicy& policy,
                                 const DmaMemory& memory);

// ---------------------------------------------------------------------------
// Granular helpers (also usable directly by embedders / unit tests)
// ---------------------------------------------------------------------------

// Check the [slba, slba + block_count) interval against `ns` with u64
// overflow protection. On success fills begin/end_exclusive.
Error check_lba_containment(const NamespacePolicy& ns,
                            std::uint64_t slba,
                            std::uint32_t block_count,
                            std::uint64_t* begin,
                            std::uint64_t* end_exclusive);

// Verify the PRP data pointer pair for a transfer of `transfer_bytes`.
Error verify_prp_data(const ParsedSqe& sqe,
                      std::uint64_t transfer_bytes,
                      const PolicyView& policy_view,
                      const DmaMemory& memory,
                      VerificationReport& report);

// Verify the inline SGL1 descriptor (SQE bytes 24..39) and every segment
// it references for a transfer of `transfer_bytes`.
Error verify_sgl_data(const SglDescriptor& first,
                     Psdt psdt,
                     std::uint64_t transfer_bytes,
                     const PolicyView& policy_view,
                     const DmaMemory& memory,
                     VerificationReport& report);

} // namespace nvme_guard

#endif // NVME_GUARD_NVME_GUARD_HPP
