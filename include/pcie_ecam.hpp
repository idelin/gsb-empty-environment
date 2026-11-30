#ifndef PCIE_ECAM_HPP
#define PCIE_ECAM_HPP

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <map>
#include <memory>
#include <stdexcept>
#include <utility>
#include <vector>

namespace pcie {

using U8 = std::uint8_t;
using U16 = std::uint16_t;
using U32 = std::uint32_t;
using U64 = std::uint64_t;

inline constexpr U32 kConfigSpaceSize = 0x1000U;
inline constexpr U32 kEcamFunctionStride = 0x1000U;
inline constexpr U32 kEcamDeviceStride = 0x8000U;
inline constexpr U64 kEcamBusStride = 0x100000ULL;
inline constexpr U64 kEcamRegionSize = 0x10000000ULL;
inline constexpr U64 kBridgeWindowGranularity = 0x100000ULL;
inline constexpr U64 kIoWindowGranularity = 0x1000ULL;
inline constexpr U64 kFourGiB = 0x100000000ULL;

inline constexpr U16 kCommandIoEnable = 0x0001U;
inline constexpr U16 kCommandMemoryEnable = 0x0002U;
inline constexpr U16 kCommandBusMasterEnable = 0x0004U;
inline constexpr U16 kCommandWritableMask = 0x077FU;
inline constexpr U16 kStatusRw1cMask = 0xF900U;

inline const char* libraryVersion() noexcept
{
    return "1.0.0";
}

enum class Status : U8 {
    Ok = 0,
    InvalidArgument,
    MisalignedAccess,
    AccessOutOfRange,
    UnknownBdf,
    InvalidBarSlot,
    InvalidBarSize,
    BarSlotOccupied,
    BarSlotsExhausted,
    NotBridge,
    BusNumberExhausted,
    InvalidHostWindow,
    HostWindowOverflow32,
    ResourceExhaustedIo,
    ResourceExhaustedMmio32,
    ResourceExhaustedPrefetch,
    InvalidConfiguration,
    RouteNotFound,
    RouteBlocked,
    RouteOverlap,
    RouteBlackHole
};

inline const char* statusMessage(Status status) noexcept
{
    switch (status) {
    case Status::Ok:
        return "ok";
    case Status::InvalidArgument:
        return "invalid argument";
    case Status::MisalignedAccess:
        return "misaligned configuration access";
    case Status::AccessOutOfRange:
        return "configuration access out of range";
    case Status::UnknownBdf:
        return "unknown bus/device/function";
    case Status::InvalidBarSlot:
        return "invalid BAR slot";
    case Status::InvalidBarSize:
        return "invalid BAR size";
    case Status::BarSlotOccupied:
        return "BAR slot occupied";
    case Status::BarSlotsExhausted:
        return "not enough adjacent BAR slots";
    case Status::NotBridge:
        return "function is not a PCI-to-PCI bridge";
    case Status::BusNumberExhausted:
        return "PCI bus number space exhausted";
    case Status::InvalidHostWindow:
        return "invalid host bridge window";
    case Status::HostWindowOverflow32:
        return "32-bit host window exceeds 4 GiB";
    case Status::ResourceExhaustedIo:
        return "I/O window resource exhaustion";
    case Status::ResourceExhaustedMmio32:
        return "32-bit non-prefetchable MMIO resource exhaustion";
    case Status::ResourceExhaustedPrefetch:
        return "prefetchable MMIO resource exhaustion";
    case Status::InvalidConfiguration:
        return "invalid PCIe configuration";
    case Status::RouteNotFound:
        return "MMIO address not decoded";
    case Status::RouteBlocked:
        return "MMIO route blocked by disabled memory space";
    case Status::RouteOverlap:
        return "overlapping MMIO mapping";
    case Status::RouteBlackHole:
        return "MMIO address falls in a bridge forwarding window black hole";
    }
    return "unknown status";
}

enum class HeaderType : U8 {
    Type0 = 0x00,
    Type1 = 0x01
};

enum class BarKind : U8 {
    None = 0,
    Io,
    Mmio32,
    Mmio64
};

struct BarInfo {
    bool present = false;
    bool continuation = false;
    BarKind kind = BarKind::None;
    bool prefetchable = false;
    U64 size = 0;
    U64 address = 0;
    bool enabled = false;
};

struct ResourceRange {
    U64 base = 0;
    U64 limit = 0;

    bool empty() const noexcept { return limit <= base; }
    bool contains(U64 address) const noexcept
    {
        return address >= base && address < limit;
    }
    U64 size() const noexcept { return empty() ? 0 : limit - base; }
};

struct BridgeWindow {
    U64 base = 0;
    U64 limit = 0;
    bool active = false;

    bool contains(U64 address) const noexcept
    {
        return active && address >= base && address <= limit;
    }
    U64 endExclusive() const noexcept
    {
        return active && limit != std::numeric_limits<U64>::max() ? limit + 1U : 0U;
    }
};

struct HostBridgeConfig {
    U64 ecamBase = 0xE0000000ULL;
    U8 rootBus = 0;
    ResourceRange io{0x1000ULL, 0x10000ULL};
    ResourceRange mmio32{0x80000000ULL, 0xC0000000ULL};
    ResourceRange prefetch{0x100000000ULL, 0x4000000000ULL};
};

struct EcamAddress {
    U8 bus = 0;
    U8 device = 0;
    U8 function = 0;
    U16 reg = 0;
};

class Bus;

class Function {
public:
    Function(HeaderType type, U16 vendorId, U16 deviceId);
    ~Function();

    Function(const Function&) = delete;
    Function& operator=(const Function&) = delete;

    HeaderType headerType() const noexcept;
    bool isBridge() const noexcept { return headerType() == HeaderType::Type1; }
    bool isMultifunction() const noexcept;
    U8 functionNumber() const noexcept { return functionNumber_; }
    U16 vendorId() const noexcept;
    U16 deviceId() const noexcept;
    U8 revision() const noexcept;
    U8 classCode() const noexcept;
    U8 subclass() const noexcept;
    U8 programmingInterface() const noexcept;

    void setClassCode(U8 classCode, U8 subclass, U8 programmingInterface = 0U) noexcept;
    void setRevision(U8 revision) noexcept;
    void setSubsystemIds(U16 vendorId, U16 deviceId) noexcept;

    U16 command() const noexcept;
    U16 status() const noexcept;
    U16 secondaryStatus() const noexcept;
    void setCommand(U16 value) noexcept;
    void setCommandBits(U16 bits) noexcept;
    void clearCommandBits(U16 bits) noexcept;
    void setStatusBits(U16 bits) noexcept;
    void setSecondaryStatusBits(U16 bits) noexcept;
    bool memorySpaceEnabled() const noexcept;
    bool ioSpaceEnabled() const noexcept;
    bool busMasterEnabled() const noexcept;

    U8 primaryBus() const noexcept;
    U8 secondaryBusNumber() const noexcept;
    U8 subordinateBus() const noexcept;
    Status setBusNumbers(U8 primary, U8 secondary, U8 subordinate) noexcept;

    Status addBar(BarKind kind, U64 size, bool prefetchable = false);
    Status addBar(U8 slot, BarKind kind, U64 size, bool prefetchable = false);
    BarInfo bar(U8 slot) const noexcept;
    std::vector<BarInfo> bars() const;
    Status setBarAddress(U8 slot, U64 address) noexcept;

    Status read(U32 offset, U8 size, U32& value) const noexcept;
    Status write(U32 offset, U8 size, U32 value) noexcept;

    BridgeWindow memoryWindow() const noexcept;
    BridgeWindow prefetchWindow() const noexcept;
    BridgeWindow ioWindow() const noexcept;
    Status setMemoryWindow(ResourceRange range) noexcept;
    Status setPrefetchWindow(ResourceRange range) noexcept;
    Status setIoWindow(ResourceRange range) noexcept;

    Bus& createSecondaryBus();
    Bus* secondaryBus() noexcept;
    const Bus* secondaryBus() const noexcept;

    U8 maxBarSlots() const noexcept;

private:
    friend class Bus;
    friend class Device;
    friend class PcieTopology;

    struct BarEntry {
        BarKind kind = BarKind::None;
        bool prefetchable = false;
        U64 size = 0;
        U64 address = 0;
    };

    static bool isPowerOfTwo(U64 value) noexcept;
    static U64 alignmentMask(U64 size) noexcept;
    static U64 barFlags(const BarEntry& entry) noexcept;

    U8 read8Raw(U32 offset) const noexcept;
    U16 read16Raw(U32 offset) const noexcept;
    U32 read32Raw(U32 offset) const noexcept;
    void write8Raw(U32 offset, U8 value) noexcept;
    void write16Raw(U32 offset, U16 value) noexcept;
    void write32Raw(U32 offset, U32 value) noexcept;
    void refreshBarBytes(U8 startSlot) noexcept;
    Status writeBarSlot(U8 slot, U8 byteOffset, U8 size, U32 value) noexcept;
    U8 writeMaskForOffset(U32 offset) const noexcept;
    void setMultifunction(bool value) noexcept;

    U8 functionNumber_ = 0U;
    std::array<U8, kConfigSpaceSize> config_{};
    std::array<U8, 6> slotState_{};
    std::array<BarEntry, 6> barEntries_{};
    std::unique_ptr<Bus> secondaryBus_;
};

class Device {
public:
    explicit Device(U8 number) noexcept : number_(number) {}

    Device(const Device&) = delete;
    Device& operator=(const Device&) = delete;

    U8 number() const noexcept { return number_; }

    Function& addFunction(HeaderType type, U16 vendorId, U16 deviceId);
    Function& addFunction(U8 functionNumber, HeaderType type, U16 vendorId, U16 deviceId);
    Function* function(U8 functionNumber) noexcept;
    const Function* function(U8 functionNumber) const noexcept;
    const std::vector<std::unique_ptr<Function>>& functions() const noexcept
    {
        return functions_;
    }
    std::vector<std::unique_ptr<Function>>& functions() noexcept { return functions_; }

private:
    void updateMultifunctionBits() noexcept;

    U8 number_;
    std::vector<std::unique_ptr<Function>> functions_;
};

class Bus {
public:
    explicit Bus(U8 number) noexcept : number_(number) {}

    Bus(const Bus&) = delete;
    Bus& operator=(const Bus&) = delete;

    U8 number() const noexcept { return number_; }
    void setBusNumber(U8 number) noexcept { number_ = number; }

    Device& addDevice(U8 deviceNumber);
    Device& addDevice();
    Device* device(U8 deviceNumber) noexcept;
    const Device* device(U8 deviceNumber) const noexcept;
    const std::vector<std::unique_ptr<Device>>& devices() const noexcept { return devices_; }
    std::vector<std::unique_ptr<Device>>& devices() noexcept { return devices_; }

private:
    U8 number_;
    std::vector<std::unique_ptr<Device>> devices_;
};

inline Function::Function(HeaderType type, U16 vendorId, U16 deviceId)
{
    config_.fill(0U);
    slotState_.fill(0U);
    write16Raw(0x00U, vendorId);
    write16Raw(0x02U, deviceId);
    write8Raw(0x0EU, static_cast<U8>(type));
    if (type == HeaderType::Type1) {
        write8Raw(0x1CU, 0x11U);
        write8Raw(0x1DU, 0x01U);
        write16Raw(0x20U, 0x0010U);
        write16Raw(0x22U, 0x0000U);
        write16Raw(0x24U, 0x0010U);
        write16Raw(0x26U, 0x0000U);
    }
}

inline Function::~Function() = default;

inline HeaderType Function::headerType() const noexcept
{
    return (read8Raw(0x0EU) & 0x7FU) == 0x01U ? HeaderType::Type1 : HeaderType::Type0;
}

inline bool Function::isMultifunction() const noexcept
{
    return (read8Raw(0x0EU) & 0x80U) != 0U;
}

inline U16 Function::vendorId() const noexcept { return read16Raw(0x00U); }
inline U16 Function::deviceId() const noexcept { return read16Raw(0x02U); }
inline U8 Function::revision() const noexcept { return read8Raw(0x08U); }
inline U8 Function::classCode() const noexcept { return read8Raw(0x0BU); }
inline U8 Function::subclass() const noexcept { return read8Raw(0x0AU); }
inline U8 Function::programmingInterface() const noexcept { return read8Raw(0x09U); }

inline void Function::setClassCode(U8 classCode, U8 subclass, U8 programmingInterface) noexcept
{
    write8Raw(0x09U, programmingInterface);
    write8Raw(0x0AU, subclass);
    write8Raw(0x0BU, classCode);
}

inline void Function::setRevision(U8 revision) noexcept { write8Raw(0x08U, revision); }

inline void Function::setSubsystemIds(U16 vendorId, U16 deviceId) noexcept
{
    if (isBridge()) {
        return;
    }
    write16Raw(0x2CU, vendorId);
    write16Raw(0x2EU, deviceId);
}

inline U16 Function::command() const noexcept { return read16Raw(0x04U); }
inline U16 Function::status() const noexcept { return read16Raw(0x06U); }
inline U16 Function::secondaryStatus() const noexcept
{
    return isBridge() ? read16Raw(0x1EU) : 0U;
}

inline void Function::setCommand(U16 value) noexcept
{
    const U16 oldValue = command();
    write16Raw(0x04U, static_cast<U16>((oldValue & static_cast<U16>(~kCommandWritableMask)) |
                                      (value & kCommandWritableMask)));
}

inline void Function::setCommandBits(U16 bits) noexcept
{
    setCommand(static_cast<U16>(command() | bits));
}

inline void Function::clearCommandBits(U16 bits) noexcept
{
    setCommand(static_cast<U16>(command() & static_cast<U16>(~bits)));
}

inline void Function::setStatusBits(U16 bits) noexcept
{
    write16Raw(0x06U, static_cast<U16>(status() | bits));
}

inline void Function::setSecondaryStatusBits(U16 bits) noexcept
{
    if (isBridge()) {
        write16Raw(0x1EU, static_cast<U16>(read16Raw(0x1EU) | bits));
    }
}

inline bool Function::memorySpaceEnabled() const noexcept
{
    return (command() & kCommandMemoryEnable) != 0U;
}

inline bool Function::ioSpaceEnabled() const noexcept
{
    return (command() & kCommandIoEnable) != 0U;
}

inline bool Function::busMasterEnabled() const noexcept
{
    return (command() & kCommandBusMasterEnable) != 0U;
}

inline U8 Function::primaryBus() const noexcept
{
    return isBridge() ? read8Raw(0x18U) : 0U;
}

inline U8 Function::secondaryBusNumber() const noexcept
{
    return isBridge() ? read8Raw(0x19U) : 0U;
}

inline U8 Function::subordinateBus() const noexcept
{
    return isBridge() ? read8Raw(0x1AU) : 0U;
}

inline Status Function::setBusNumbers(U8 primary, U8 secondary, U8 subordinate) noexcept
{
    if (!isBridge()) {
        return Status::NotBridge;
    }
    if (subordinate < secondary) {
        return Status::InvalidArgument;
    }
    write8Raw(0x18U, primary);
    write8Raw(0x19U, secondary);
    write8Raw(0x1AU, subordinate);
    return Status::Ok;
}

inline bool Function::isPowerOfTwo(U64 value) noexcept
{
    return value != 0U && (value & (value - 1U)) == 0U;
}

inline U64 Function::alignmentMask(U64 size) noexcept
{
    return ~(size - 1U);
}

inline U64 Function::barFlags(const BarEntry& entry) noexcept
{
    if (entry.kind == BarKind::Io) {
        return 0x1ULL;
    }
    U64 flags = 0U;
    if (entry.kind == BarKind::Mmio64) {
        flags |= 0x4ULL;
    }
    if (entry.prefetchable) {
        flags |= 0x8ULL;
    }
    return flags;
}

inline U8 Function::maxBarSlots() const noexcept
{
    return isBridge() ? 2U : 6U;
}

inline U8 Function::read8Raw(U32 offset) const noexcept
{
    return config_[static_cast<std::size_t>(offset)];
}

inline U16 Function::read16Raw(U32 offset) const noexcept
{
    const std::size_t index = static_cast<std::size_t>(offset);
    return static_cast<U16>(static_cast<U16>(config_[index]) |
                            static_cast<U16>(static_cast<U16>(config_[index + 1U]) << 8U));
}

inline U32 Function::read32Raw(U32 offset) const noexcept
{
    const std::size_t index = static_cast<std::size_t>(offset);
    U32 value = 0U;
    for (U32 byteIndex = 0U; byteIndex < 4U; ++byteIndex) {
        value |= static_cast<U32>(config_[index + static_cast<std::size_t>(byteIndex)])
                 << static_cast<unsigned>(byteIndex * 8U);
    }
    return value;
}

inline void Function::write8Raw(U32 offset, U8 value) noexcept
{
    config_[static_cast<std::size_t>(offset)] = value;
}

inline void Function::write16Raw(U32 offset, U16 value) noexcept
{
    write8Raw(offset, static_cast<U8>(value & 0xFFU));
    write8Raw(offset + 1U, static_cast<U8>((value >> 8U) & 0xFFU));
}

inline void Function::write32Raw(U32 offset, U32 value) noexcept
{
    for (U32 byteIndex = 0U; byteIndex < 4U; ++byteIndex) {
        write8Raw(offset + byteIndex,
                  static_cast<U8>((value >> static_cast<unsigned>(byteIndex * 8U)) & 0xFFU));
    }
}

inline void Function::setMultifunction(bool value) noexcept
{
    const U8 current = read8Raw(0x0EU);
    write8Raw(0x0EU, static_cast<U8>(value ? (current | 0x80U) : (current & 0x7FU)));
}

inline Status Function::addBar(BarKind kind, U64 size, bool prefetchable)
{
    if (kind == BarKind::None) {
        return Status::InvalidArgument;
    }
    const U8 slots = kind == BarKind::Mmio64 ? 2U : 1U;
    const U8 maxSlots = maxBarSlots();
    if (size == 0U || !isPowerOfTwo(size)) {
        return Status::InvalidBarSize;
    }
    if (kind == BarKind::Io && size < 4U) {
        return Status::InvalidBarSize;
    }
    if ((kind == BarKind::Mmio32 || kind == BarKind::Mmio64) && size < 16U) {
        return Status::InvalidBarSize;
    }
    if (kind == BarKind::Mmio32 && size > 0x80000000ULL) {
        return Status::InvalidBarSize;
    }
    if (kind == BarKind::Io && prefetchable) {
        return Status::InvalidArgument;
    }
    if (kind == BarKind::Io || kind == BarKind::Mmio32) {
        if (size > kFourGiB) {
            return Status::InvalidBarSize;
        }
    }

    for (U8 slot = 0U; slot <= static_cast<U8>(maxSlots - slots); ++slot) {
        bool free = true;
        for (U8 index = 0U; index < slots; ++index) {
            if (slotState_[static_cast<std::size_t>(slot + index)] != 0U) {
                free = false;
                break;
            }
        }
        if (free) {
            return addBar(slot, kind, size, prefetchable);
        }
    }
    return Status::BarSlotsExhausted;
}

inline Status Function::addBar(U8 slot, BarKind kind, U64 size, bool prefetchable)
{
    if (kind == BarKind::None) {
        return Status::InvalidArgument;
    }
    const U8 maxSlots = maxBarSlots();
    const U8 slots = kind == BarKind::Mmio64 ? 2U : 1U;
    if (slot >= maxSlots || static_cast<U8>(slot + slots) > maxSlots) {
        return Status::InvalidBarSlot;
    }
    if (size == 0U || !isPowerOfTwo(size)) {
        return Status::InvalidBarSize;
    }
    if (kind == BarKind::Io && size < 4U) {
        return Status::InvalidBarSize;
    }
    if ((kind == BarKind::Mmio32 || kind == BarKind::Mmio64) && size < 16U) {
        return Status::InvalidBarSize;
    }
    if (kind == BarKind::Mmio32 && size > 0x80000000ULL) {
        return Status::InvalidBarSize;
    }
    if (kind == BarKind::Io && prefetchable) {
        return Status::InvalidArgument;
    }
    if (kind == BarKind::Io && size > kFourGiB) {
        return Status::InvalidBarSize;
    }
    for (U8 index = 0U; index < slots; ++index) {
        if (slotState_[static_cast<std::size_t>(slot + index)] != 0U) {
            return Status::BarSlotOccupied;
        }
    }

    BarEntry entry;
    entry.kind = kind;
    entry.prefetchable = prefetchable;
    entry.size = size;
    entry.address = 0U;
    barEntries_[static_cast<std::size_t>(slot)] = entry;
    slotState_[static_cast<std::size_t>(slot)] = 1U;
    if (slots == 2U) {
        slotState_[static_cast<std::size_t>(slot + 1U)] = 2U;
    }
    refreshBarBytes(slot);
    return Status::Ok;
}

inline BarInfo Function::bar(U8 slot) const noexcept
{
    BarInfo info;
    if (slot >= 6U) {
        return info;
    }
    const U8 state = slotState_[static_cast<std::size_t>(slot)];
    if (state == 0U) {
        return info;
    }

    U8 startSlot = slot;
    if (state == 2U) {
        if (slot == 0U) {
            return info;
        }
        startSlot = static_cast<U8>(slot - 1U);
        info.continuation = true;
    }
    const BarEntry& entry = barEntries_[static_cast<std::size_t>(startSlot)];
    info.present = true;
    info.kind = entry.kind;
    info.prefetchable = entry.prefetchable;
    info.size = entry.size;
    info.address = entry.address;
    info.enabled = entry.kind == BarKind::Io ? ioSpaceEnabled() : memorySpaceEnabled();
    return info;
}

inline std::vector<BarInfo> Function::bars() const
{
    std::vector<BarInfo> result;
    const U8 maxSlots = maxBarSlots();
    for (U8 slot = 0U; slot < maxSlots; ++slot) {
        const BarInfo info = bar(slot);
        if (info.present && !info.continuation) {
            result.push_back(info);
        }
    }
    return result;
}

inline Status Function::setBarAddress(U8 slot, U64 address) noexcept
{
    if (slot >= maxBarSlots() || slotState_[static_cast<std::size_t>(slot)] != 1U) {
        return Status::InvalidBarSlot;
    }
    BarEntry& entry = barEntries_[static_cast<std::size_t>(slot)];
    if ((address & (entry.size - 1U)) != 0U) {
        return Status::MisalignedAccess;
    }
    if (entry.kind == BarKind::Io || entry.kind == BarKind::Mmio32) {
        const U64 maxAddress = std::numeric_limits<U32>::max();
        if (address > maxAddress || (entry.size - 1U) > (maxAddress - address)) {
            return Status::InvalidArgument;
        }
        entry.address = address & 0xFFFFFFFFULL;
    } else {
        if (entry.size > (std::numeric_limits<U64>::max() - address)) {
            return Status::InvalidArgument;
        }
        entry.address = address;
    }
    refreshBarBytes(slot);
    return Status::Ok;
}

inline void Function::refreshBarBytes(U8 startSlot) noexcept
{
    const BarEntry& entry = barEntries_[static_cast<std::size_t>(startSlot)];
    const U32 lowValue = static_cast<U32>(barFlags(entry)) |
                         static_cast<U32>(entry.address & 0xFFFFFFFFULL);
    write32Raw(0x10U + static_cast<U32>(startSlot) * 4U, lowValue);
    if (entry.kind == BarKind::Mmio64) {
        write32Raw(0x14U + static_cast<U32>(startSlot) * 4U,
                   static_cast<U32>((entry.address >> 32U) & 0xFFFFFFFFULL));
    }
}

inline Status Function::writeBarSlot(U8 slot, U8 byteOffset, U8 size, U32 value) noexcept
{
    const U8 state = slotState_[static_cast<std::size_t>(slot)];
    if (state == 0U) {
        return Status::Ok;
    }

    const unsigned shift = static_cast<unsigned>(byteOffset) * 8U;
    U32 byteMask = 0U;
    if (size == 4U) {
        byteMask = 0xFFFFFFFFU;
    } else {
        byteMask = (static_cast<U32>(1U) << static_cast<unsigned>(size) * 8U) - 1U;
    }
    byteMask <<= shift;
    const U32 shiftedValue = value << shift;

    if (state == 1U) {
        BarEntry& entry = barEntries_[static_cast<std::size_t>(slot)];
        const U32 lowMask = static_cast<U32>(alignmentMask(entry.size) & 0xFFFFFFFFULL);
        const U32 oldValue = static_cast<U32>(barFlags(entry)) |
                             static_cast<U32>(entry.address & 0xFFFFFFFFULL);
        const U32 newValue = (oldValue & static_cast<U32>(~byteMask)) |
                             (shiftedValue & byteMask);
        entry.address = (entry.address & 0xFFFFFFFF00000000ULL) |
                        static_cast<U64>(newValue & lowMask);
        refreshBarBytes(slot);
        return Status::Ok;
    }

    if (slot == 0U) {
        return Status::InvalidBarSlot;
    }
    const U8 startSlot = static_cast<U8>(slot - 1U);
    BarEntry& owner = barEntries_[static_cast<std::size_t>(startSlot)];
    if (owner.kind != BarKind::Mmio64) {
        return Status::InvalidBarSlot;
    }
    const U32 highMask = static_cast<U32>(alignmentMask(owner.size) >> 32U);
    const U32 oldHigh = static_cast<U32>((owner.address >> 32U) & 0xFFFFFFFFULL);
    const U32 newHigh = (oldHigh & static_cast<U32>(~byteMask)) | (shiftedValue & byteMask);
    owner.address = (owner.address & 0xFFFFFFFFULL) |
                    (static_cast<U64>(newHigh & highMask) << 32U);
    refreshBarBytes(startSlot);
    return Status::Ok;
}

inline U8 Function::writeMaskForOffset(U32 offset) const noexcept
{
    switch (offset) {
    case 0x04U:
        return 0x7FU;
    case 0x05U:
        return 0x07U;
    case 0x0CU:
    case 0x0DU:
        return 0xFFU;
    case 0x0FU:
        return 0x80U;
    case 0x3CU:
        return 0xFFU;
    default:
        break;
    }

    if (isBridge()) {
        if (offset >= 0x18U && offset <= 0x1BU) {
            return 0xFFU;
        }
        if (offset == 0x1CU || offset == 0x1DU) {
            return 0xF0U;
        }
        if ((offset >= 0x20U && offset <= 0x27U)) {
            return (offset % 2U == 0U) ? 0xF0U : 0xFFU;
        }
        if (offset >= 0x28U && offset <= 0x2FU) {
            return 0xFFU;
        }
        if (offset >= 0x30U && offset <= 0x33U) {
            return 0xFFU;
        }
        if (offset == 0x38U) {
            return 0xFEU;
        }
        if (offset == 0x39U || offset == 0x3AU || offset == 0x3BU) {
            return 0xFFU;
        }
        if (offset == 0x3EU || offset == 0x3FU) {
            return 0xFFU;
        }
    } else {
        if (offset == 0x30U) {
            return 0xFEU;
        }
        if (offset == 0x31U || offset == 0x32U || offset == 0x33U) {
            return 0xFFU;
        }
    }
    return offset >= 0x40U ? 0xFFU : 0x00U;
}

inline Status Function::read(U32 offset, U8 size, U32& value) const noexcept
{
    if (size != 1U && size != 2U && size != 4U) {
        return Status::InvalidArgument;
    }
    if ((offset % static_cast<U32>(size)) != 0U) {
        return Status::MisalignedAccess;
    }
    if (offset >= kConfigSpaceSize ||
        static_cast<U64>(offset) + static_cast<U64>(size) > static_cast<U64>(kConfigSpaceSize)) {
        return Status::AccessOutOfRange;
    }

    U32 result = 0U;
    for (U8 index = 0U; index < size; ++index) {
        result |= static_cast<U32>(read8Raw(offset + static_cast<U32>(index)))
                  << static_cast<unsigned>(index) * 8U;
    }
    value = result;
    return Status::Ok;
}

inline Status Function::write(U32 offset, U8 size, U32 value) noexcept
{
    if (size != 1U && size != 2U && size != 4U) {
        return Status::InvalidArgument;
    }
    if ((offset % static_cast<U32>(size)) != 0U) {
        return Status::MisalignedAccess;
    }
    if (offset >= kConfigSpaceSize ||
        static_cast<U64>(offset) + static_cast<U64>(size) > static_cast<U64>(kConfigSpaceSize)) {
        return Status::AccessOutOfRange;
    }

    const U32 barStart = 0x10U;
    const U32 barEnd = barStart + static_cast<U32>(maxBarSlots()) * 4U;
    if (offset >= barStart && offset < barEnd) {
        if (offset + static_cast<U32>(size) > barEnd) {
            return Status::AccessOutOfRange;
        }
        const U32 relative = offset - barStart;
        const U8 slot = static_cast<U8>(relative / 4U);
        const U8 byteOffset = static_cast<U8>(relative % 4U);
        if (static_cast<U32>(byteOffset) + static_cast<U32>(size) > 4U) {
            return Status::MisalignedAccess;
        }
        return writeBarSlot(slot, byteOffset, size, value);
    }

    for (U8 index = 0U; index < size; ++index) {
        const U32 byteOffset = offset + static_cast<U32>(index);
        const U8 valueByte =
            static_cast<U8>((value >> static_cast<unsigned>(index) * 8U) & 0xFFU);
        if (byteOffset == 0x07U || (isBridge() && byteOffset == 0x1FU)) {
            const U8 oldValue = read8Raw(byteOffset);
            const U8 clearMask = static_cast<U8>(valueByte & 0xF9U);
            write8Raw(byteOffset, static_cast<U8>(oldValue & static_cast<U8>(~clearMask)));
            continue;
        }
        const U8 mask = writeMaskForOffset(byteOffset);
        const U8 oldValue = read8Raw(byteOffset);
        write8Raw(byteOffset,
                  static_cast<U8>((oldValue & static_cast<U8>(~mask)) | (valueByte & mask)));
    }
    return Status::Ok;
}

inline BridgeWindow Function::memoryWindow() const noexcept
{
    BridgeWindow window;
    if (!isBridge()) {
        return window;
    }
    const U64 lowBase = static_cast<U64>(read16Raw(0x20U) & 0xFFF0U);
    const U64 lowLimit = static_cast<U64>(read16Raw(0x22U) & 0xFFF0U);
    window.base = lowBase << 16U;
    window.limit = (lowLimit << 16U) | 0xFFFFFULL;
    window.active = window.limit >= window.base;
    return window;
}

inline BridgeWindow Function::prefetchWindow() const noexcept
{
    BridgeWindow window;
    if (!isBridge()) {
        return window;
    }
    const U64 lowBase = static_cast<U64>(read16Raw(0x24U) & 0xFFF0U);
    const U64 highBase = static_cast<U64>(read16Raw(0x28U));
    const U64 lowLimit = static_cast<U64>(read16Raw(0x26U) & 0xFFF0U);
    const U64 highLimit = static_cast<U64>(read16Raw(0x2CU));
    window.base = (highBase << 32U) | (lowBase << 16U);
    window.limit = (highLimit << 32U) | (lowLimit << 16U) | 0xFFFFFULL;
    window.active = window.limit >= window.base;
    return window;
}

inline BridgeWindow Function::ioWindow() const noexcept
{
    BridgeWindow window;
    if (!isBridge()) {
        return window;
    }
    const U64 lowBase = static_cast<U64>(read8Raw(0x1CU) & 0xF0U);
    const U64 highBase = static_cast<U64>(read16Raw(0x30U));
    const U64 lowLimit = static_cast<U64>(read8Raw(0x1DU) & 0xF0U);
    const U64 highLimit = static_cast<U64>(read16Raw(0x32U));
    window.base = (highBase << 16U) | (lowBase << 8U);
    window.limit = (highLimit << 16U) | (lowLimit << 8U) | 0xFFFULL;
    window.active = window.limit >= window.base;
    return window;
}

inline Status Function::setMemoryWindow(ResourceRange range) noexcept
{
    if (!isBridge()) {
        return Status::NotBridge;
    }
    if (range.empty()) {
        write16Raw(0x20U, 0x0010U);
        write16Raw(0x22U, 0x0000U);
        return Status::Ok;
    }
    if ((range.base % kBridgeWindowGranularity) != 0U ||
        (range.limit % kBridgeWindowGranularity) != 0U ||
        range.limit > kFourGiB) {
        return Status::InvalidArgument;
    }
    write16Raw(0x20U, static_cast<U16>((range.base >> 16U) & 0xFFF0ULL));
    write16Raw(0x22U, static_cast<U16>(((range.limit - 1U) >> 16U) & 0xFFF0ULL));
    return Status::Ok;
}

inline Status Function::setPrefetchWindow(ResourceRange range) noexcept
{
    if (!isBridge()) {
        return Status::NotBridge;
    }
    if (range.empty()) {
        write16Raw(0x24U, 0x0010U);
        write16Raw(0x26U, 0x0000U);
        write16Raw(0x28U, 0x0000U);
        write16Raw(0x2CU, 0x0000U);
        return Status::Ok;
    }
    if ((range.base % kBridgeWindowGranularity) != 0U ||
        (range.limit % kBridgeWindowGranularity) != 0U) {
        return Status::InvalidArgument;
    }
    write16Raw(0x24U, static_cast<U16>((range.base >> 16U) & 0xFFF0ULL));
    write16Raw(0x26U, static_cast<U16>(((range.limit - 1U) >> 16U) & 0xFFF0ULL));
    write16Raw(0x28U, static_cast<U16>((range.base >> 32U) & 0xFFFFULL));
    write16Raw(0x2CU, static_cast<U16>(((range.limit - 1U) >> 32U) & 0xFFFFULL));
    return Status::Ok;
}

inline Status Function::setIoWindow(ResourceRange range) noexcept
{
    if (!isBridge()) {
        return Status::NotBridge;
    }
    if (range.empty()) {
        write8Raw(0x1CU, 0x11U);
        write8Raw(0x1DU, 0x01U);
        write16Raw(0x30U, 0x0000U);
        write16Raw(0x32U, 0x0000U);
        return Status::Ok;
    }
    if ((range.base % kIoWindowGranularity) != 0U ||
        (range.limit % kIoWindowGranularity) != 0U ||
        range.limit > kFourGiB) {
        return Status::InvalidArgument;
    }
    write8Raw(0x1CU, static_cast<U8>(((range.base >> 8U) & 0xF0ULL) | 0x1ULL));
    write8Raw(0x1DU, static_cast<U8>((((range.limit - 1U) >> 8U) & 0xF0ULL) | 0x1ULL));
    write16Raw(0x30U, static_cast<U16>((range.base >> 16U) & 0xFFFFULL));
    write16Raw(0x32U, static_cast<U16>(((range.limit - 1U) >> 16U) & 0xFFFFULL));
    return Status::Ok;
}

inline Function& Device::addFunction(HeaderType type, U16 vendorId, U16 deviceId)
{
    for (U8 functionNumber = 0U; functionNumber < 8U; ++functionNumber) {
        if (function(functionNumber) == nullptr) {
            return addFunction(functionNumber, type, vendorId, deviceId);
        }
    }
    throw std::length_error("too many PCI functions on device");
}

inline Function& Device::addFunction(U8 functionNumber, HeaderType type, U16 vendorId, U16 deviceId)
{
    if (functionNumber >= 8U) {
        throw std::out_of_range("PCI function number out of range");
    }
    if (function(functionNumber) != nullptr) {
        throw std::invalid_argument("duplicate PCI function number");
    }
    functions_.push_back(std::make_unique<Function>(type, vendorId, deviceId));
    functions_.back()->functionNumber_ = functionNumber;
    updateMultifunctionBits();
    return *functions_.back();
}

inline Function* Device::function(U8 functionNumber) noexcept
{
    for (const auto& entry : functions_) {
        if (entry->functionNumber() == functionNumber) {
            return entry.get();
        }
    }
    return nullptr;
}

inline const Function* Device::function(U8 functionNumber) const noexcept
{
    for (const auto& entry : functions_) {
        if (entry->functionNumber() == functionNumber) {
            return entry.get();
        }
    }
    return nullptr;
}

inline void Device::updateMultifunctionBits() noexcept
{
    const bool multifunction = functions_.size() > 1U;
    for (const auto& entry : functions_) {
        entry->setMultifunction(multifunction);
    }
}

inline Device& Bus::addDevice(U8 deviceNumber)
{
    if (deviceNumber >= 32U) {
        throw std::out_of_range("PCI device number out of range");
    }
    if (device(deviceNumber) != nullptr) {
        throw std::invalid_argument("duplicate PCI device number");
    }
    devices_.push_back(std::make_unique<Device>(deviceNumber));
    return *devices_.back();
}

inline Device& Bus::addDevice()
{
    for (U8 deviceNumber = 0U; deviceNumber < 32U; ++deviceNumber) {
        if (device(deviceNumber) == nullptr) {
            return addDevice(deviceNumber);
        }
    }
    throw std::length_error("too many PCI devices on bus");
}

inline Device* Bus::device(U8 deviceNumber) noexcept
{
    for (const auto& entry : devices_) {
        if (entry->number() == deviceNumber) {
            return entry.get();
        }
    }
    return nullptr;
}

inline const Device* Bus::device(U8 deviceNumber) const noexcept
{
    for (const auto& entry : devices_) {
        if (entry->number() == deviceNumber) {
            return entry.get();
        }
    }
    return nullptr;
}

inline Bus& Function::createSecondaryBus()
{
    if (!isBridge()) {
        throw std::logic_error("only PCI-to-PCI bridges have a secondary bus");
    }
    if (!secondaryBus_) {
        secondaryBus_ = std::make_unique<Bus>(0U);
    }
    return *secondaryBus_;
}

inline Bus* Function::secondaryBus() noexcept { return secondaryBus_.get(); }
inline const Bus* Function::secondaryBus() const noexcept { return secondaryBus_.get(); }

namespace detail {

enum class Pool : U8 {
    Io = 0,
    Mmio32 = 1,
    Prefetch = 2
};

inline constexpr std::size_t kPoolCount = 3U;

inline std::size_t poolIndex(Pool pool) noexcept { return static_cast<std::size_t>(pool); }

inline U64 poolGranularity(Pool pool) noexcept
{
    return pool == Pool::Io ? kIoWindowGranularity : kBridgeWindowGranularity;
}

inline Status poolExhaustion(Pool pool) noexcept
{
    switch (pool) {
    case Pool::Io:
        return Status::ResourceExhaustedIo;
    case Pool::Mmio32:
        return Status::ResourceExhaustedMmio32;
    case Pool::Prefetch:
        return Status::ResourceExhaustedPrefetch;
    }
    return Status::ResourceExhaustedMmio32;
}

inline bool checkedAlignUp(U64 value, U64 alignment, U64& result) noexcept
{
    if (alignment == 0U || (alignment & (alignment - 1U)) != 0U) {
        return false;
    }
    if (value > std::numeric_limits<U64>::max() - (alignment - 1U)) {
        return false;
    }
    result = (value + alignment - 1U) & ~(alignment - 1U);
    return true;
}

inline bool checkedAdd(U64 left, U64 right, U64& result) noexcept
{
    if (left > std::numeric_limits<U64>::max() - right) {
        return false;
    }
    result = left + right;
    return true;
}

struct DemandItem {
    enum class Type : U8 {
        Bar,
        BridgeWindow
    };

    Type type = Type::Bar;
    Pool pool = Pool::Mmio32;
    Function* function = nullptr;
    U8 slot = 0U;
    U64 size = 0U;
    U64 alignment = 0U;
    U64 maxEnd = 0U;
    const Bus* childBus = nullptr;
    U64 order = 0U;
};

struct BusDemand {
    std::array<std::vector<DemandItem>, kPoolCount> items{};
    std::array<U64, kPoolCount> used{};
    std::array<U64, kPoolCount> maxAlignment{};
};

struct BarPlacement {
    Function* function = nullptr;
    U8 slot = 0U;
    U64 address = 0U;
};

struct BridgePlacement {
    Function* bridge = nullptr;
    std::array<ResourceRange, kPoolCount> ranges{};
};

struct AllocationPlan {
    std::vector<BarPlacement> bars;
    std::vector<BridgePlacement> bridges;
};

inline Pool poolFor(const BarInfo& info) noexcept
{
    if (info.kind == BarKind::Io) {
        return Pool::Io;
    }
    return info.prefetchable ? Pool::Prefetch : Pool::Mmio32;
}

inline Status computeDemand(Bus& bus, std::map<const Bus*, BusDemand>& demands)
{
    BusDemand demand;
    U64 order = 0U;

    std::vector<Device*> devices;
    devices.reserve(bus.devices().size());
    for (const auto& entry : bus.devices()) {
        devices.push_back(entry.get());
    }
    std::sort(devices.begin(), devices.end(), [](const Device* left, const Device* right) {
        return left->number() < right->number();
    });

    for (Device* device : devices) {
        std::vector<Function*> functions;
        functions.reserve(device->functions().size());
        for (const auto& entry : device->functions()) {
            functions.push_back(entry.get());
        }
        std::sort(functions.begin(), functions.end(),
                  [](const Function* left, const Function* right) {
                      return left->functionNumber() < right->functionNumber();
                  });

        for (Function* function : functions) {
            const U8 maxSlots = function->maxBarSlots();
            for (U8 slot = 0U; slot < maxSlots; ++slot) {
                const BarInfo info = function->bar(slot);
                if (!info.present || info.continuation) {
                    continue;
                }
                DemandItem item;
                item.type = DemandItem::Type::Bar;
                item.pool = poolFor(info);
                item.function = function;
                item.slot = slot;
                item.size = info.size;
                item.alignment = info.size;
                item.order = order++;
                if (item.pool == Pool::Io) {
                    item.maxEnd = kFourGiB;
                } else if (item.pool == Pool::Mmio32) {
                    item.maxEnd = kFourGiB;
                } else if (info.kind == BarKind::Mmio32) {
                    item.maxEnd = kFourGiB;
                }
                demand.items[poolIndex(item.pool)].push_back(item);
            }

            if (function->isBridge()) {
                Bus* childBus = function->secondaryBus();
                if (childBus == nullptr) {
                    continue;
                }
                const Status childStatus = computeDemand(*childBus, demands);
                if (childStatus != Status::Ok) {
                    return childStatus;
                }
                const auto childIt = demands.find(childBus);
                if (childIt == demands.end()) {
                    return Status::InvalidConfiguration;
                }
                const BusDemand& childDemand = childIt->second;
                for (std::size_t poolValue = 0U; poolValue < kPoolCount; ++poolValue) {
                    const Pool pool = static_cast<Pool>(poolValue);
                    const U64 childUsed = childDemand.used[poolValue];
                    if (childUsed == 0U) {
                        continue;
                    }
                    const U64 granularity = poolGranularity(pool);
                    U64 windowSize = 0U;
                    if (!checkedAlignUp(childUsed, granularity, windowSize)) {
                        return poolExhaustion(pool);
                    }
                    U64 alignment = granularity;
                    if (childDemand.maxAlignment[poolValue] > alignment) {
                        alignment = childDemand.maxAlignment[poolValue];
                    }
                    if (alignment == 0U || (alignment & (alignment - 1U)) != 0U) {
                        return Status::InvalidConfiguration;
                    }
                    DemandItem item;
                    item.type = DemandItem::Type::BridgeWindow;
                    item.pool = pool;
                    item.function = function;
                    item.size = windowSize;
                    item.alignment = alignment;
                    item.childBus = childBus;
                    item.order = order++;
                    if (pool == Pool::Io || pool == Pool::Mmio32) {
                        item.maxEnd = kFourGiB;
                    }
                    demand.items[poolValue].push_back(item);
                }
            }
        }
    }

    for (std::size_t poolValue = 0U; poolValue < kPoolCount; ++poolValue) {
        auto& items = demand.items[poolValue];
        std::stable_sort(items.begin(), items.end(),
                         [](const DemandItem& left, const DemandItem& right) {
                             if (left.size != right.size) {
                                 return left.size > right.size;
                             }
                             return left.order < right.order;
                         });
        U64 cursor = 0U;
        U64 maxAlignment = poolGranularity(static_cast<Pool>(poolValue));
        for (const DemandItem& item : items) {
            U64 aligned = 0U;
            if (!checkedAlignUp(cursor, item.alignment, aligned)) {
                return Status::InvalidConfiguration;
            }
            U64 end = 0U;
            if (!checkedAdd(aligned, item.size, end)) {
                return poolExhaustion(item.pool);
            }
            if (item.alignment > maxAlignment) {
                maxAlignment = item.alignment;
            }
            cursor = end;
        }
        demand.used[poolValue] = cursor;
        demand.maxAlignment[poolValue] = maxAlignment;
    }

    demands[&bus] = std::move(demand);
    return Status::Ok;
}

inline Status allocateBus(const Bus& bus,
                          const BusDemand& demand,
                          const std::array<ResourceRange, kPoolCount>& available,
                          const std::map<const Bus*, BusDemand>& demands,
                          AllocationPlan& plan)
{
    std::map<Function*, std::size_t> bridgeIndices;
    std::vector<std::size_t> localBridges;

    for (std::size_t poolValue = 0U; poolValue < kPoolCount; ++poolValue) {
        const Pool pool = static_cast<Pool>(poolValue);
        U64 cursor = available[poolValue].base;
        const U64 limit = available[poolValue].limit;
        for (const DemandItem& item : demand.items[poolValue]) {
            U64 address = 0U;
            if (!checkedAlignUp(cursor, item.alignment, address)) {
                return Status::InvalidConfiguration;
            }
            if (address > limit || item.size > limit - address) {
                return poolExhaustion(pool);
            }
            if (item.maxEnd != 0U &&
                (address > item.maxEnd || item.size > item.maxEnd - address)) {
                return poolExhaustion(pool);
            }
            if (item.type == DemandItem::Type::Bar) {
                BarPlacement placement;
                placement.function = item.function;
                placement.slot = item.slot;
                placement.address = address;
                plan.bars.push_back(placement);
            } else {
                auto bridgeIt = bridgeIndices.find(item.function);
                if (bridgeIt == bridgeIndices.end()) {
                    BridgePlacement placement;
                    placement.bridge = item.function;
                    plan.bridges.push_back(placement);
                    bridgeIt = bridgeIndices.emplace(item.function, plan.bridges.size() - 1U).first;
                    localBridges.push_back(bridgeIt->second);
                }
                plan.bridges[bridgeIt->second].ranges[poolValue] =
                    ResourceRange{address, address + item.size};
            }
            if (!checkedAdd(address, item.size, cursor)) {
                return poolExhaustion(pool);
            }
        }
    }

    for (const std::size_t bridgeIndex : localBridges) {
        const BridgePlacement placement = plan.bridges[bridgeIndex];
        const Bus* childBus = placement.bridge->secondaryBus();
        if (childBus == nullptr) {
            continue;
        }
        const auto childIt = demands.find(childBus);
        if (childIt == demands.end()) {
            return Status::InvalidConfiguration;
        }
        const Status childStatus =
            allocateBus(*childBus, childIt->second, placement.ranges, demands, plan);
        if (childStatus != Status::Ok) {
            return childStatus;
        }
    }

    (void)bus;
    return Status::Ok;
}

inline Status validateHostWindows(const HostBridgeConfig& config) noexcept
{
    if (config.mmio32.limit > kFourGiB || config.io.limit > kFourGiB) {
        return Status::HostWindowOverflow32;
    }
    if (config.mmio32.limit < config.mmio32.base ||
        config.prefetch.limit < config.prefetch.base ||
        config.io.limit < config.io.base) {
        return Status::InvalidHostWindow;
    }
    if (!config.mmio32.empty() && !config.prefetch.empty()) {
        const bool overlap = config.mmio32.base < config.prefetch.limit &&
                             config.prefetch.base < config.mmio32.limit;
        if (overlap) {
            return Status::InvalidHostWindow;
        }
    }
    return Status::Ok;
}

inline Status planAllocation(Bus& rootBus,
                             const HostBridgeConfig& hostConfig,
                             AllocationPlan& plan)
{
    const Status hostStatus = validateHostWindows(hostConfig);
    if (hostStatus != Status::Ok) {
        return hostStatus;
    }

    std::map<const Bus*, BusDemand> demands;
    const Status demandStatus = computeDemand(rootBus, demands);
    if (demandStatus != Status::Ok) {
        return demandStatus;
    }
    const auto rootIt = demands.find(&rootBus);
    if (rootIt == demands.end()) {
        return Status::InvalidConfiguration;
    }

    const std::array<ResourceRange, kPoolCount> available{
        hostConfig.io, hostConfig.mmio32, hostConfig.prefetch};
    const Status allocationStatus =
        allocateBus(rootBus, rootIt->second, available, demands, plan);
    if (allocationStatus != Status::Ok) {
        return allocationStatus;
    }

    std::map<Function*, bool> knownBridges;
    for (const BridgePlacement& placement : plan.bridges) {
        if (placement.bridge != nullptr) {
            knownBridges[placement.bridge] = true;
        }
    }
    std::vector<Function*> allBridges;
    std::vector<Bus*> pendingBuses{&rootBus};
    while (!pendingBuses.empty()) {
        Bus* bus = pendingBuses.back();
        pendingBuses.pop_back();
        for (const auto& deviceEntry : bus->devices()) {
            for (const auto& functionEntry : deviceEntry->functions()) {
                Function* function = functionEntry.get();
                if (!function->isBridge()) {
                    continue;
                }
                allBridges.push_back(function);
                Bus* childBus = function->secondaryBus();
                if (childBus != nullptr) {
                    pendingBuses.push_back(childBus);
                }
            }
        }
    }
    for (Function* bridge : allBridges) {
        if (knownBridges.find(bridge) == knownBridges.end()) {
            BridgePlacement placement;
            placement.bridge = bridge;
            plan.bridges.push_back(placement);
        }
    }
    return Status::Ok;
}

inline Status applyAllocation(const AllocationPlan& plan) noexcept
{
    for (const BarPlacement& placement : plan.bars) {
        if (placement.function == nullptr) {
            return Status::InvalidConfiguration;
        }
        const BarInfo info = placement.function->bar(placement.slot);
        if (!info.present || info.continuation || info.size == 0U) {
            return Status::InvalidConfiguration;
        }
        if ((placement.address & (info.size - 1U)) != 0U) {
            return Status::InvalidConfiguration;
        }
        U64 end = 0U;
        if (!checkedAdd(placement.address, info.size, end)) {
            return Status::InvalidConfiguration;
        }
        if ((info.kind == BarKind::Io || info.kind == BarKind::Mmio32) && end > kFourGiB) {
            return Status::InvalidConfiguration;
        }
    }
    for (const BridgePlacement& placement : plan.bridges) {
        if (placement.bridge == nullptr) {
            return Status::InvalidConfiguration;
        }
        for (std::size_t poolValue = 0U; poolValue < kPoolCount; ++poolValue) {
            const ResourceRange range = placement.ranges[poolValue];
            if (range.empty()) {
                continue;
            }
            const Pool pool = static_cast<Pool>(poolValue);
            const U64 granularity = poolGranularity(pool);
            if ((range.base % granularity) != 0U || (range.limit % granularity) != 0U) {
                return Status::InvalidConfiguration;
            }
            if ((pool == Pool::Io || pool == Pool::Mmio32) && range.limit > kFourGiB) {
                return Status::InvalidConfiguration;
            }
        }
    }

    for (const BarPlacement& placement : plan.bars) {
        if (placement.function == nullptr) {
            return Status::InvalidConfiguration;
        }
        const Status status = placement.function->setBarAddress(placement.slot, placement.address);
        if (status != Status::Ok) {
            return status;
        }
    }
    for (const BridgePlacement& placement : plan.bridges) {
        if (placement.bridge == nullptr) {
            return Status::InvalidConfiguration;
        }
        const Status ioStatus =
            placement.bridge->setIoWindow(placement.ranges[poolIndex(Pool::Io)]);
        const Status memoryStatus =
            placement.bridge->setMemoryWindow(placement.ranges[poolIndex(Pool::Mmio32)]);
        const Status prefetchStatus =
            placement.bridge->setPrefetchWindow(placement.ranges[poolIndex(Pool::Prefetch)]);
        if (ioStatus != Status::Ok) {
            return ioStatus;
        }
        if (memoryStatus != Status::Ok) {
            return memoryStatus;
        }
        if (prefetchStatus != Status::Ok) {
            return prefetchStatus;
        }
    }
    return Status::Ok;
}

struct BridgeBusPlacement {
    Function* bridge = nullptr;
    U8 primary = 0U;
    U8 secondary = 0U;
    U8 subordinate = 0U;
};

struct BusNumberPlan {
    std::map<Bus*, U8> busNumbers;
    std::vector<BridgeBusPlacement> bridges;
};

inline Status assignBusRecursive(Bus& bus, U8 busNumber, U32& nextBus, BusNumberPlan& plan)
{
    plan.busNumbers[&bus] = busNumber;

    std::vector<Device*> devices;
    devices.reserve(bus.devices().size());
    for (const auto& entry : bus.devices()) {
        devices.push_back(entry.get());
    }
    std::sort(devices.begin(), devices.end(), [](const Device* left, const Device* right) {
        return left->number() < right->number();
    });

    for (Device* device : devices) {
        std::vector<Function*> functions;
        functions.reserve(device->functions().size());
        for (const auto& entry : device->functions()) {
            functions.push_back(entry.get());
        }
        std::sort(functions.begin(), functions.end(),
                  [](const Function* left, const Function* right) {
                      return left->functionNumber() < right->functionNumber();
                  });
        for (Function* functionEntry : functions) {
            Function& function = *functionEntry;
            if (!function.isBridge()) {
                continue;
            }
            if (nextBus > 255U) {
                return Status::BusNumberExhausted;
            }
            const U8 secondary = static_cast<U8>(nextBus);
            ++nextBus;

            Bus* childBus = function.secondaryBus();
            U8 subordinate = secondary;
            if (childBus != nullptr) {
                const Status childStatus =
                    assignBusRecursive(*childBus, secondary, nextBus, plan);
                if (childStatus != Status::Ok) {
                    return childStatus;
                }
                subordinate = static_cast<U8>(nextBus - 1U);
            }
            plan.bridges.push_back(
                BridgeBusPlacement{&function, busNumber, secondary, subordinate});
        }
    }
    return Status::Ok;
}

inline Status planBusNumbers(Bus& rootBus, U8 rootBusNumber, BusNumberPlan& plan)
{
    U32 nextBus = static_cast<U32>(rootBusNumber) + 1U;
    return assignBusRecursive(rootBus, rootBusNumber, nextBus, plan);
}

inline void applyBusNumbers(const BusNumberPlan& plan) noexcept
{
    for (const auto& entry : plan.busNumbers) {
        entry.first->setBusNumber(entry.second);
    }
    for (const BridgeBusPlacement& placement : plan.bridges) {
        if (placement.bridge != nullptr) {
            (void)placement.bridge->setBusNumbers(
                placement.primary, placement.secondary, placement.subordinate);
        }
    }
}

inline Status decodeEcamAddress(U64 address, U64 ecamBase, EcamAddress& decoded) noexcept
{
    if (address < ecamBase) {
        return Status::AccessOutOfRange;
    }
    const U64 offset = address - ecamBase;
    if (offset >= kEcamRegionSize) {
        return Status::AccessOutOfRange;
    }
    decoded.bus = static_cast<U8>((offset >> 20U) & 0xFFU);
    decoded.device = static_cast<U8>((offset >> 15U) & 0x1FU);
    decoded.function = static_cast<U8>((offset >> 12U) & 0x07U);
    decoded.reg = static_cast<U16>(offset & 0xFFFU);
    return Status::Ok;
}

inline Status encodeEcamAddress(U64 ecamBase,
                                U8 bus,
                                U8 device,
                                U8 function,
                                U16 reg,
                                U64& address) noexcept
{
    if (device >= 32U || function >= 8U || reg >= kConfigSpaceSize) {
        return Status::InvalidArgument;
    }
    const U64 offset = (static_cast<U64>(bus) << 20U) |
                       (static_cast<U64>(device) << 15U) |
                       (static_cast<U64>(function) << 12U) |
                       static_cast<U64>(reg);
    if (ecamBase > std::numeric_limits<U64>::max() - offset) {
        return Status::AccessOutOfRange;
    }
    address = ecamBase + offset;
    return Status::Ok;
}

inline bool rangesOverlap(ResourceRange left, ResourceRange right) noexcept
{
    if (left.empty() || right.empty()) {
        return false;
    }
    return left.base < right.limit && right.base < left.limit;
}

inline bool rangeContains(ResourceRange outer, ResourceRange inner) noexcept
{
    if (inner.empty()) {
        return true;
    }
    return outer.contains(inner.base) && inner.limit <= outer.limit;
}

}

struct RouteResult {
    Status status = Status::RouteNotFound;
    const Function* target = nullptr;
    U8 barSlot = 0xFFU;
    U64 barBase = 0U;
    U64 offset = 0U;
    const Function* blockedAt = nullptr;
    std::vector<const Function*> path;
};

class RoutingTable {
public:
    struct Entry {
        U64 base = 0U;
        U64 limit = 0U;
        const Function* function = nullptr;
        U8 slot = 0U;
        bool active = false;
        std::vector<const Function*> path;
    };

    void clear() noexcept { entries_.clear(); }

    Status add(U64 base,
               U64 size,
               const Function* function,
               U8 slot,
               bool active,
               std::vector<const Function*> path)
    {
        if (function == nullptr || size == 0U) {
            return Status::InvalidArgument;
        }
        U64 limit = 0U;
        if (!detail::checkedAdd(base, size, limit)) {
            return Status::InvalidArgument;
        }
        const auto position = std::lower_bound(
            entries_.begin(), entries_.end(), base,
            [](const Entry& entry, U64 value) { return entry.base < value; });
        if (position != entries_.end() && position->base < limit) {
            return Status::RouteOverlap;
        }
        if (position != entries_.begin()) {
            const auto previous = position - 1;
            if (previous->limit > base) {
                return Status::RouteOverlap;
            }
        }
        Entry entry;
        entry.base = base;
        entry.limit = limit;
        entry.function = function;
        entry.slot = slot;
        entry.active = active;
        entry.path = std::move(path);
        entries_.insert(position, std::move(entry));
        return Status::Ok;
    }

    RouteResult lookup(U64 address) const
    {
        RouteResult result;
        const auto position = std::upper_bound(
            entries_.begin(), entries_.end(), address,
            [](U64 value, const Entry& entry) { return value < entry.base; });
        if (position == entries_.begin()) {
            result.status = Status::RouteNotFound;
            return result;
        }
        const auto entry = position - 1;
        if (address < entry->base || address >= entry->limit) {
            result.status = Status::RouteNotFound;
            return result;
        }
        result.target = entry->function;
        result.barSlot = entry->slot;
        result.barBase = entry->base;
        result.offset = address - entry->base;
        result.path = entry->path;
        if (entry->active) {
            result.status = Status::Ok;
        } else {
            result.status = Status::RouteBlocked;
            result.blockedAt = entry->function;
            for (const Function* pathFunction : entry->path) {
                if (!pathFunction->memorySpaceEnabled()) {
                    result.blockedAt = pathFunction;
                    break;
                }
            }
        }
        return result;
    }

    const std::vector<Entry>& entries() const noexcept { return entries_; }

private:
    std::vector<Entry> entries_;
};

namespace detail {

inline RouteResult routeBus(const Bus& bus,
                            U64 address,
                            const std::vector<const Function*>& ancestors)
{
    RouteResult result;
    const Function* directFunction = nullptr;
    U8 directSlot = 0U;
    U64 directBase = 0U;
    std::size_t directHits = 0U;

    const Function* bridgeFunction = nullptr;
    std::size_t bridgeHits = 0U;

    for (const auto& deviceEntry : bus.devices()) {
        for (const auto& functionEntry : deviceEntry->functions()) {
            const Function& function = *functionEntry;
            const U8 maxSlots = function.maxBarSlots();
            for (U8 slot = 0U; slot < maxSlots; ++slot) {
                const BarInfo info = function.bar(slot);
                if (!info.present || info.continuation || info.kind == BarKind::Io ||
                    info.size == 0U) {
                    continue;
                }
                if (address >= info.address && address - info.address < info.size) {
                    ++directHits;
                    directFunction = &function;
                    directSlot = slot;
                    directBase = info.address;
                }
            }

            if (function.isBridge()) {
                if (function.memoryWindow().contains(address)) {
                    ++bridgeHits;
                    bridgeFunction = &function;
                }
                if (function.prefetchWindow().contains(address)) {
                    ++bridgeHits;
                    bridgeFunction = &function;
                }
            }
        }
    }

    if (directHits + bridgeHits == 0U) {
        result.status = Status::RouteNotFound;
        result.path = ancestors;
        return result;
    }
    if (directHits + bridgeHits > 1U) {
        result.status = Status::RouteOverlap;
        result.path = ancestors;
        return result;
    }

    if (directHits == 1U) {
        result.path = ancestors;
        result.path.push_back(directFunction);
        result.target = directFunction;
        result.barSlot = directSlot;
        result.barBase = directBase;
        result.offset = address - directBase;
        if (directFunction->memorySpaceEnabled()) {
            result.status = Status::Ok;
        } else {
            result.status = Status::RouteBlocked;
            result.blockedAt = directFunction;
        }
        return result;
    }

    std::vector<const Function*> childAncestors = ancestors;
    childAncestors.push_back(bridgeFunction);
    if (!bridgeFunction->memorySpaceEnabled()) {
        result.status = Status::RouteBlocked;
        result.blockedAt = bridgeFunction;
        result.path = childAncestors;
        return result;
    }
    const Bus* childBus = bridgeFunction->secondaryBus();
    if (childBus == nullptr) {
        result.status = Status::RouteBlackHole;
        result.blockedAt = bridgeFunction;
        result.path = childAncestors;
        return result;
    }
    RouteResult childResult = routeBus(*childBus, address, childAncestors);
    if (childResult.status == Status::RouteNotFound) {
        childResult.status = Status::RouteBlackHole;
        childResult.blockedAt = bridgeFunction;
        childResult.path = childAncestors;
    }
    return childResult;
}

struct BarRange {
    ResourceRange range{};
    const Function* function = nullptr;
};

inline Status collectBarRanges(const Bus& bus,
                               std::vector<BarRange>& mmio,
                               std::vector<BarRange>& io)
{
    for (const auto& deviceEntry : bus.devices()) {
        for (const auto& functionEntry : deviceEntry->functions()) {
            const Function& function = *functionEntry;
            const U8 maxSlots = function.maxBarSlots();
            for (U8 slot = 0U; slot < maxSlots; ++slot) {
                const BarInfo info = function.bar(slot);
                if (!info.present || info.continuation || info.size == 0U) {
                    continue;
                }
                if ((info.address & (info.size - 1U)) != 0U) {
                    return Status::InvalidConfiguration;
                }
                U64 limit = 0U;
                if (!checkedAdd(info.address, info.size, limit)) {
                    return Status::InvalidConfiguration;
                }
                if ((info.kind == BarKind::Io || info.kind == BarKind::Mmio32) &&
                    limit > kFourGiB) {
                    return Status::InvalidConfiguration;
                }
                BarRange record;
                record.range = ResourceRange{info.address, limit};
                record.function = &function;
                if (info.kind == BarKind::Io) {
                    io.push_back(record);
                } else {
                    mmio.push_back(record);
                }
            }
            if (function.isBridge()) {
                const Bus* childBus = function.secondaryBus();
                if (childBus != nullptr) {
                    const Status childStatus = collectBarRanges(*childBus, mmio, io);
                    if (childStatus != Status::Ok) {
                        return childStatus;
                    }
                }
            }
        }
    }
    return Status::Ok;
}

inline Status checkRangeOverlaps(std::vector<BarRange> ranges)
{
    std::sort(ranges.begin(), ranges.end(),
              [](const BarRange& left, const BarRange& right) {
                  if (left.range.base != right.range.base) {
                      return left.range.base < right.range.base;
                  }
                  return left.range.limit < right.range.limit;
              });
    for (std::size_t index = 1U; index < ranges.size(); ++index) {
        if (ranges[index].range.base < ranges[index - 1U].range.limit) {
            return Status::RouteOverlap;
        }
    }
    return Status::Ok;
}

inline bool bridgeWindowRange(BridgeWindow window, ResourceRange& range) noexcept
{
    if (!window.active) {
        range = ResourceRange{0U, 0U};
        return true;
    }
    if (window.limit == std::numeric_limits<U64>::max()) {
        return false;
    }
    range = ResourceRange{window.base, window.limit + 1U};
    return true;
}

struct WindowRecord {
    ResourceRange range{};
    bool io = false;
};

inline Status validateBusResources(const Bus& bus,
                                   ResourceRange availableIo,
                                   ResourceRange availableMemory,
                                   ResourceRange availablePrefetch)
{
    std::vector<ResourceRange> directIo;
    std::vector<ResourceRange> directMemory;
    std::vector<WindowRecord> windows;
    std::map<const Function*, std::array<ResourceRange, kPoolCount>> childRanges;

    for (const auto& deviceEntry : bus.devices()) {
        for (const auto& functionEntry : deviceEntry->functions()) {
            const Function& function = *functionEntry;
            const U8 maxSlots = function.maxBarSlots();
            for (U8 slot = 0U; slot < maxSlots; ++slot) {
                const BarInfo info = function.bar(slot);
                if (!info.present || info.continuation || info.size == 0U) {
                    continue;
                }
                U64 limit = 0U;
                if (!checkedAdd(info.address, info.size, limit)) {
                    return Status::InvalidConfiguration;
                }
                const ResourceRange range{info.address, limit};
                if (info.kind == BarKind::Io) {
                    if (limit > kFourGiB || !rangeContains(availableIo, range)) {
                        return Status::InvalidConfiguration;
                    }
                    directIo.push_back(range);
                } else {
                    if (info.kind == BarKind::Mmio32 && limit > kFourGiB) {
                        return Status::InvalidConfiguration;
                    }
                    const ResourceRange& available =
                        info.prefetchable ? availablePrefetch : availableMemory;
                    if (!rangeContains(available, range)) {
                        return Status::InvalidConfiguration;
                    }
                    directMemory.push_back(range);
                }
            }

            if (!function.isBridge()) {
                continue;
            }

            BridgeWindow memoryWindow = function.memoryWindow();
            BridgeWindow prefetchWindow = function.prefetchWindow();
            BridgeWindow ioWindow = function.ioWindow();
            std::array<ResourceRange, kPoolCount> ranges{};

            if (memoryWindow.active) {
                ResourceRange range;
                if (!bridgeWindowRange(memoryWindow, range)) {
                    return Status::InvalidConfiguration;
                }
                if ((range.base % kBridgeWindowGranularity) != 0U ||
                    (range.limit % kBridgeWindowGranularity) != 0U ||
                    !rangeContains(availableMemory, range)) {
                    return Status::InvalidConfiguration;
                }
                ranges[poolIndex(Pool::Mmio32)] = range;
                windows.push_back(WindowRecord{range, false});
            }
            if (prefetchWindow.active) {
                ResourceRange range;
                if (!bridgeWindowRange(prefetchWindow, range)) {
                    return Status::InvalidConfiguration;
                }
                if ((range.base % kBridgeWindowGranularity) != 0U ||
                    (range.limit % kBridgeWindowGranularity) != 0U ||
                    !rangeContains(availablePrefetch, range)) {
                    return Status::InvalidConfiguration;
                }
                ranges[poolIndex(Pool::Prefetch)] = range;
                windows.push_back(WindowRecord{range, false});
            }
            if (ioWindow.active) {
                ResourceRange range;
                if (!bridgeWindowRange(ioWindow, range)) {
                    return Status::InvalidConfiguration;
                }
                if ((range.base % kIoWindowGranularity) != 0U ||
                    (range.limit % kIoWindowGranularity) != 0U ||
                    range.limit > kFourGiB ||
                    !rangeContains(availableIo, range)) {
                    return Status::InvalidConfiguration;
                }
                ranges[poolIndex(Pool::Io)] = range;
                windows.push_back(WindowRecord{range, true});
            }
            if (memoryWindow.active && prefetchWindow.active) {
                ResourceRange memoryRange;
                ResourceRange prefetchRange;
                if (!bridgeWindowRange(memoryWindow, memoryRange) ||
                    !bridgeWindowRange(prefetchWindow, prefetchRange) ||
                    rangesOverlap(memoryRange, prefetchRange)) {
                    return Status::RouteOverlap;
                }
            }
            childRanges.emplace(&function, ranges);
        }
    }

    for (std::size_t left = 0U; left < windows.size(); ++left) {
        const std::vector<ResourceRange>& direct =
            windows[left].io ? directIo : directMemory;
        for (const ResourceRange& directRange : direct) {
            if (rangesOverlap(windows[left].range, directRange)) {
                return Status::RouteOverlap;
            }
        }
        for (std::size_t right = left + 1U; right < windows.size(); ++right) {
            if (windows[left].io == windows[right].io &&
                rangesOverlap(windows[left].range, windows[right].range)) {
                return Status::RouteOverlap;
            }
        }
    }

    for (const auto& deviceEntry : bus.devices()) {
        for (const auto& functionEntry : deviceEntry->functions()) {
            const Function& function = *functionEntry;
            if (!function.isBridge()) {
                continue;
            }
            const Bus* childBus = function.secondaryBus();
            if (childBus == nullptr) {
                continue;
            }
            const auto rangeIt = childRanges.find(&function);
            if (rangeIt == childRanges.end()) {
                return Status::InvalidConfiguration;
            }
            const auto& ranges = rangeIt->second;
            const Status childStatus =
                validateBusResources(*childBus,
                                     ranges[poolIndex(Pool::Io)],
                                     ranges[poolIndex(Pool::Mmio32)],
                                     ranges[poolIndex(Pool::Prefetch)]);
            if (childStatus != Status::Ok) {
                return childStatus;
            }
        }
    }
    return Status::Ok;
}

inline Status collectRouteEntries(const Bus& bus,
                                  const std::vector<const Function*>& ancestors,
                                  bool ancestorsEnabled,
                                  RoutingTable& table)
{
    for (const auto& deviceEntry : bus.devices()) {
        for (const auto& functionEntry : deviceEntry->functions()) {
            const Function& function = *functionEntry;
            std::vector<const Function*> path = ancestors;
            path.push_back(&function);
            const bool functionEnabled = ancestorsEnabled && function.memorySpaceEnabled();
            const U8 maxSlots = function.maxBarSlots();
            for (U8 slot = 0U; slot < maxSlots; ++slot) {
                const BarInfo info = function.bar(slot);
                if (!info.present || info.continuation || info.kind == BarKind::Io ||
                    info.size == 0U) {
                    continue;
                }
                const Status addStatus =
                    table.add(info.address, info.size, &function, slot, functionEnabled, path);
                if (addStatus != Status::Ok) {
                    return addStatus;
                }
            }
            if (function.isBridge()) {
                const Bus* childBus = function.secondaryBus();
                if (childBus != nullptr) {
                    const Status childStatus = collectRouteEntries(
                        *childBus, path, functionEnabled, table);
                    if (childStatus != Status::Ok) {
                        return childStatus;
                    }
                }
            }
        }
    }
    return Status::Ok;
}

inline Bus* findBusByNumber(Bus& bus, U8 number) noexcept
{
    if (bus.number() == number) {
        return &bus;
    }
    for (const auto& deviceEntry : bus.devices()) {
        for (const auto& functionEntry : deviceEntry->functions()) {
            if (!functionEntry->isBridge()) {
                continue;
            }
            Bus* childBus = functionEntry->secondaryBus();
            if (childBus != nullptr) {
                Bus* found = findBusByNumber(*childBus, number);
                if (found != nullptr) {
                    return found;
                }
            }
        }
    }
    return nullptr;
}

inline const Bus* findBusByNumber(const Bus& bus, U8 number) noexcept
{
    if (bus.number() == number) {
        return &bus;
    }
    for (const auto& deviceEntry : bus.devices()) {
        for (const auto& functionEntry : deviceEntry->functions()) {
            if (!functionEntry->isBridge()) {
                continue;
            }
            const Bus* childBus = functionEntry->secondaryBus();
            if (childBus != nullptr) {
                const Bus* found = findBusByNumber(*childBus, number);
                if (found != nullptr) {
                    return found;
                }
            }
        }
    }
    return nullptr;
}

inline void setMemorySpaceRecursive(Bus& bus, bool enabled) noexcept
{
    for (const auto& deviceEntry : bus.devices()) {
        for (const auto& functionEntry : deviceEntry->functions()) {
            if (enabled) {
                functionEntry->setCommandBits(kCommandMemoryEnable);
            } else {
                functionEntry->clearCommandBits(kCommandMemoryEnable);
            }
            Bus* childBus = functionEntry->secondaryBus();
            if (childBus != nullptr) {
                setMemorySpaceRecursive(*childBus, enabled);
            }
        }
    }
}

}

class PcieTopology {
public:
    explicit PcieTopology(HostBridgeConfig config = HostBridgeConfig{})
        : host_(config), root_(std::make_unique<Bus>(config.rootBus))
    {
    }

    PcieTopology(const PcieTopology&) = delete;
    PcieTopology& operator=(const PcieTopology&) = delete;

    Bus& rootBus() noexcept { return *root_; }
    const Bus& rootBus() const noexcept { return *root_; }

    HostBridgeConfig& hostConfig() noexcept { return host_; }
    const HostBridgeConfig& hostConfig() const noexcept { return host_; }

    U64 ecamBase() const noexcept { return host_.ecamBase; }

    Status assignBusNumbers()
    {
        detail::BusNumberPlan plan;
        const Status planStatus = detail::planBusNumbers(*root_, host_.rootBus, plan);
        if (planStatus != Status::Ok) {
            return planStatus;
        }
        detail::applyBusNumbers(plan);
        return Status::Ok;
    }

    Status allocateResources()
    {
        detail::AllocationPlan plan;
        const Status planStatus = detail::planAllocation(*root_, host_, plan);
        if (planStatus != Status::Ok) {
            return planStatus;
        }
        return detail::applyAllocation(plan);
    }

    Status enumerate()
    {
        detail::BusNumberPlan busPlan;
        Status planStatus = detail::planBusNumbers(*root_, host_.rootBus, busPlan);
        if (planStatus != Status::Ok) {
            return planStatus;
        }

        detail::AllocationPlan allocationPlan;
        planStatus = detail::planAllocation(*root_, host_, allocationPlan);
        if (planStatus != Status::Ok) {
            return planStatus;
        }

        detail::applyBusNumbers(busPlan);
        return detail::applyAllocation(allocationPlan);
    }

    void setMemorySpaceEnabled(bool enabled) noexcept
    {
        detail::setMemorySpaceRecursive(*root_, enabled);
    }

    Bus* findBus(U8 busNumber) noexcept { return detail::findBusByNumber(*root_, busNumber); }
    const Bus* findBus(U8 busNumber) const noexcept
    {
        return detail::findBusByNumber(*root_, busNumber);
    }

    Function* findFunction(U8 busNumber, U8 deviceNumber, U8 functionNumber) noexcept
    {
        Bus* bus = findBus(busNumber);
        if (bus == nullptr) {
            return nullptr;
        }
        Device* device = bus->device(deviceNumber);
        if (device == nullptr) {
            return nullptr;
        }
        return device->function(functionNumber);
    }

    const Function* findFunction(U8 busNumber, U8 deviceNumber, U8 functionNumber) const noexcept
    {
        const Bus* bus = findBus(busNumber);
        if (bus == nullptr) {
            return nullptr;
        }
        const Device* device = bus->device(deviceNumber);
        if (device == nullptr) {
            return nullptr;
        }
        return device->function(functionNumber);
    }

    Status decodeEcam(U64 address, EcamAddress& decoded) const noexcept
    {
        return detail::decodeEcamAddress(address, host_.ecamBase, decoded);
    }

    Status encodeEcam(U8 busNumber,
                      U8 deviceNumber,
                      U8 functionNumber,
                      U16 reg,
                      U64& address) const noexcept
    {
        return detail::encodeEcamAddress(
            host_.ecamBase, busNumber, deviceNumber, functionNumber, reg, address);
    }

    Status readEcam(U64 address, U8 size, U32& value) const noexcept
    {
        EcamAddress decoded;
        const Status decodeStatus = decodeEcam(address, decoded);
        if (decodeStatus != Status::Ok) {
            return decodeStatus;
        }
        return readConfig(decoded.bus, decoded.device, decoded.function, decoded.reg, size, value);
    }

    Status writeEcam(U64 address, U8 size, U32 value) noexcept
    {
        EcamAddress decoded;
        const Status decodeStatus = decodeEcam(address, decoded);
        if (decodeStatus != Status::Ok) {
            return decodeStatus;
        }
        return writeConfig(decoded.bus, decoded.device, decoded.function, decoded.reg, size, value);
    }

    Status readConfig(U8 busNumber,
                      U8 deviceNumber,
                      U8 functionNumber,
                      U32 offset,
                      U8 size,
                      U32& value) const noexcept
    {
        const Function* function = findFunction(busNumber, deviceNumber, functionNumber);
        if (function == nullptr) {
            return Status::UnknownBdf;
        }
        return function->read(offset, size, value);
    }

    Status writeConfig(U8 busNumber,
                       U8 deviceNumber,
                       U8 functionNumber,
                       U32 offset,
                       U8 size,
                       U32 value) noexcept
    {
        Function* function = findFunction(busNumber, deviceNumber, functionNumber);
        if (function == nullptr) {
            return Status::UnknownBdf;
        }
        return function->write(offset, size, value);
    }

    RouteResult route(U64 address) const
    {
        RouteResult result;
        const bool inMemory = host_.mmio32.contains(address);
        const bool inPrefetch = host_.prefetch.contains(address);
        if (!inMemory && !inPrefetch) {
            result.status = Status::RouteNotFound;
            return result;
        }
        if (inMemory && inPrefetch) {
            result.status = Status::RouteOverlap;
            return result;
        }
        const std::vector<const Function*> ancestors;
        return detail::routeBus(*root_, address, ancestors);
    }

    Status validateRouting() const
    {
        const Status hostStatus = detail::validateHostWindows(host_);
        if (hostStatus != Status::Ok) {
            return hostStatus;
        }
        std::vector<detail::BarRange> mmio;
        std::vector<detail::BarRange> io;
        Status status = detail::collectBarRanges(*root_, mmio, io);
        if (status != Status::Ok) {
            return status;
        }
        status = detail::checkRangeOverlaps(std::move(mmio));
        if (status != Status::Ok) {
            return status;
        }
        status = detail::checkRangeOverlaps(std::move(io));
        if (status != Status::Ok) {
            return status;
        }
        return detail::validateBusResources(
            *root_, host_.io, host_.mmio32, host_.prefetch);
    }

    Status buildRoutingTable(RoutingTable& table) const
    {
        const Status validationStatus = validateRouting();
        if (validationStatus != Status::Ok) {
            return validationStatus;
        }
        RoutingTable built;
        const std::vector<const Function*> ancestors;
        const Status status =
            detail::collectRouteEntries(*root_, ancestors, true, built);
        if (status != Status::Ok) {
            return status;
        }
        table = std::move(built);
        return Status::Ok;
    }

private:
    HostBridgeConfig host_;
    std::unique_ptr<Bus> root_;
};

}

#endif
