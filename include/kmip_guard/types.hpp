// SPDX-License-Identifier: MIT
// Core domain types for the KMIP v2.1 lifecycle / authorization engine.
#pragma once

#include <cstdint>
#include <functional>
#include <limits>
#include <optional>
#include <string>
#include <vector>

#include "kmip_guard/kmip_tags.hpp"

namespace kmip_guard {

// KMIP State enumeration (wire values are part of the KMIP standard and are
// fixed by the task matrix).
enum class KeyState : uint8_t {
    PreActive = kmip_tag::kStatePreActive,          // 1
    Active = kmip_tag::kStateActive,                // 2
    Deactivated = kmip_tag::kStateDeactivated,      // 3
    Compromised = kmip_tag::kStateCompromised,      // 4
    Destroyed = kmip_tag::kStateDestroyed,          // 5
    DestroyedCompromised = kmip_tag::kStateDestroyedCompromised, // 6
};

uint32_t keyStateToWire(KeyState state) noexcept;
KeyState keyStateFromWire(uint32_t wire); // throws std::invalid_argument on unknown
const char* keyStateName(KeyState state) noexcept;
bool isTerminalState(KeyState state) noexcept;

// The eight governed Cryptographic Usage Mask capabilities.  Bit positions
// follow the capability order given in the task; the mask is carried on the
// wire as a 4-byte KMIP Enumeration bitmask.
enum class UsageFlag : uint32_t {
    None = 0,
    Sign = 1u << 0,
    Verify = 1u << 1,
    Encrypt = 1u << 2,
    Decrypt = 1u << 3,
    Wrap = 1u << 4,
    Unwrap = 1u << 5,
    Derive = 1u << 6,
    Mac = 1u << 7,
};

using UsageMask = uint32_t;
constexpr UsageMask kUsageMaskNone = 0u;
constexpr UsageMask kUsageMaskAll = 0xFFu;

// Protection-class operations apply cryptographic protection to data
// (KMIP Usage Guide: encryption, signing, wrapping, MACing, deriving).
constexpr UsageMask kUsageProtectionMask =
    static_cast<UsageMask>(UsageFlag::Sign) |
    static_cast<UsageMask>(UsageFlag::Encrypt) |
    static_cast<UsageMask>(UsageFlag::Wrap) |
    static_cast<UsageMask>(UsageFlag::Derive) |
    static_cast<UsageMask>(UsageFlag::Mac); // 0xD5

// Processing-class operations consume / verify already-protected data.
constexpr UsageMask kUsageProcessingMask =
    static_cast<UsageMask>(UsageFlag::Verify) |
    static_cast<UsageMask>(UsageFlag::Decrypt) |
    static_cast<UsageMask>(UsageFlag::Unwrap); // 0x2A

enum class UsageClass { Protection, Processing, Unknown };

bool maskHasFlag(UsageMask mask, UsageFlag flag) noexcept;
bool isSingleUsageFlag(uint32_t bit) noexcept;
std::optional<UsageFlag> usageFlagFromBit(uint32_t bit) noexcept;
const char* usageFlagName(UsageFlag flag) noexcept;
UsageClass usageClass(UsageFlag flag) noexcept;
std::vector<UsageFlag> usageFlagsInMask(UsageMask mask);
std::string usageMaskToString(UsageMask mask);

// KMIP Revocation Reason enumeration.
enum class RevokeReason : uint32_t {
    Unspecified = kmip_tag::kRevokeUnspecified,
    KeyCompromise = kmip_tag::kRevokeKeyCompromise,
    CACompromise = kmip_tag::kRevokeCACompromise,
    AffiliationChanged = kmip_tag::kRevokeAffiliationChanged,
    Superseded = kmip_tag::kRevokeSuperseded,
    CessationOfOperation = kmip_tag::kRevokeCessationOfOperation,
    PrivilegeRevoked = kmip_tag::kRevokePrivilegeRevoked,
};

uint32_t revokeReasonToWire(RevokeReason reason) noexcept;
RevokeReason revokeReasonFromWire(uint32_t wire); // throws std::invalid_argument
const char* revokeReasonName(RevokeReason reason) noexcept;
bool isCompromiseRevokeReason(RevokeReason reason) noexcept;

// Revoke routing: compromise-class reasons land in Compromised(4); every
// other reason lands in Deactivated(3).
KeyState revokeTargetState(RevokeReason reason) noexcept;

enum class LinkType : uint32_t {
    Previous = kmip_tag::kLinkPrevious,
    Next = kmip_tag::kLinkNext,
};

uint32_t linkTypeToWire(LinkType type) noexcept;
LinkType linkTypeFromWire(uint32_t wire);
const char* linkTypeName(LinkType type) noexcept;

struct Link {
    LinkType type = LinkType::Previous;
    std::string linkedObjectId;

    bool operator==(const Link& other) const {
        return type == other.type && linkedObjectId == other.linkedObjectId;
    }
};

// Sentinel for an absent KMIP Date-Time attribute (seconds since epoch).
constexpr int64_t kNoTimestamp = std::numeric_limits<int64_t>::max();

// A managed key object as known to the gateway engine.  All timestamps are
// POSIX seconds (KMIP Date-Time, type 0x09).
struct KeyRecord {
    std::string id;                                  // Unique Identifier
    std::string name;                                // Name
    KeyState state = KeyState::PreActive;
    UsageMask usageMask = kUsageMaskNone;            // Cryptographic Usage Mask
    uint32_t cryptographicAlgorithm = 0;              // Cryptographic Algorithm enum
    int32_t cryptographicLengthBits = 0;              // Cryptographic Length
    std::vector<uint8_t> keyMaterial;                 // opaque key value (host-managed)

    int64_t initialDate = 0;
    int64_t activationDate = kNoTimestamp;
    int64_t processStartDate = kNoTimestamp;
    int64_t protectStopDate = kNoTimestamp;
    int64_t deactivationDate = kNoTimestamp;
    int64_t compromiseOccurrenceDate = kNoTimestamp;
    int64_t compromiseDate = kNoTimestamp;
    int64_t destroyDate = kNoTimestamp;

    std::string revocationMessage;
    std::vector<Link> links;
    uint64_t revision = 0;

    const Link* findLink(LinkType type) const;
    const Link* findLink(LinkType type, const std::string& objectId) const;
    bool hasLink(LinkType type, const std::string& objectId) const;
    void addLink(Link link); // replaces an existing link of the same type+target
};

// Deterministic-enough key material generator used when the host does not
// supply its own.  Production embedders should inject an HSM/host RNG via
// RekeyOptions::materialGenerator.
using KeyMaterialGenerator = std::function<std::vector<uint8_t>(size_t numBytes,
                                                                 const KeyRecord& predecessor,
                                                                 uint64_t nonce)>;

std::vector<uint8_t> defaultKeyMaterialGenerator(size_t numBytes,
                                               const KeyRecord& predecessor,
                                               uint64_t nonce);

} // namespace kmip_guard
