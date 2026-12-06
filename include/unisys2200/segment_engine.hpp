#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <map>
#include <optional>
#include <string_view>
#include <vector>

namespace unisys2200 {

using Address = std::uint64_t;
using DescriptorId = std::uint32_t;

inline constexpr std::size_t kBaseRegisterCount = 32;
inline constexpr std::size_t kBdtLevelCount = 8;

enum class AccessType : std::uint8_t {
    Read = 0,
    Write = 1,
    Execute = 2,
};

/**
 * A hardware access lock. Rings are numbered in the conventional direction:
 * ring 0 is the most privileged ring. Domains are independent protection
 * compartments.
 */
struct AccessLock {
    std::uint8_t ring{0};
    std::uint8_t domain{0};

    constexpr bool operator==(const AccessLock& other) const noexcept {
        return ring == other.ring && domain == other.domain;
    }
    constexpr bool operator!=(const AccessLock& other) const noexcept {
        return !(*this == other);
    }
};

/**
 * The key currently carried by the processor. Fitting a lock requires a
 * match in both dimensions: ring AND domain.
 */
struct AccessKey {
    std::uint8_t ring{0};
    std::uint8_t domain{0};

    constexpr bool matches(const AccessLock& lock) const noexcept {
        return ring == lock.ring && domain == lock.domain;
    }
    constexpr bool operator==(const AccessKey& other) const noexcept {
        return ring == other.ring && domain == other.domain;
    }
    constexpr bool operator!=(const AccessKey& other) const noexcept {
        return !(*this == other);
    }
};

/**
 * One GAP or SAP permission set. SAP is selected when the current key fits
 * the descriptor lock; GAP is selected otherwise.
 */
struct Permissions {
    bool read{false};
    bool write{false};
    bool execute{false};

    constexpr bool allows(AccessType type) const noexcept {
        switch (type) {
        case AccessType::Read:
            return read;
        case AccessType::Write:
            return write;
        case AccessType::Execute:
            return execute;
        }
        return false;
    }

    constexpr bool any() const noexcept {
        return read || write || execute;
    }

    static constexpr Permissions none() noexcept {
        return {};
    }

    static constexpr Permissions readOnly() noexcept {
        return {true, false, false};
    }

    static constexpr Permissions readWrite() noexcept {
        return {true, true, false};
    }

    static constexpr Permissions executeOnly() noexcept {
        return {false, false, true};
    }

    static constexpr Permissions all() noexcept {
        return {true, true, true};
    }
};

/**
 * Inclusive byte-address limits L..U. A descriptor is valid only when
 * L <= U, its base and L are aligned to its granularity, and every access
 * starts on a granularity boundary. U is inclusive, so a one-byte access at
 * U is legal. granularityShift is the base-2 logarithm of the granule size;
 * zero means byte granularity.
 */
struct SegmentBounds {
    Address lower{0};
    Address upper{0};
    std::uint8_t granularityShift{0};
};

struct DescriptorRef {
    std::uint8_t level{0};
    DescriptorId id{0};

    constexpr bool operator==(const DescriptorRef& other) const noexcept {
        return level == other.level && id == other.id;
    }
    constexpr bool operator!=(const DescriptorRef& other) const noexcept {
        return !(*this == other);
    }
};

/**
 * A gate is addressed by an offset inside a gate-bank descriptor. The offset
 * must be an exact entry offset and a multiple of GateBank::gateSize. The
 * replacement key is installed only after it has been proved to fit the
 * target descriptor's access lock.
 */
struct GateEntry {
    Address offset{0};
    DescriptorRef target{};
    Address targetOffset{0};
    AccessKey replacementKey{};
};

struct GateBank {
    Address gateSize{16};
    std::vector<GateEntry> entries{};
};

/**
 * An entry in one of the eight library-descriptor tables (BDT L0..L7).
 * Supplying gateBank turns the descriptor into a Gate Bank. Such a bank is a
 * control-transfer object, not a data segment.
 */
struct LibraryDescriptor {
    AccessLock accessLock{};
    Permissions gap{};
    Permissions sap{};
    Address base{0};
    SegmentBounds bounds{};
    std::optional<GateBank> gateBank{};
};

using BankDescriptor = LibraryDescriptor;
using SegmentDescriptor = LibraryDescriptor;

struct BaseRegisterState {
    bool active{false};
    DescriptorRef descriptor{};

    constexpr bool operator==(const BaseRegisterState& other) const noexcept {
        if (!active || !other.active) {
            return active == other.active;
        }
        return descriptor == other.descriptor;
    }
    constexpr bool operator!=(const BaseRegisterState& other) const noexcept {
        return !(*this == other);
    }
};

enum class FaultCode : std::uint8_t {
    None = 0,
    InvalidLevel,
    InvalidDescriptor,
    DescriptorExists,
    DescriptorInUse,
    InvalidGranularity,
    InvalidGateBank,
    InvalidRegister,
    RegisterNotActive,
    DescriptorNotFound,
    NotGateBank,
    GateBankDataAccess,
    GateRequired,
    CrossDomainRequiresGate,
    PrivilegeEscalation,
    UnauthorizedBaseSwitch,
    NoPermission,
    BoundsViolation,
    GranularityViolation,
    AddressOverflow,
    InvalidSize,
    InstructionBaseDataAccess,
    FetchRequiresB0,
    InvalidReturnAddress,
    InvalidGateOffset,
    GateEntryNotFound,
    InvalidReplacementKey,
    InvalidGateTarget,
    RcsEmpty,
    ForgedReturnFrame,
};

std::string_view faultName(FaultCode code) noexcept;

struct Status {
    FaultCode code{FaultCode::None};

    constexpr bool ok() const noexcept {
        return code == FaultCode::None;
    }
    constexpr explicit operator bool() const noexcept {
        return ok();
    }
    constexpr bool operator==(FaultCode other) const noexcept {
        return code == other;
    }
    constexpr bool operator!=(FaultCode other) const noexcept {
        return code != other;
    }
};

struct AccessResult {
    Status status{};
    Address physicalAddress{0};
};

struct TransferResult {
    Status status{};
    Address nextOffset{0};
    AccessKey accessKey{};
    std::uint64_t rcsToken{0};
};

/**
 * Segment and gate isolation engine for an OS 2200 extended-mode simulator.
 *
 * The engine is deliberately policy-complete at its API boundary: callers
 * cannot inject RCS frames, choose a gate's replacement key, or mutate a base
 * register without the same checks used by a memory or transfer operation.
 * Every operation either commits all architectural changes or leaves the base
 * registers, access key and RCS exactly as they were.
 *
 * The object is not internally synchronized; one instance belongs to one
 * simulated processor.
 */
class SegmentIsolationEngine {
public:
    explicit SegmentIsolationEngine(AccessKey initialKey = {}) noexcept;

    AccessKey accessKey() const noexcept;
    std::array<BaseRegisterState, kBaseRegisterCount> baseRegisters() const;
    BaseRegisterState baseRegister(std::uint8_t index) const noexcept;
    std::size_t rcsDepth() const noexcept;
    bool hasPendingReturn() const noexcept;

    const LibraryDescriptor* descriptor(DescriptorRef ref) const noexcept;

    Status installDescriptor(std::uint8_t level, DescriptorId id,
                             LibraryDescriptor descriptor);
    Status removeDescriptor(DescriptorRef ref);

    /**
     * A process may only lower its own privilege by this direct route.
     * Crossing domains or acquiring a lower-numbered ring requires a gate.
     */
    Status setAccessKey(AccessKey newKey) noexcept;

    Status activateBaseRegister(std::uint8_t index, DescriptorRef ref);
    Status activateBaseRegister(std::uint8_t index, std::uint8_t level,
                                DescriptorId id);
    Status deactivateBaseRegister(std::uint8_t index) noexcept;

    AccessResult translate(AccessType type, std::uint8_t baseRegister,
                           Address offset, Address size) const noexcept;
    AccessResult read(std::uint8_t baseRegister, Address offset,
                      Address size) const noexcept;
    AccessResult write(std::uint8_t baseRegister, Address offset,
                       Address size) const noexcept;
    AccessResult fetch(Address offset, Address size = 1) const noexcept;

    /**
     * Generic CALL/GOTO. If destination names an ordinary descriptor, a
     * direct transfer is attempted and privilege escalation/cross-domain
     * entry is rejected. If it names a Gate Bank, offset selects a validated
     * gate entry and the gate performs the key replacement.
     *
     * CALL pushes an opaque RCS frame and returns a one-time token. GOTO does
     * not push a frame.
     */
    TransferResult call(DescriptorRef destination, Address offset,
                        Address returnOffset);
    TransferResult call(std::uint8_t level, DescriptorId id, Address offset,
                        Address returnOffset);
    TransferResult goTo(DescriptorRef destination, Address offset);
    TransferResult goTo(std::uint8_t level, DescriptorId id, Address offset);

    /**
     * Consume the top RCS frame. The token is the only externally accepted
     * return capability; arbitrary/fabricated frames cannot be submitted.
     * A mismatch leaves every architectural state component untouched.
     */
    TransferResult returnFromRcs(std::uint64_t token);

private:
    struct RcsFrame {
        std::uint64_t token{0};
        AccessKey callerKey{};
        std::array<BaseRegisterState, kBaseRegisterCount> callerBases{};
        BaseRegisterState calleeB0{};
        Address returnOffset{0};
        AccessKey calleeKey{};
    };

    using Bdt = std::array<std::map<DescriptorId, LibraryDescriptor>,
                           kBdtLevelCount>;

    const LibraryDescriptor* find(DescriptorRef ref) const noexcept;

    static Status validateDescriptor(
        const LibraryDescriptor& descriptor) noexcept;
    static Permissions selectedPermissions(const AccessKey& key,
                                           const LibraryDescriptor& descriptor)
        noexcept;

    Status validateInstructionBinding(const LibraryDescriptor& descriptor,
                                     const AccessKey& key) const noexcept;
    Status validateBaseBinding(const LibraryDescriptor& descriptor,
                               const AccessKey& key) const noexcept;
    AccessResult translateWithKey(AccessType type, std::uint8_t baseRegister,
                                  Address offset, Address size,
                                  const AccessKey& key,
                                  const std::array<BaseRegisterState,
                                                   kBaseRegisterCount>& bases)
        const noexcept;

    TransferResult directTransfer(bool isCall, DescriptorRef destination,
                                  Address offset, Address returnOffset);
    TransferResult gateTransfer(bool isCall, DescriptorRef gateBankRef,
                                Address entryOffset, Address returnOffset);
    bool validateReturnAddress(Address returnOffset, AccessKey key,
                               const BaseRegisterState& b0) const noexcept;
    std::uint64_t nextToken() noexcept;

    AccessKey accessKey_{};
    std::array<BaseRegisterState, kBaseRegisterCount> bases_{};
    Bdt bdt_{};
    std::vector<RcsFrame> rcs_{};
    std::uint64_t tokenSecret_{0};
    std::uint64_t nextTokenId_{0};

};

using SegmentBaseEngine = SegmentIsolationEngine;
using GateIsolationEngine = SegmentIsolationEngine;

} // namespace unisys2200

namespace os2200 = unisys2200;
namespace unisys {
namespace os2200 = ::unisys2200;
}
