#ifndef PIC32MZ_SBA_ISOLATION_HPP
#define PIC32MZ_SBA_ISOLATION_HPP

#include <array>
#include <cstddef>
#include <cstdint>
#include <string_view>

namespace pic32mz::sba {

inline constexpr std::size_t kGroupCount = 4;
inline constexpr std::size_t kRegionCount = 8;
inline constexpr std::size_t kForegroundRegionCount = 7;
inline constexpr std::size_t kInitiatorIdCount = 256;
inline constexpr std::size_t kHardwareTargetCount = 14;

inline constexpr uint32_t kU32MaxAddress = UINT32_MAX;
inline constexpr uint64_t kU32AddressSpaceBytes = UINT64_C(1) << 32;
inline constexpr uint32_t kMinimumRegionBytes = 512;
inline constexpr uint8_t kMaximumSizeCode = 15;

inline constexpr uint32_t kRegionSizeMask = 0x0000000Fu;
inline constexpr uint32_t kRegionLockBit = UINT32_C(1) << 4;
inline constexpr uint32_t kRegionBaseMask = 0xFFFFFE00u;

inline constexpr uint32_t kElogMultiBit = UINT32_C(1) << 31;
inline constexpr uint32_t kElogInitiatorShift = 8;
inline constexpr uint32_t kElogInitiatorMask = 0x0000FF00u;
inline constexpr uint32_t kElogCodeMask = 0x0000000Fu;
inline constexpr uint32_t kEconErrorResponseBit = UINT32_C(1) << 24;
inline constexpr uint32_t kCfgConPgLockBit = UINT32_C(1) << 11;

enum class Group : uint8_t {
    Group0 = 0,
    Group1 = 1,
    Group2 = 2,
    Group3 = 3,
};

constexpr uint8_t groupMaskBit(Group group) noexcept {
    return static_cast<uint8_t>(UINT8_C(1) << static_cast<unsigned>(group));
}

constexpr bool isValidGroupValue(uint8_t value) noexcept {
    return value < kGroupCount;
}

enum class AccessKind : uint8_t {
    Read = 0,
    Write = 1,
};

enum class Status : uint8_t {
    Ok = 0,
    Denied,
    InvalidTarget,
    InvalidRegionIndex,
    InvalidGroup,
    InvalidMask,
    InvalidSizeCode,
    RegionAlignment,
    AddressWrap,
    RegionOverlap,
    CrossRegionBoundary,
    InvalidLength,
    Locked,
    InvalidRegister,
};

std::string_view statusName(Status status) noexcept;

enum class FaultCode : uint8_t {
    None = 0,
    PermissionDenied = 1,
    CrossRegionBoundary = 2,
    AddressWrap = 3,
    InvalidLength = 4,
};

using InitiatorId = uint8_t;

struct Transaction {
    InitiatorId initiator_id = 0;
    uint32_t address = 0;
    uint32_t length = 1;
    AccessKind access = AccessKind::Read;
    uint8_t self_reported_group = 0xFF;
};

struct RegionConfig {
    uint32_t base = 0;
    uint8_t size_code = 0;
    uint8_t read_groups = 0;
    uint8_t write_groups = 0;
    bool locked = false;
};

using RegionSet = std::array<RegionConfig, kRegionCount>;

constexpr uint32_t decodeSizeCode(uint8_t size_code) noexcept {
    if (size_code == 0) {
        return 0;
    }
    return UINT32_C(1) << static_cast<unsigned>(size_code + 9);
}

constexpr uint32_t sizeFormulaForCode(uint8_t size_code) noexcept {
    return UINT32_C(1) << static_cast<unsigned>(size_code + 9);
}

constexpr bool regionEnabled(const RegionConfig& region) noexcept {
    return region.size_code != 0;
}

inline RegionConfig makeRegionConfig(uint32_t base, uint8_t size_code,
                                     uint8_t read_groups,
                                     uint8_t write_groups,
                                     bool locked = false) noexcept {
    return RegionConfig{base, size_code, read_groups, write_groups, locked};
}

enum class RegisterId : uint8_t {
    Region0 = 0,
    Region1 = 1,
    Region2 = 2,
    Region3 = 3,
    Region4 = 4,
    Region5 = 5,
    Region6 = 6,
    Region7 = 7,
    Read0 = 8,
    Read1 = 9,
    Read2 = 10,
    Read3 = 11,
    Read4 = 12,
    Read5 = 13,
    Read6 = 14,
    Read7 = 15,
    Write0 = 16,
    Write1 = 17,
    Write2 = 18,
    Write3 = 19,
    Write4 = 20,
    Write5 = 21,
    Write6 = 22,
    Write7 = 23,
    ErrorLog1 = 24,
    ErrorLog2 = 25,
    ErrorControl = 26,
    SingleErrorClear = 27,
    MultipleErrorClear = 28,
};

inline constexpr std::size_t kRegisterWordCount = 32;
inline constexpr std::size_t kRegisterImageBytes =
    kRegisterWordCount * sizeof(uint32_t);

uint32_t loadLittleEndian32(const uint8_t* data) noexcept;
void storeLittleEndian32(uint8_t* data, uint32_t value) noexcept;

struct RegionRegisterFields {
    uint32_t base = 0;
    uint8_t size_code = 0;
    bool locked = false;
};

RegionRegisterFields decodeRegionRegister(uint32_t word) noexcept;
uint32_t encodeRegionRegister(const RegionConfig& region) noexcept;
uint32_t encodePermissionRegister(uint8_t group_mask) noexcept;

struct FaultRecord {
    bool latched = false;
    bool multiple = false;
    InitiatorId initiator_id = 0;
    uint32_t address = 0;
    uint8_t code = static_cast<uint8_t>(FaultCode::None);
    uint8_t region_index = 0;
    AccessKind access = AccessKind::Read;
    uint32_t occurrence_count = 0;
};

struct Verdict {
    bool allowed = false;
    Status status = Status::Denied;
    uint8_t resolved_group = 0;
    uint8_t region_index = 0;
    uint32_t base = 0;
    uint32_t size = 0;
};

class CfgPg {
public:
    CfgPg() noexcept;

    Group groupFor(InitiatorId initiator_id) const noexcept;
    uint8_t groupValueFor(InitiatorId initiator_id) const noexcept;

    Status mapInitiator(InitiatorId initiator_id, Group group) noexcept;
    Status mapInitiatorValue(InitiatorId initiator_id, uint8_t group_value) noexcept;

    bool pgLocked() const noexcept;
    Status lockPg() noexcept;
    uint32_t cfgconWord() const noexcept;
    uint32_t cfgpgWord() const noexcept;
    Status writeCfgconWord(uint32_t word) noexcept;
    Status writeCfgpgWord(uint32_t word) noexcept;

    const std::array<uint8_t, kInitiatorIdCount>& groupTable() const noexcept;
    void reset() noexcept;

private:
    std::array<uint8_t, kInitiatorIdCount> groups_{};
    bool pg_locked_ = false;
};

class SbaTarget {
public:
    SbaTarget(uint8_t target_id = 0) noexcept;

    uint8_t targetId() const noexcept;
    void reset() noexcept;

    Status loadRegions(const RegionSet& requested) noexcept;
    Status configureRegion(uint8_t region_index,
                           const RegionConfig& region) noexcept;
    Status setPermissionMasks(uint8_t region_index,
                              uint8_t read_groups,
                              uint8_t write_groups) noexcept;
    Status lockRegion(uint8_t region_index) noexcept;

    const RegionConfig& region(uint8_t region_index) const noexcept;
    const RegionSet& regions() const noexcept;

    uint32_t readRegister32(RegisterId register_id) const noexcept;
    Status writeRegister32(RegisterId register_id, uint32_t value) noexcept;
    const std::array<uint8_t, kRegisterImageBytes>& registerImage() const noexcept;

    uint32_t elog1() const noexcept;
    uint32_t elog2() const noexcept;
    uint32_t econ() const noexcept;
    Status writeErrorControl(uint32_t word) noexcept;

    const FaultRecord& firstFault() const noexcept;
    bool faultLatched() const noexcept;
    bool multipleErrors() const noexcept;
    void clearFault() noexcept;
    Status clearSingleError() noexcept;
    Status clearMultipleError() noexcept;

    Verdict evaluate(const CfgPg& groups, const Transaction& transaction) const noexcept;

    Verdict check(const CfgPg& groups, const Transaction& transaction) noexcept;

private:
    uint8_t target_id_;
    RegionSet regions_{};
    FaultRecord fault_{};
    uint32_t econ_ = 0;
    std::array<uint8_t, kRegisterImageBytes> register_image_{};

    void refreshRegisterImage() noexcept;
    void clearFaultState() noexcept;
    void recordDenial(const Transaction& transaction, const Verdict& verdict) noexcept;
};

class SbaArbiter {
public:
    explicit SbaArbiter(std::size_t target_count = kHardwareTargetCount);

    CfgPg& cfgpg() noexcept;
    const CfgPg& cfgpg() const noexcept;
    std::size_t targetCount() const noexcept;
    bool hasTarget(uint8_t target_id) const noexcept;
    SbaTarget& target(uint8_t target_id);
    const SbaTarget& target(uint8_t target_id) const;

    Status loadRegions(uint8_t target_id, const RegionSet& regions) noexcept;
    Verdict check(uint8_t target_id, const Transaction& transaction) noexcept;
    Verdict admit(uint8_t target_id, const Transaction& transaction) noexcept;

    void reset() noexcept;

private:
    CfgPg cfgpg_{};
    std::array<SbaTarget, kHardwareTargetCount> targets_{};
    std::size_t target_count_ = kHardwareTargetCount;
};

}  // namespace pic32mz::sba

#endif  // PIC32MZ_SBA_ISOLATION_HPP
