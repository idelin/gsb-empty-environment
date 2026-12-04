// SPDX-License-Identifier: MIT
#include "kmip_guard/types.hpp"

#include <array>
#include <chrono>
#include <random>
#include <stdexcept>

namespace kmip_guard {

uint32_t keyStateToWire(KeyState state) noexcept {
    return static_cast<uint32_t>(state);
}

KeyState keyStateFromWire(uint32_t wire) {
    switch (wire) {
        case kmip_tag::kStatePreActive:            return KeyState::PreActive;
        case kmip_tag::kStateActive:                return KeyState::Active;
        case kmip_tag::kStateDeactivated:          return KeyState::Deactivated;
        case kmip_tag::kStateCompromised:          return KeyState::Compromised;
        case kmip_tag::kStateDestroyed:            return KeyState::Destroyed;
        case kmip_tag::kStateDestroyedCompromised:  return KeyState::DestroyedCompromised;
        default:
            throw std::invalid_argument("unknown KMIP State enumeration value: " +
                                        std::to_string(wire));
    }
}

const char* keyStateName(KeyState state) noexcept {
    switch (state) {
        case KeyState::PreActive:             return "Pre-Active";
        case KeyState::Active:                return "Active";
        case KeyState::Deactivated:          return "Deactivated";
        case KeyState::Compromised:          return "Compromised";
        case KeyState::Destroyed:            return "Destroyed";
        case KeyState::DestroyedCompromised:  return "Destroyed Compromised";
    }
    return "Unknown";
}

bool isTerminalState(KeyState state) noexcept {
    return state == KeyState::Destroyed || state == KeyState::DestroyedCompromised;
}

bool maskHasFlag(UsageMask mask, UsageFlag flag) noexcept {
    return (mask & static_cast<UsageMask>(flag)) == static_cast<UsageMask>(flag) &&
           flag != UsageFlag::None;
}

bool isSingleUsageFlag(uint32_t bit) noexcept {
    if (bit == 0 || (bit & (bit - 1)) != 0) return false; // exactly one bit
    return usageFlagFromBit(bit).has_value();
}

std::optional<UsageFlag> usageFlagFromBit(uint32_t bit) noexcept {
    switch (bit) {
        case static_cast<uint32_t>(UsageFlag::Sign):    return UsageFlag::Sign;
        case static_cast<uint32_t>(UsageFlag::Verify):  return UsageFlag::Verify;
        case static_cast<uint32_t>(UsageFlag::Encrypt):  return UsageFlag::Encrypt;
        case static_cast<uint32_t>(UsageFlag::Decrypt):  return UsageFlag::Decrypt;
        case static_cast<uint32_t>(UsageFlag::Wrap):     return UsageFlag::Wrap;
        case static_cast<uint32_t>(UsageFlag::Unwrap):  return UsageFlag::Unwrap;
        case static_cast<uint32_t>(UsageFlag::Derive):  return UsageFlag::Derive;
        case static_cast<uint32_t>(UsageFlag::Mac):      return UsageFlag::Mac;
        default:                                         return std::nullopt;
    }
}

const char* usageFlagName(UsageFlag flag) noexcept {
    switch (flag) {
        case UsageFlag::Sign:    return "Sign";
        case UsageFlag::Verify:  return "Verify";
        case UsageFlag::Encrypt: return "Encrypt";
        case UsageFlag::Decrypt: return "Decrypt";
        case UsageFlag::Wrap:    return "Wrap";
        case UsageFlag::Unwrap:  return "Unwrap";
        case UsageFlag::Derive:  return "Derive";
        case UsageFlag::Mac:     return "MAC";
        case UsageFlag::None:    return "None";
    }
    return "Unknown";
}

UsageClass usageClass(UsageFlag flag) noexcept {
    switch (flag) {
        case UsageFlag::Sign:
        case UsageFlag::Encrypt:
        case UsageFlag::Wrap:
        case UsageFlag::Derive:
        case UsageFlag::Mac:
            return UsageClass::Protection;
        case UsageFlag::Verify:
        case UsageFlag::Decrypt:
        case UsageFlag::Unwrap:
            return UsageClass::Processing;
        case UsageFlag::None:
            return UsageClass::Unknown;
    }
    return UsageClass::Unknown;
}

std::vector<UsageFlag> usageFlagsInMask(UsageMask mask) {
    std::vector<UsageFlag> flags;
    for (uint32_t bit = 1; bit <= 0x80u; bit <<= 1) {
        if ((mask & bit) != 0) {
            if (auto flag = usageFlagFromBit(bit)) flags.push_back(*flag);
        }
    }
    return flags;
}

std::string usageMaskToString(UsageMask mask) {
    if (mask == kUsageMaskNone) return "none";
    std::string out;
    bool first = true;
    for (UsageFlag flag : usageFlagsInMask(mask)) {
        if (!first) out += '|';
        out += usageFlagName(flag);
        first = false;
    }
    // Report any unmodeled high bits so a policy mismatch is visible.
    const UsageMask modeled = kUsageMaskAll;
    if ((mask & ~modeled) != 0) {
        if (!first) out += '|';
        out += "0x" + [mask] {
            static const char* d = "0123456789ABCDEF";
            std::string h;
            for (int i = 7; i >= 0; --i) h.push_back(d[(mask >> (4 * i)) & 0xF]);
            return h;
        }();
    }
    return out;
}

uint32_t revokeReasonToWire(RevokeReason reason) noexcept {
    return static_cast<uint32_t>(reason);
}

RevokeReason revokeReasonFromWire(uint32_t wire) {
    switch (wire) {
        case kmip_tag::kRevokeUnspecified:         return RevokeReason::Unspecified;
        case kmip_tag::kRevokeKeyCompromise:       return RevokeReason::KeyCompromise;
        case kmip_tag::kRevokeCACompromise:        return RevokeReason::CACompromise;
        case kmip_tag::kRevokeAffiliationChanged:  return RevokeReason::AffiliationChanged;
        case kmip_tag::kRevokeSuperseded:          return RevokeReason::Superseded;
        case kmip_tag::kRevokeCessationOfOperation:return RevokeReason::CessationOfOperation;
        case kmip_tag::kRevokePrivilegeRevoked:    return RevokeReason::PrivilegeRevoked;
        default:
            throw std::invalid_argument("unknown KMIP RevocationReason value: " +
                                        std::to_string(wire));
    }
}

const char* revokeReasonName(RevokeReason reason) noexcept {
    switch (reason) {
        case RevokeReason::Unspecified:          return "Unspecified";
        case RevokeReason::KeyCompromise:        return "KeyCompromise";
        case RevokeReason::CACompromise:         return "CACompromise";
        case RevokeReason::AffiliationChanged:   return "AffiliationChanged";
        case RevokeReason::Superseded:           return "Superseded";
        case RevokeReason::CessationOfOperation: return "CessationOfOperation";
        case RevokeReason::PrivilegeRevoked:     return "PrivilegeRevoked";
    }
    return "Unknown";
}

bool isCompromiseRevokeReason(RevokeReason reason) noexcept {
    return reason == RevokeReason::KeyCompromise || reason == RevokeReason::CACompromise;
}

KeyState revokeTargetState(RevokeReason reason) noexcept {
    return isCompromiseRevokeReason(reason) ? KeyState::Compromised
                                           : KeyState::Deactivated;
}

uint32_t linkTypeToWire(LinkType type) noexcept { return static_cast<uint32_t>(type); }

LinkType linkTypeFromWire(uint32_t wire) {
    if (wire == kmip_tag::kLinkPrevious) return LinkType::Previous;
    if (wire == kmip_tag::kLinkNext) return LinkType::Next;
    throw std::invalid_argument("unknown KMIP LinkType value: " + std::to_string(wire));
}

const char* linkTypeName(LinkType type) noexcept {
    return type == LinkType::Previous ? "Previous" : "Next";
}

const Link* KeyRecord::findLink(LinkType type) const {
    for (const Link& link : links) {
        if (link.type == type) return &link;
    }
    return nullptr;
}

const Link* KeyRecord::findLink(LinkType type, const std::string& objectId) const {
    for (const Link& link : links) {
        if (link.type == type && link.linkedObjectId == objectId) return &link;
    }
    return nullptr;
}

bool KeyRecord::hasLink(LinkType type, const std::string& objectId) const {
    return findLink(type, objectId) != nullptr;
}

void KeyRecord::addLink(Link link) {
    for (Link& existing : links) {
        if (existing.type == link.type) {
            existing.linkedObjectId = link.linkedObjectId;
            return;
        }
    }
    links.push_back(std::move(link));
}

std::vector<uint8_t> defaultKeyMaterialGenerator(size_t numBytes,
                                               const KeyRecord& predecessor,
                                               uint64_t nonce) {
    // SplitMix64-style deterministic stream seeded from predecessor material,
    // id, nonce and a time/random component. Hosts embedding this library
    // should replace it with an HSM/OS RNG callback.
    uint64_t seed = 0x9E3779B97F4A7C15ull ^ nonce;
    seed ^= static_cast<uint64_t>(predecessor.id.size() * 0x9E3779B1ull);
    for (unsigned char b : predecessor.keyMaterial) {
        seed = (seed ^ static_cast<uint64_t>(b)) * 0xBF58476D1CE4E5B9ull;
    }
    seed ^= static_cast<uint64_t>(
        std::chrono::duration_cast<std::chrono::nanoseconds>(
            std::chrono::steady_clock::now().time_since_epoch()).count());
    std::random_device rd;
    seed ^= (static_cast<uint64_t>(rd()) << 32) ^ static_cast<uint64_t>(rd());

    auto next64 = [&seed]() -> uint64_t {
        uint64_t z = (seed += 0x9E3779B97F4A7C15ull);
        z = (z ^ (z >> 30)) * 0xBF58476D1CE4E5B9ull;
        z = (z ^ (z >> 27)) * 0x94D049BB133111EBull;
        return z ^ (z >> 31);
    };

    std::vector<uint8_t> material;
    material.reserve(numBytes);
    while (material.size() < numBytes) {
        uint64_t word = next64();
        for (int i = 0; i < 8 && material.size() < numBytes; ++i) {
            material.push_back(static_cast<uint8_t>((word >> (8 * i)) & 0xFF));
        }
    }
    return material;
}

} // namespace kmip_guard
