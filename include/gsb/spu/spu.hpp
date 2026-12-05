#ifndef GSB_SPU_SPU_HPP
#define GSB_SPU_SPU_HPP

#include <cstdint>
#include <optional>
#include <string>
#include <vector>

namespace gsb::spu {

constexpr std::uint32_t kFlashRegionSizeBytes = 32u * 1024u;
constexpr std::uint32_t kRamRegionSizeBytes = 8u * 1024u;
constexpr std::uint8_t kNoDomain = 0xFFu;

constexpr std::uint32_t kRegionReadBit = 1u << 0;
constexpr std::uint32_t kRegionWriteBit = 1u << 1;
constexpr std::uint32_t kRegionExecuteBit = 1u << 2;
constexpr std::uint32_t kRegionSecureBit = 1u << 3;
constexpr std::uint32_t kRegionLockBit = 1u << 4;
constexpr std::uint32_t kRegionKnownMask = 0x1Fu;

constexpr std::uint32_t kPeripheralSecureBit = 1u << 0;
constexpr std::uint32_t kPeripheralDmaSecureBit = 1u << 1;
constexpr std::uint32_t kPeripheralPresentBit = 1u << 2;
constexpr std::uint32_t kPeripheralLockBit = 1u << 3;
constexpr std::uint32_t kPeripheralMappingShift = 4;
constexpr std::uint32_t kPeripheralMappingMask = 0x3u << kPeripheralMappingShift;
constexpr std::uint32_t kPeripheralKnownMask =
    kPeripheralSecureBit | kPeripheralDmaSecureBit | kPeripheralPresentBit |
    kPeripheralLockBit | kPeripheralMappingMask;

constexpr std::uint32_t kExternalDomainSecureBit = 1u << 0;
constexpr std::uint32_t kExternalDomainLockBit = 1u << 1;
constexpr std::uint32_t kExternalDomainKnownMask = 0x3u;

enum class AccessType : std::uint8_t {
    Read = 0,
    Write = 1,
    Execute = 2,
};

const char* accessTypeName(AccessType access);

enum class BusSecurity : std::uint8_t {
    NonSecure = 0,
    Secure = 1,
};

const char* busSecurityName(BusSecurity security);

enum class SecureMapping : std::uint8_t {
    FixedNonSecure = 0,
    FixedSecure = 1,
    Programmable = 2,
    SplitDomain = 3,
};

const char* secureMappingName(SecureMapping mapping);

enum class BlockKind : std::uint8_t {
    Flash = 0,
    Ram = 1,
    Unmanaged = 2,
};

const char* blockKindName(BlockKind kind);

enum class FaultClass : std::uint8_t {
    None = 0,
    SecureFault = 1,
    PermissionDenied = 2,
    PeripheralNotPresent = 3,
    MappingRuleViolation = 4,
    DmaProtectionViolation = 5,
    PinAccessDenied = 6,
    PinDomainMismatch = 7,
    UnmanagedAddress = 8,
    InvalidTransaction = 9,
};

const char* faultClassName(FaultClass fault);

enum class ViolationSource : std::uint8_t {
    Cpu = 0,
    Dma = 1,
    Gpio = 2,
    Register = 3,
};

const char* violationSourceName(ViolationSource source);

enum class WriteStatus : std::uint8_t {
    Accepted = 0,
    OutOfRange = 1,
    Locked = 2,
    ReservedBits = 3,
    ImmutableSecurityAttribute = 4,
    InvalidMapping = 5,
};

const char* writeStatusName(WriteStatus status);

struct SpuConfig {
    std::uint64_t flash_base = 0x00000000ULL;
    std::uint64_t ram_base = 0x20000000ULL;
    std::uint16_t flash_region_count = 32;
    std::uint16_t ram_region_count = 32;
    std::uint16_t peripheral_count = 256;
    std::uint16_t external_domain_count = 4;
    std::uint8_t gpio_port_count = 1;
    std::uint8_t gpio_pin_count = 32;
    bool deny_unmanaged_address = true;
};

struct RegionState {
    bool read = false;
    bool write = false;
    bool execute = false;
    bool secure = false;
    bool locked = false;

    std::uint32_t perm() const noexcept;
    static RegionState fromPerm(std::uint32_t perm);
};

struct PeripheralState {
    bool secure = false;
    bool dma_secure = false;
    bool present = false;
    bool locked = false;
    SecureMapping mapping = SecureMapping::Programmable;
    std::uint8_t owner_domain = kNoDomain;

    std::uint32_t perm() const noexcept;
    static PeripheralState fromPerm(std::uint32_t perm);
};

struct ExternalDomainState {
    bool secure = false;
    bool locked = false;

    std::uint32_t perm() const noexcept;
    static ExternalDomainState fromPerm(std::uint32_t perm);
};

struct GpioPortState {
    std::uint32_t secure_pin_mask = 0;
    bool locked = false;
    std::vector<std::uint8_t> pin_domain;

    std::uint32_t perm() const noexcept { return secure_pin_mask; }
};

struct CpuTransaction {
    std::uint64_t address = 0;
    std::uint32_t size = 1;
    AccessType access = AccessType::Read;
    BusSecurity bus_security = BusSecurity::NonSecure;
    std::uint8_t domain = 0;
    std::optional<std::uint8_t> peripheral_id;
    std::uint8_t gpio_port = 0;
    std::uint32_t gpio_pin_mask = 0;
};

struct DmaEndpoint {
    std::uint64_t address = 0;
    std::uint32_t size = 0;
    AccessType required_access = AccessType::Read;
};

struct EasyDmaTransfer {
    std::uint8_t peripheral_id = 0;
    std::uint8_t domain = 0;
    DmaEndpoint source;
    DmaEndpoint destination;
};

struct PinAccessRequest {
    std::optional<std::uint8_t> peripheral_id;
    std::uint8_t port = 0;
    std::uint32_t pin_mask = 1;
    AccessType access = AccessType::Read;
    BusSecurity bus_security = BusSecurity::NonSecure;
    std::uint8_t domain = 0;
    std::uint64_t address = 0;
    std::uint32_t size = 4;
};

struct BlockCheck {
    BlockKind kind = BlockKind::Unmanaged;
    std::uint32_t index = 0;
    std::uint64_t block_start = 0;
    std::uint64_t block_size = 0;
    std::uint64_t chunk_start = 0;
    std::uint32_t chunk_size = 0;
    AccessType access = AccessType::Read;
    bool secure_block = false;
    bool allowed = false;
    FaultClass fault = FaultClass::None;
};

struct PinCheck {
    std::uint8_t pin = 0;
    bool secure_pin = false;
    std::uint8_t domain = kNoDomain;
    bool domain_matches = true;
    bool allowed = false;
    FaultClass fault = FaultClass::None;
};

struct ViolationRecord {
    std::uint64_t sequence = 0;
    ViolationSource source = ViolationSource::Cpu;
    FaultClass fault = FaultClass::None;
    std::uint64_t address = 0;
    std::uint32_t size = 0;
    AccessType access = AccessType::Read;
    BusSecurity security = BusSecurity::NonSecure;
    std::uint8_t domain = 0;
    BlockKind block_kind = BlockKind::Unmanaged;
    std::uint32_t block_index = 0;
    std::optional<std::uint8_t> peripheral_id;
    std::uint8_t gpio_port = 0;
    std::uint32_t pin_mask = 0;
    std::string detail;
};

struct ArbitrationResult {
    bool allowed = false;
    FaultClass fault = FaultClass::None;
    std::optional<ViolationRecord> violation;
    std::vector<BlockCheck> blocks;
    std::vector<PinCheck> pins;
};

struct RegisterWriteResult {
    WriteStatus status = WriteStatus::Accepted;
    std::uint32_t current_perm = 0;
    bool changed = false;
};

class Spu {
public:
    explicit Spu(const SpuConfig& config = SpuConfig{});

    void hardReset();

    const SpuConfig& config() const noexcept;
    std::uint64_t resetCount() const noexcept;
    std::uint64_t violationCount() const noexcept;
    std::uint64_t secureFaultCount() const noexcept;
    const std::vector<ViolationRecord>& violations() const noexcept;
    const ViolationRecord* lastViolation() const noexcept;

    std::uint32_t flashRegionPerm(std::uint32_t index) const;
    std::uint32_t ramRegionPerm(std::uint32_t index) const;
    std::uint32_t peripheralPerm(std::uint8_t id) const;
    std::uint32_t externalDomainPerm(std::uint8_t index) const;
    std::uint32_t gpioPortPerm(std::uint8_t port) const;

    const RegionState* flashRegion(std::uint32_t index) const;
    const RegionState* ramRegion(std::uint32_t index) const;
    const PeripheralState* peripheral(std::uint8_t id) const;
    const ExternalDomainState* externalDomain(std::uint8_t index) const;
    const GpioPortState* gpioPort(std::uint8_t port) const;

    RegisterWriteResult writeFlashRegionPerm(std::uint32_t index, std::uint32_t perm);
    RegisterWriteResult writeRamRegionPerm(std::uint32_t index, std::uint32_t perm);
    RegisterWriteResult writePeripheralPerm(std::uint8_t id, std::uint32_t perm);
    RegisterWriteResult writeExternalDomainPerm(std::uint8_t index, std::uint32_t perm);
    RegisterWriteResult writeGpioPortPerm(std::uint8_t port, std::uint32_t pin_mask);

    WriteStatus assignPeripheralDomain(std::uint8_t id, std::uint8_t domain);
    WriteStatus setGpioPinDomain(std::uint8_t port, std::uint8_t pin, std::uint8_t domain);
    WriteStatus configureGpioPort(std::uint8_t port, std::uint32_t secure_pin_mask, bool lock);

    ArbitrationResult arbitrateCpu(const CpuTransaction& transaction);
    ArbitrationResult arbitrateExternalDomain(
        std::uint8_t domain_id,
        const CpuTransaction& transaction);
    ArbitrationResult arbitratePeripheralAccess(
        std::uint8_t id,
        AccessType access,
        BusSecurity security,
        std::uint8_t domain,
        std::uint64_t address = 0,
        std::uint32_t size = 1);
    ArbitrationResult arbitrateEasyDma(const EasyDmaTransfer& transfer);
    ArbitrationResult arbitrateGpioPins(const PinAccessRequest& request);
    ArbitrationResult arbitratePeripheralPins(
        std::uint8_t peripheral_id,
        std::uint8_t port,
        std::uint32_t pin_mask,
        AccessType access = AccessType::Read,
        std::uint64_t address = 0);

private:
    struct MemoryLocation {
        BlockKind kind;
        std::uint32_t index;
        std::uint64_t block_start;
        std::uint64_t block_size;
    };

    SpuConfig config_;
    std::vector<RegionState> flash_regions_;
    std::vector<RegionState> ram_regions_;
    std::vector<PeripheralState> peripherals_;
    std::vector<ExternalDomainState> external_domains_;
    std::vector<GpioPortState> gpio_ports_;
    std::vector<ViolationRecord> violations_;
    std::uint64_t violation_sequence_ = 0;
    std::uint64_t secure_fault_count_ = 0;
    std::uint64_t reset_count_ = 0;

    void validateConfig() const;
    std::optional<MemoryLocation> locateAddress(std::uint64_t address) const;
    std::uint32_t supportedGpioPinMask() const;
    static bool regionAllowsAccess(const RegionState& region, AccessType access, BusSecurity security);
    static FaultClass regionFault(const RegionState& region, AccessType access, BusSecurity security);
    BusSecurity peripheralEffectiveSecurity(const PeripheralState& peripheral) const;
    FaultClass checkMemoryRange(
        std::uint64_t address,
        std::uint32_t size,
        AccessType access,
        BusSecurity security,
        std::vector<BlockCheck>& checks) const;
    void appendViolation(ViolationRecord record);
    ViolationRecord makeMemoryViolation(
        ViolationSource source,
        FaultClass fault,
        std::uint64_t address,
        std::uint32_t size,
        AccessType access,
        BusSecurity security,
        std::uint8_t domain,
        const std::vector<BlockCheck>& checks,
        std::optional<std::uint8_t> peripheral_id = std::nullopt,
        std::uint8_t gpio_port = 0,
        std::uint32_t pin_mask = 0) const;
};

}  // namespace gsb::spu

#endif
