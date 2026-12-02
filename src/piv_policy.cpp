#include "pivguard/piv_policy.hpp"

namespace pivguard {

bool SlotPolicyEntry::allowsAlgorithm(std::uint8_t algorithmId) const {
    for (std::uint8_t allowed : allowedAlgorithms) {
        if (allowed == algorithmId) {
            return true;
        }
    }
    return false;
}

const std::vector<SlotPolicyEntry>& slotPolicyTable() {
    // Algorithm ids per NIST SP 800-73-4:
    //   0x07 RSA-2048, 0x11 ECC P-256, 0x14 ECC P-384.
    // All four standard PIV slots accept these asymmetric algorithms; the
    // security distinction enforced here is PIN protection and slot identity.
    static const std::vector<SlotPolicyEntry> table = {
        {0x9A, "PIV Authentication", SlotRole::PivAuthentication, true,
         {0x07, 0x11, 0x14}},
        {0x9C, "Digital Signature", SlotRole::DigitalSignature, true,
         {0x07, 0x11, 0x14}},
        {0x9D, "Key Management", SlotRole::KeyManagement, true,
         {0x07, 0x11, 0x14}},
        {0x9E, "Card Authentication", SlotRole::CardAuthentication, false,
         {0x07, 0x11, 0x14}},
    };
    return table;
}

const SlotPolicyEntry* findSlotPolicy(std::uint8_t keyReference) {
    for (const SlotPolicyEntry& entry : slotPolicyTable()) {
        if (entry.keyReference == keyReference) {
            return &entry;
        }
    }
    return nullptr;
}

const char* algorithmName(std::uint8_t algorithmId) {
    switch (algorithmId) {
        case 0x07: return "RSA-2048";
        case 0x11: return "ECC P-256";
        case 0x14: return "ECC P-384";
        default: return "Unknown algorithm";
    }
}

const char* slotName(std::uint8_t keyReference) {
    const SlotPolicyEntry* entry = findSlotPolicy(keyReference);
    return entry != nullptr ? entry->name : "Unknown key reference";
}

VerifyResult checkSlotAlgorithmPolicy(std::uint8_t algorithmId,
                                      std::uint8_t keyReference) {
    const SlotPolicyEntry* slot = findSlotPolicy(keyReference);
    if (slot == nullptr) {
        return VerifyResult::failure(
            ErrorCode::UnknownKeyReference,
            "P2 key reference is not in the PIV slot policy table",
            "P2=0x" + toHex(&keyReference, 1));
    }
    bool knownAlgorithm = false;
    for (std::uint8_t allowed : slot->allowedAlgorithms) {
        if (allowed == algorithmId) {
            knownAlgorithm = true;
            break;
        }
    }
    if (!knownAlgorithm) {
        // Distinguish an algorithm id we recognize globally from a truly unknown
        // one to give precise structured codes.
        const bool globallyKnown = algorithmName(algorithmId) != nullptr &&
                                   std::string(algorithmName(algorithmId)) !=
                                       "Unknown algorithm";
        return VerifyResult::failure(
            globallyKnown ? ErrorCode::SlotAlgorithmMismatch
                          : ErrorCode::UnknownAlgorithm,
            "P1 algorithm id is not permitted for the requested P2 slot",
            "P1=0x" + toHex(&algorithmId, 1) + " (" + algorithmName(algorithmId) +
                "), P2=0x" + toHex(&keyReference, 1) + " (" + slot->name + ")");
    }
    return VerifyResult::success(
        std::string(slot->name) + " accepts " + algorithmName(algorithmId));
}

bool slotRequiresPin(std::uint8_t keyReference) {
    const SlotPolicyEntry* slot = findSlotPolicy(keyReference);
    return slot != nullptr && slot->pinProtected;
}

}  // namespace pivguard
