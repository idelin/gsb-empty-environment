// PIV key-slot / algorithm identifier policy (NIST SP 800-73-4 key references).
#pragma once

#include "pivguard/result.hpp"

#include <cstdint>
#include <string>
#include <vector>

namespace pivguard {

enum class SlotRole {
    PivAuthentication,   // 0x9A — PIN-protected primary authentication
    DigitalSignature,    // 0x9C — PIN-protected signing
    KeyManagement,       // 0x9D — PIN-protected key agreement / management
    CardAuthentication,  // 0x9E — PIN-free card authentication
    Unknown,
};

struct SlotPolicyEntry {
    std::uint8_t keyReference;  // P2
    const char* name;
    SlotRole role;
    bool pinProtected;
    std::vector<std::uint8_t> allowedAlgorithms;  // P1 ids

    bool allowsAlgorithm(std::uint8_t algorithmId) const;
};

// Static policy table covering the slots and algorithm ids required by the
// task. Unknown P2/P1 are rejected rather than guessed.
const std::vector<SlotPolicyEntry>& slotPolicyTable();

const SlotPolicyEntry* findSlotPolicy(std::uint8_t keyReference);

const char* algorithmName(std::uint8_t algorithmId);
const char* slotName(std::uint8_t keyReference);

// Validate a GENERAL AUTHENTICATE P1/P2 pair against the policy table.
// Returns UnknownKeyReference / UnknownAlgorithm / SlotAlgorithmMismatch.
VerifyResult checkSlotAlgorithmPolicy(std::uint8_t algorithmId,
                                       std::uint8_t keyReference);

// True when the slot is one of the PIN-protected identity/signing/key
// management references (9A/9C/9D). 9E is the PIN-free card auth slot.
bool slotRequiresPin(std::uint8_t keyReference);

}  // namespace pivguard
