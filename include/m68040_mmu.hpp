#ifndef M68040_MMU_HPP
#define M68040_MMU_HPP

#include <array>
#include <cstddef>
#include <cstdint>

namespace m68040 {

class PhysicalMemory {
public:
    virtual ~PhysicalMemory() = default;

    // Reads bytes from the 32-bit physical address space. The callback must
    // reject accesses that would wrap the 32-bit address space.
    virtual bool readBytes(std::uint32_t physicalAddress,
                           std::uint8_t* destination,
                           std::size_t length) = 0;
};

enum class AccessType : std::uint8_t {
    InstructionFetch,
    DataRead,
    DataWrite,
    DataReadModifyWrite
};

enum class Privilege : std::uint8_t {
    User,
    Supervisor
};

enum class DescriptorType : std::uint8_t {
    Invalid = 0,
    Resident = 1,
    Indirect = 2,
    ResidentAlternate = 3
};

enum class CacheMode : std::uint8_t {
    CachableWriteThrough = 0,
    CachableCopyBack = 1,
    NonCachableSerialized = 2,
    NonCachable = 3
};

enum class AccessClass : std::uint8_t {
    UserAndSupervisor,
    SupervisorOnly,
    UserOnly
};

enum class TranslationSource : std::uint8_t {
    Paged,
    Transparent,
    DefaultIdentity
};

enum class FaultCode : std::uint8_t {
    None,
    InvalidAccessSize,
    AccessCrossesTooManyPages,
    LogicalAddressOverflow,
    TranslationTableMisaligned,
    TranslationTableOutOfBounds,
    DescriptorReadError,
    InvalidRootDescriptor,
    InvalidPointerDescriptor,
    InvalidPageDescriptor,
    UpperLevelIndirect,
    IndirectChain,
    IndirectDescriptorMisaligned,
    IndirectDescriptorOutOfBounds,
    PageDescriptorMisaligned,
    PhysicalAddressOverflow,
    SupervisorOnly,
    WriteProtected,
    TransparentWriteProtected
};

const char* faultName(FaultCode code) noexcept;

namespace bits {

inline constexpr std::uint16_t kTcEnable = 0x8000u;
inline constexpr std::uint16_t kTcPage8K = 0x4000u;

inline constexpr std::uint32_t kTtrLogicalBaseMask = 0xFF000000u;
inline constexpr std::uint32_t kTtrLogicalMaskMask = 0x00FF0000u;
inline constexpr std::uint32_t kTtrEnable = 0x00008000u;
inline constexpr std::uint32_t kTtrSupervisorFieldMask = 0x00006000u;
inline constexpr std::uint32_t kTtrCacheModeMask = 0x00000060u;
inline constexpr std::uint32_t kTtrWriteProtect = 0x00000004u;

inline constexpr std::uint32_t kDescriptorTypeMask = 0x00000003u;
inline constexpr std::uint32_t kTableDescriptorAddressMask = 0xFFFFFE00u;
inline constexpr std::uint32_t kTableDescriptorWriteProtect = 0x00000004u;
inline constexpr std::uint32_t kTableDescriptorUsed = 0x00000008u;
inline constexpr std::uint32_t kIndirectAddressMask = 0xFFFFFFFCu;

inline constexpr std::uint32_t kPage4KPhysicalAddressMask = 0xFFFFF000u;
inline constexpr std::uint32_t kPage4KGlobal = 0x00000400u;
inline constexpr std::uint32_t kPage4KSupervisor = 0x00000080u;
inline constexpr std::uint32_t kPage4KCacheModeMask = 0x00000060u;
inline constexpr std::uint32_t kPage4KModified = 0x00000010u;
inline constexpr std::uint32_t kPage4KUsed = 0x00000008u;
inline constexpr std::uint32_t kPage4KWriteProtect = 0x00000004u;

inline constexpr std::uint32_t kPage8KPhysicalAddressMask = 0xFFFFE000u;
inline constexpr std::uint32_t kPage8KGlobal = 0x00000800u;
inline constexpr std::uint32_t kPage8KSupervisor = 0x00000100u;
inline constexpr std::uint32_t kPage8KCacheModeMask = 0x000000C0u;
inline constexpr std::uint32_t kPage8KModified = 0x00000020u;
inline constexpr std::uint32_t kPage8KUsed = 0x00000010u;
inline constexpr std::uint32_t kPage8KWriteProtect = 0x00000008u;

inline constexpr std::uint32_t kRootTableBytes = 512u;
inline constexpr std::uint32_t kPointerTableBytes = 512u;
inline constexpr std::uint32_t kPageTableBytes = 256u;
inline constexpr std::uint32_t kRootTableAlignment = 512u;
inline constexpr std::uint32_t kPointerTableAlignment = 512u;
inline constexpr std::uint32_t kPageTableAlignment = 256u;

}  // namespace bits

struct TranslationAttributes {
    CacheMode cacheMode = CacheMode::CachableWriteThrough;
    bool global = false;
    AccessClass accessClass = AccessClass::UserAndSupervisor;
    bool writeProtected = false;
    bool used = false;
    bool modified = false;
    TranslationSource source = TranslationSource::DefaultIdentity;
};

struct PageSegment {
    std::uint32_t logicalAddress = 0;
    std::uint32_t physicalAddress = 0;
    std::uint32_t length = 0;
    TranslationAttributes attributes{};
};

struct TranslationResult {
    bool ok = false;
    FaultCode fault = FaultCode::None;
    std::uint32_t faultAddress = 0;
    std::uint32_t faultDescriptorAddress = 0;
    std::uint32_t physicalAddress = 0;
    TranslationAttributes attributes{};
    std::array<PageSegment, 2> segments{};
    std::size_t segmentCount = 0;
};

class M68040Mmu {
public:
    explicit M68040Mmu(PhysicalMemory& memory) noexcept : memory_(&memory) {}

    void setTc(std::uint16_t value) noexcept { tc_ = value; }
    void setSrp(std::uint32_t value) noexcept { srp_ = value; }
    void setUrp(std::uint32_t value) noexcept { urp_ = value; }
    void setItt0(std::uint32_t value) noexcept { itt0_ = value; }
    void setItt1(std::uint32_t value) noexcept { itt1_ = value; }
    void setDtt0(std::uint32_t value) noexcept { dtt0_ = value; }
    void setDtt1(std::uint32_t value) noexcept { dtt1_ = value; }

    bool setTcFromBigEndian(const std::uint8_t* bytes,
                            std::size_t byteCount) noexcept;
    bool setSrpFromBigEndian(const std::uint8_t* bytes,
                             std::size_t byteCount) noexcept;
    bool setUrpFromBigEndian(const std::uint8_t* bytes,
                             std::size_t byteCount) noexcept;
    bool setItt0FromBigEndian(const std::uint8_t* bytes,
                              std::size_t byteCount) noexcept;
    bool setItt1FromBigEndian(const std::uint8_t* bytes,
                              std::size_t byteCount) noexcept;
    bool setDtt0FromBigEndian(const std::uint8_t* bytes,
                              std::size_t byteCount) noexcept;
    bool setDtt1FromBigEndian(const std::uint8_t* bytes,
                              std::size_t byteCount) noexcept;

    std::uint16_t tc() const noexcept { return tc_; }
    std::uint32_t srp() const noexcept { return srp_; }
    std::uint32_t urp() const noexcept { return urp_; }
    std::uint32_t itt0() const noexcept { return itt0_; }
    std::uint32_t itt1() const noexcept { return itt1_; }
    std::uint32_t dtt0() const noexcept { return dtt0_; }
    std::uint32_t dtt1() const noexcept { return dtt1_; }

    bool pagingEnabled() const noexcept {
        return (tc_ & bits::kTcEnable) != 0;
    }
    std::uint32_t pageSize() const noexcept {
        return (tc_ & bits::kTcPage8K) != 0 ? 8192u : 4096u;
    }

    // Translates all pages touched by [logicalAddress, logicalAddress +
    // byteCount). No segment is reported unless every page passes checks.
    [[nodiscard]] TranslationResult translate(
        std::uint32_t logicalAddress,
        AccessType access,
        Privilege privilege,
        std::uint32_t byteCount = 1) const;

    static std::uint16_t decodeBigEndian16(
        const std::uint8_t* bytes) noexcept;
    static std::uint32_t decodeBigEndian32(
        const std::uint8_t* bytes) noexcept;

private:
    [[nodiscard]] TranslationResult translateSingle(
        std::uint32_t logicalAddress,
        AccessType access,
        Privilege privilege) const;

    PhysicalMemory* memory_;
    std::uint16_t tc_ = 0;
    std::uint32_t srp_ = 0;
    std::uint32_t urp_ = 0;
    std::uint32_t itt0_ = 0;
    std::uint32_t itt1_ = 0;
    std::uint32_t dtt0_ = 0;
    std::uint32_t dtt1_ = 0;
};

}  // namespace m68040

#endif  // M68040_MMU_HPP
