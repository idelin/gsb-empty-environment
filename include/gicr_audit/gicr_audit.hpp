#ifndef GICR_AUDIT_GICR_AUDIT_HPP
#define GICR_AUDIT_GICR_AUDIT_HPP

#include <cstddef>
#include <cstdint>
#include <map>
#include <string>
#include <vector>

namespace gicr_audit {

// First LPI INTID. INTID 0..8191 are not delivered as LPIs.
constexpr uint32_t kLpiBaseIntid = 8192u;

// Number of SGI (0..15) and PPI (16..31) interrupts covered by the R0
// redistributor registers.
constexpr uint32_t kSgiPpiCount = 32u;

// Architectural priority boundary. Values < 0x80 are in the Secure range;
// Non-Secure Group 1 interrupts must use priorities >= 0x80.
constexpr uint8_t kNonSecurePriorityLowerBound = 0x80u;

// Pending table bytes reserved for non-LPI INTID 0..8191: 8192 bits / 8.
constexpr uint32_t kPendReservedBytes = 1024u;

// GICR_CTLR bit 0.
constexpr uint32_t kGicrCtlrEnableLpis = 1u;

// Platform encoding of the GICR_TYPER-supported maximum LPI IDbits. Real
// GICR_TYPER only exposes the number of supported LPI INTIDs; callers encode
// the decoded maximum IDbits in architecturally RES0 bits [31:27] of the
// snapshot field. A value of 0 means the limit is not advertised.
constexpr uint32_t kGicrTyperMaxIdbitsMask = 0xF8000000u;
constexpr uint32_t kGicrTyperMaxIdbitsShift = 27u;

// IDbits occupies GICR_PROPBASER[4:0].
constexpr uint64_t kPropbaserIdbitsMask = 0x1fULL;

// GICR_PROPBASER physical address field PA[51:12] (4 KiB aligned).
constexpr uint64_t kPropbaserPaMask = 0x000FFFFFFFFFF000ULL;

// GICR_PROPBASER low RES0 bits: [11:5]. Bits [4:0] are IDbits.
constexpr uint64_t kPropbaserLowRes0Mask = 0x0000000000000FE0ULL;

// GICR_PENDBASER physical address field PA[51:16] (64 KiB aligned).
constexpr uint64_t kPendbaserPaMask = 0x000FFFFFFFFF0000ULL;

// GICR_PENDBASER low RES0 bits: [9:0] and [15:12]. Bits [11:10] are the
// architecturally defined shareability field and are not alignment bits.
constexpr uint64_t kPendbaserLowRes0Mask = 0x000000000000F3FFULL;

// Sentinel stored in Violation::intid when no INTID is associated.
constexpr uint32_t kInvalidIntid = 0xFFFFFFFFu;

enum class ViolationCode {
    None,
    UnsupportedIdbits,
    LpiIdbitsTooSmall,
    PropbaseAlignment,
    PendbaseAlignment,
    AddressWraparound,
    OutsideNsMemory,
    OverlapsProtectedRegion,
    OverlapsMmio,
    SharedPendTable,
    PropTablePartialOverlap,
    ReservedGroupEncoding,
    ProtectedInterruptLeak,
    SecurePriorityInversion,
    NonSecurePriorityInversion,
    UnauthorizedLpi,
    LpiPriorityBelowBound,
    PendReservedNonZero,
    ReaderFailed,
    ReaderUnavailable
};

const char* toString(ViolationCode code);

// SGI/PPI security group decoded from the (IGROUPR0, IGRPMODR0) bit pair.
enum class InterruptGroup {
    SecureGroup0,       // (0, 0)
    SecureGroup1,       // (0, 1)
    NonSecureGroup1,    // (1, 0)
    Reserved            // (1, 1)
};

struct Violation {
    ViolationCode code = ViolationCode::None;
    uint32_t pe_id = 0u;
    uint32_t intid = kInvalidIntid;
    uint64_t address = 0ULL;
    std::string message;
};

struct AuditResult {
    bool ok() const { return violations.empty(); }
    bool hasViolation(ViolationCode code) const;
    std::vector<Violation> violations;
};

// Half-open physical region [base, base + size).
struct PhysRegion {
    uint64_t base = 0ULL;
    uint64_t size = 0ULL;
};

// Half-open inclusive INTID range [first, last].
struct IntIdRange {
    uint32_t first = 0u;
    uint32_t last = 0u;
};

struct GicrSnapshot {
    uint32_t pe_id = 0u;
    uint32_t gicr_ctlr = 0u;
    uint32_t gicr_typer = 0u;
    uint64_t gicr_propbaser = 0ULL;
    uint64_t gicr_pendbaser = 0ULL;
    uint32_t gicr_igroupr0 = 0u;
    uint32_t gicr_igrpmodr0 = 0u;
    uint32_t gicr_isenabler0 = 0u;
    uint8_t gicr_ipriorityr[kSgiPpiCount] = {};
};

struct PeSecurityPolicy {
    // LPI INTIDs this PE/VM is authorized to enable. Empty means none.
    std::vector<IntIdRange> authorized_lpi_ranges;
};

struct SecurityPolicy {
    // Legal Non-Secure RAM that must fully contain both LPI tables.
    std::vector<PhysRegion> ns_ram;
    // Secure/EL3/Root protected memory that the tables must never touch.
    std::vector<PhysRegion> protected_regions;
    // Device MMIO windows that must never back an LPI table.
    std::vector<PhysRegion> mmio_regions;
    // Implemented physical address space limit: valid addresses are
    // [0, max_physical_address]. Defaults to a 48-bit PA space.
    uint64_t max_physical_address = 0x0000FFFFFFFFFFFFULL;
    // SGI/PPI INTIDs that must always remain Secure Group 0 or Secure
    // Group 1 (e.g. Secure Physical Timer PPI 29 and EL3 SGIs).
    std::vector<uint32_t> protected_sgi_ppi;
    std::map<uint32_t, PeSecurityPolicy> pe_policies;
};

// Reads `size` bytes from physical address `address` into `dst`. Returns
// false when the access cannot be serviced.
using PhysReadCallback = bool (*)(uint64_t address, void* dst, std::size_t size,
                                  void* context);

// ---- Register field decoding ------------------------------------------------

uint32_t decodePropbaserIdbits(uint64_t gicr_propbaser);
uint32_t decodeTyperMaxIdbits(uint32_t gicr_typer);
uint64_t decodePropbaserBase(uint64_t gicr_propbaser);
uint64_t decodePendbaserBase(uint64_t gicr_pendbaser);

// prop_size = (1ULL << (IDbits + 1)) - 8192
uint64_t lpiPropertyTableSize(uint32_t idbits);

// pend_size = (1ULL << (IDbits + 1)) / 8
uint64_t lpiPendingTableSize(uint32_t idbits);

bool lpiEnabled(uint32_t gicr_ctlr);

InterruptGroup decodeGroup(uint32_t igroupr0, uint32_t igrpmodr0,
                           uint32_t intid);

bool lpiIntidAuthorized(const PeSecurityPolicy* pe_policy, uint32_t intid);

// ---- Static audit entry point -----------------------------------------------

// Runs every check described by the platform security policy against the
// per-PE GICR register snapshots. `read_phys` may be null when no PE has
// LPIs enabled; otherwise it is required for LPI table inspection.
AuditResult auditGicrSnapshots(const std::vector<GicrSnapshot>& snapshots,
                               const SecurityPolicy& policy,
                               PhysReadCallback read_phys,
                               void* read_context);

}  // namespace gicr_audit

#endif  // GICR_AUDIT_GICR_AUDIT_HPP
