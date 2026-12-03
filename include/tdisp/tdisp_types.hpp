#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <string>
#include <utility>
#include <vector>

namespace tdisp {

// Lifecycle states of a TEE Device Interface (TDI), mirroring the TDISP
// interface state machine (unlocked -> locked -> services/running).
enum class TdiState : uint8_t {
    Insecure = 0,  // Unlocked: not yet bound to a tenant, mutable config
    Locked = 1,    // Locked: bound to a tenant, config space frozen
    Running = 2,   // Services active: device handed to the confidential guest
    Error = 3      // Protocol/security error: blocked until recovery
};

const char* toString(TdiState state) noexcept;

enum class TdispStatus : int {
    Ok = 0,
    InvalidArgument,
    UnknownInterface,
    InterfaceAlreadyRegistered,
    InterfaceStillBound,
    InvalidStateTransition,
    RejectedInErrorState,
    WrongTenant,
    InvalidTenant,
    ConfigDigestMissing,
    ConfigDigestMismatch,
    StaleReportSequence,
    MmioRangeEmpty,
    MmioRangeOverflow,
    MmioRangeNotPowerOfTwo,
    MmioRangeNotAligned,
    MmioOutOfBounds,
    MmioSelfOverlap,
    MmioBaselineMismatch,
    CrossTenantMmioConflict
};

const char* toString(TdispStatus status) noexcept;

// Lightweight non-owning view (C++17 has no std::span).
template <typename T>
class Span {
public:
    Span() noexcept = default;
    Span(T* data, std::size_t size) noexcept : data_(data), size_(size) {}

    template <typename Container,
              typename = decltype(std::declval<Container&>().data())>
    Span(Container& container) noexcept
        : data_(container.data()), size_(container.size()) {}

    template <typename Container,
              typename = decltype(std::declval<const Container&>().data())>
    Span(const Container& container) noexcept
        : data_(container.data()), size_(container.size()) {}

    const T* data() const noexcept { return data_; }
    std::size_t size() const noexcept { return size_; }
    bool empty() const noexcept { return size_ == 0; }
    const T& operator[](std::size_t index) const noexcept { return data_[index]; }
    const T* begin() const noexcept { return data_; }
    const T* end() const noexcept { return data_ + size_; }

private:
    T* data_ = nullptr;
    std::size_t size_ = 0;
};

// PCI Express requester-style identifier plus the TDI index.
struct TdiId {
    uint16_t segment = 0;
    uint8_t bus = 0;
    uint8_t device = 0;
    uint8_t function = 0;
    uint8_t interfaceIndex = 0;

    uint64_t pack() const noexcept {
        return (static_cast<uint64_t>(segment) << 32) |
               (static_cast<uint64_t>(bus) << 24) |
               (static_cast<uint64_t>(device & 0x1Fu) << 19) |
               (static_cast<uint64_t>(function & 0x7u) << 16) |
               static_cast<uint64_t>(interfaceIndex);
    }

    static TdiId unpack(uint64_t value) noexcept {
        TdiId id;
        id.segment = static_cast<uint16_t>(value >> 32);
        id.bus = static_cast<uint8_t>((value >> 24) & 0xFFu);
        id.device = static_cast<uint8_t>((value >> 19) & 0x1Fu);
        id.function = static_cast<uint8_t>((value >> 16) & 0x7u);
        id.interfaceIndex = static_cast<uint8_t>(value & 0xFFu);
        return id;
    }

    bool operator==(const TdiId& other) const noexcept {
        return pack() == other.pack();
    }
    bool operator!=(const TdiId& other) const noexcept {
        return !(*this == other);
    }
};

std::string toString(const TdiId& id);

// Confidential tenant (TEE / trust domain) identity. Zero means unbound.
struct TenantId {
    uint64_t value = 0;

    static constexpr TenantId none() noexcept { return TenantId{0}; }
    bool valid() const noexcept { return value != 0; }
    bool operator==(const TenantId& other) const noexcept {
        return value == other.value;
    }
    bool operator!=(const TenantId& other) const noexcept {
        return !(*this == other);
    }
};

// SHA-256 fingerprint of a device interface configuration space image.
using ConfigDigest = std::array<uint8_t, 32>;

bool isZero(const ConfigDigest& digest) noexcept;
std::string toHex(const ConfigDigest& digest);

// A single MMIO region claimed by a TDI, expressed in guest physical address.
struct MmioRange {
    uint64_t gpa = 0;
    uint64_t size = 0;

    bool operator==(const MmioRange& other) const noexcept {
        return gpa == other.gpa && size == other.size;
    }
    bool operator!=(const MmioRange& other) const noexcept {
        return !(*this == other);
    }
};

// Physical address window that the platform security monitor is willing to
// hand out for device MMIO mappings.
struct AddressWindow {
    uint64_t base = 0;
    uint64_t size = 0;
};

// Subset of DEVICE_INTERFACE_REPORT relevant to the security policy.
struct InterfaceReport {
    TdiId tdi;
    uint32_t reportVersion = 0;
    uint64_t reportSequence = 0;
    ConfigDigest configDigest{};
    std::vector<MmioRange> mmioRanges;
};

// LOCK_INTERFACE_REQUEST: the tenant asserts the expected configuration
// baseline and the MMIO mapping baseline captured at lock time.
struct LockRequest {
    TdiId tdi;
    TenantId requester;
    ConfigDigest expectedConfigDigest{};
    std::vector<MmioRange> baselineMmio;
};

// REQUEST_INTERFACE_STATE: explicit lifecycle transition request.
struct StateChangeRequest {
    TdiId tdi;
    TenantId requester;
    TdiState targetState = TdiState::Insecure;
    bool verifyConfigDigest = false;
    ConfigDigest observedConfigDigest{};
};

// Per-TDI security context held by the monitor.
struct TdiContext {
    TdiId id;
    TdiState state = TdiState::Insecure;
    TenantId owner = TenantId::none();
    ConfigDigest configBaseline{};
    std::vector<MmioRange> mmioBaseline;
    uint64_t lastReportSequence = 0;
    uint32_t errorCount = 0;
};

struct ValidationResult {
    TdispStatus status = TdispStatus::Ok;
    std::string detail;

    bool ok() const noexcept { return status == TdispStatus::Ok; }
    explicit operator bool() const noexcept { return ok(); }

    static ValidationResult success() { return ValidationResult{}; }
    static ValidationResult failure(TdispStatus status, std::string detail) {
        return ValidationResult{status, std::move(detail)};
    }
};

}  // namespace tdisp
