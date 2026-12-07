#pragma once

#include <cstddef>
#include <cstdint>
#include <vector>

namespace srmmu {

// SPARCv8 SRMMU ASI values used by the audit path.
constexpr std::uint8_t kAsiUserInstruction = 0x08;
constexpr std::uint8_t kAsiSupervisorInstruction = 0x09;
constexpr std::uint8_t kAsiUserData = 0x0A;
constexpr std::uint8_t kAsiSupervisorData = 0x0B;
constexpr std::uint8_t kAsiSrmmuRegisters = 0x19;
constexpr std::uint8_t kAsiLeonBypass = 0x1C;

// Generic SRMMU control-register low bits. Implementation-specific cache
// control bits above these are preserved in cr but are not interpreted.
constexpr std::uint32_t kCrEnable = 0x00000001u;
constexpr std::uint32_t kCrNoFault = 0x00000002u;
constexpr std::uint32_t kCrBootMode = 0x00000004u;

constexpr std::uint32_t kPageSize4KiB = 0x00001000u;
constexpr std::uint32_t kPageSize256KiB = 0x00040000u;
constexpr std::uint32_t kPageSize16MiB = 0x01000000u;
constexpr std::uint64_t kVirtualAddressSpaceSize = 0x100000000ULL;

// SFSR bit layout used by the reference SRMMU model.
constexpr std::uint32_t kSfsrOverwrite = 0x00000001u;
constexpr std::uint32_t kSfsrFaultValid = 0x00000002u;
constexpr std::uint32_t kSfsrFaultTypeShift = 2;
constexpr std::uint32_t kSfsrFaultTypeMask = 0x0000001Cu;
constexpr std::uint32_t kSfsrAccessTypeShift = 5;
constexpr std::uint32_t kSfsrAccessTypeMask = 0x000000E0u;
constexpr std::uint32_t kSfsrLevelShift = 8;
constexpr std::uint32_t kSfsrLevelMask = 0x00000300u;
constexpr std::uint32_t kSfsrAsiShift = 16;
constexpr std::uint32_t kSfsrAsiMask = 0x00FF0000u;

enum class AccessOperation : std::uint8_t {
    Read = 0,
    Write = 1,
    Execute = 2,
};

enum class EntryType : std::uint8_t {
    Invalid = 0,
    PageTableDescriptor = 1,
    PageTableEntry = 2,
    Reserved = 3,
};

// FT values are the three-bit SRMMU Fault Type encoding placed at SFSR[4:2].
enum class FaultType : std::uint8_t {
    None = 0,
    InvalidEntry = 1,
    AccessProtection = 2,
    PrivilegeViolation = 3,
    Translation = 4,
    BusError = 5,
    IllegalAsi = 6,
};

enum class WalkLevel : std::uint8_t {
    ContextTable = 0,
    Level1 = 1,
    Level2 = 2,
    Level3 = 3,
};

// Ordering matches SFSR AT[2:0] / QEMU's SRMMU access index.
enum class AccessCategory : std::uint8_t {
    UserRead = 0,
    SupervisorRead = 1,
    UserExecute = 2,
    SupervisorExecute = 3,
    UserWrite = 4,
    SupervisorWrite = 5,
};

struct RegisterSnapshot {
    std::uint32_t cr = 0;
    std::uint32_t ctpr = 0;  // Raw CTPR register value (physical base >> 4).
    std::uint32_t ctx = 0;   // Raw context register value.
    std::uint32_t sfsr = 0;
    std::uint32_t sfar = 0;

    bool mmuEnabled() const noexcept { return (cr & kCrEnable) != 0; }
    bool noFaultMode() const noexcept { return (cr & kCrNoFault) != 0; }
    bool bootMode() const noexcept { return (cr & kCrBootMode) != 0; }

    // CTPR stores the context-table physical pointer in shifted form.
    std::uint32_t contextTablePhysicalBase() const noexcept;

    // The architectural context field used by the standard 256-entry table.
    std::uint32_t contextNumber() const noexcept { return ctx & 0xFFu; }

    // Parses five consecutive big-endian 32-bit registers:
    // CR, CTPR, CTX, SFSR, SFAR.
    static RegisterSnapshot fromBigEndianWords(const std::uint8_t* words,
                                              std::size_t byteCount = 20);
};

// A flat big-endian physical-memory snapshot. The vector starts at `base`
// (normally zero for a complete physical memory image).
class MemoryImage {
public:
    MemoryImage() = default;
    explicit MemoryImage(std::vector<std::uint8_t> bytes,
                         std::uint32_t base = 0);

    bool readBytes(std::uint32_t physicalAddress, std::uint8_t* output,
                   std::size_t length) const;
    bool readBe32(std::uint32_t physicalAddress, std::uint32_t& value) const;

    const std::vector<std::uint8_t>& bytes() const noexcept { return bytes_; }
    std::uint32_t base() const noexcept { return base_; }
    std::size_t size() const noexcept { return bytes_.size(); }

private:
    std::vector<std::uint8_t> bytes_;
    std::uint32_t base_ = 0;
};

struct FaultInfo {
    bool valid = false;
    std::uint8_t asi = 0;
    AccessCategory category = AccessCategory::UserRead;
    FaultType type = FaultType::None;
    WalkLevel level = WalkLevel::ContextTable;
    std::uint32_t virtualAddress = 0;
    std::uint32_t encodedFaultField = 0;  // FT/L packed at SFSR[9:2].
    std::uint32_t sfsr = 0;               // Complete latched SFSR value.
};

struct Mapping {
    std::uint32_t virtualPageBase = 0;
    std::uint32_t physicalBase = 0;
    std::uint32_t pageSize = 0;
    std::uint8_t acc = 0;
    std::uint32_t entryWord = 0;
    WalkLevel terminalLevel = WalkLevel::Level3;
};

struct TranslationResult {
    bool ok = false;
    Mapping mapping;
    FaultInfo fault;
};

struct MemoryRequest {
    std::uint32_t address = 0;
    std::uint32_t length = 1;
    std::uint8_t asi = kAsiUserData;
    AccessOperation operation = AccessOperation::Read;
    // Used only for ASI 0x1C and other non-architectural ASIs; the four
    // standard ASIs encode privilege themselves.
    bool supervisor = false;
};

struct ResolvedSegment {
    std::uint32_t virtualAddress = 0;
    std::uint32_t length = 0;
    std::uint32_t physicalAddress = 0;
    Mapping mapping;
};

struct AccessOutcome {
    bool allowed = false;
    bool mmuDisabled = false;
    std::vector<ResolvedSegment> segments;
    FaultInfo fault;
    std::uint32_t sfsr = 0;
    std::uint32_t sfar = 0;
};

struct RegisterWriteResult {
    bool accepted = false;
    std::uint32_t oldValue = 0;
    std::uint32_t newValue = 0;
    FaultInfo fault;
};

struct PhysicalOwner {
    std::uint8_t context = 0;
    std::uint32_t virtualAddress = 0;
    WalkLevel level = WalkLevel::Level3;
    std::uint32_t physicalBase = 0;
    std::uint32_t size = kPageSize4KiB;
    std::uint8_t acc = 0;
};

struct PhysicalAlias {
    std::uint32_t physicalStart = 0;
    std::uint32_t physicalEnd = 0;
    std::vector<PhysicalOwner> owners;
    bool touchesExclusivePage = false;
};

struct AuditOptions {
    // Empty means scan all 256 standard contexts.
    std::vector<std::uint8_t> contexts;
    // Physical bases of pages declared exclusively owned. Any cross-context
    // interval overlap touching one of these is an isolation leak.
    std::vector<std::uint32_t> exclusivePhysicalPages;
};

struct AuditReport {
    std::vector<PhysicalOwner> mappings;
    std::vector<PhysicalAlias> aliases;

    bool hasCrossContextAlias() const noexcept { return !aliases.empty(); }
    bool hasExclusiveCrossContextAlias() const noexcept;
};

// Big-endian codec and SRMMU entry decoding.
std::uint8_t readBe8(const std::uint8_t* data) noexcept;
std::uint16_t readBe16(const std::uint8_t* data) noexcept;
std::uint32_t readBe32(const std::uint8_t* data) noexcept;
void writeBe32(std::uint8_t* data, std::uint32_t value) noexcept;

std::uint32_t encodeShiftedPointer(std::uint32_t physicalAddress) noexcept;
std::uint32_t decodeShiftedPointer(std::uint32_t encodedPointer) noexcept;
std::uint32_t encodePteWord(std::uint32_t physicalBase, std::uint8_t acc,
                            std::uint32_t attributeBits = 0) noexcept;
std::uint32_t encodePtdWord(std::uint32_t tablePhysicalBase) noexcept;

EntryType entryType(std::uint32_t entryWord) noexcept;
std::uint8_t accessCode(std::uint32_t pteWord) noexcept;
std::uint32_t ptePhysicalBase(std::uint32_t pteWord) noexcept;
std::uint32_t ptdTableBase(std::uint32_t ptdWord) noexcept;
bool isNaturallyAligned(std::uint32_t address, std::uint32_t alignment) noexcept;

struct RequestClassification {
    std::uint8_t asi = 0;
    bool recognized = true;
    bool supervisor = false;
    bool bypassAsi = false;
    AccessCategory category = AccessCategory::UserRead;
};

RequestClassification classifyRequest(std::uint8_t asi,
                                     AccessOperation operation,
                                     bool supervisorMode) noexcept;
bool permissionAllowed(std::uint8_t acc, AccessCategory category) noexcept;

struct PermissionDecision {
    bool allowed = false;
    AccessCategory category = AccessCategory::UserRead;
    FaultType fault = FaultType::None;
};

PermissionDecision evaluatePermission(std::uint8_t acc, std::uint8_t asi,
                                     AccessOperation operation,
                                     bool supervisorMode) noexcept;

FaultInfo makeFault(std::uint8_t asi, AccessCategory category, FaultType type,
                    WalkLevel level, std::uint32_t virtualAddress) noexcept;
std::uint32_t buildSfsr(const FaultInfo& fault, bool overwrite) noexcept;
const char* faultTypeName(FaultType type) noexcept;
const char* accessCategoryName(AccessCategory category) noexcept;

// Pure page-table walker. It does not mutate SFSR/SFAR.
class SrmmuWalker {
public:
    explicit SrmmuWalker(const MemoryImage& memory) noexcept;

    TranslationResult translate(const RegisterSnapshot& registers,
                                std::uint32_t virtualAddress, std::uint8_t asi,
                                AccessOperation operation,
                                bool supervisorMode) const;

    TranslationResult translateContext(std::uint8_t context,
                                       const RegisterSnapshot& registers,
                                       std::uint32_t virtualAddress,
                                       std::uint8_t asi,
                                       AccessOperation operation,
                                       bool supervisorMode) const;

private:
    bool readEntry(std::uint32_t address, std::uint32_t& word) const;
    TranslationResult walk(std::uint8_t context,
                           const RegisterSnapshot& registers,
                           std::uint32_t virtualAddress, std::uint8_t asi,
                           AccessOperation operation,
                           bool supervisorMode) const;
    TranslationResult fail(std::uint8_t asi, AccessCategory category,
                           FaultType type, WalkLevel level,
                           std::uint32_t virtualAddress) const;

    const MemoryImage& memory_;
};

// Stateful adjudication engine. Repeated faults apply SRMMU OW semantics.
class SrmmuEngine {
public:
    SrmmuEngine(const MemoryImage& memory,
                RegisterSnapshot registers = RegisterSnapshot{}) noexcept;

    const RegisterSnapshot& registers() const noexcept { return registers_; }
    RegisterSnapshot& mutableRegisters() noexcept { return registers_; }
    const FaultInfo& lastFault() const noexcept { return lastFault_; }
    void clearFaultStatus() noexcept;

    AccessOutcome access(const MemoryRequest& request);

    // Models a supervisor-only SRMMU register-bus write. User-mode callers
    // are rejected and latched as privilege violations.
    RegisterWriteResult writeMmuRegister(std::uint8_t registerOffset,
                                         std::uint32_t value,
                                         bool supervisor);

private:
    void latchFault(const FaultInfo& fault);
    AccessOutcome accessBypass(const MemoryRequest& request) const;

    const MemoryImage& memory_;
    RegisterSnapshot registers_;
    FaultInfo lastFault_;
};

// Static cross-context physical-page alias audit.
AuditReport auditCrossContextAliases(const MemoryImage& memory,
                                     const RegisterSnapshot& registers,
                                     const AuditOptions& options = {});

}  // namespace srmmu
