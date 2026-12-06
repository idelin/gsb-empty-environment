#pragma once

#include <array>
#include <cstdint>

#include "gpon/aes.hpp"
#include "gpon/counter.hpp"
#include "gpon/ploam.hpp"
#include "gpon/result.hpp"
#include "gpon/secure.hpp"

namespace gponsec {

// Lifetime phase of the PLOAM key-activation state machine.
//
// Transitions (mirroring G.984.3 clauses 12.3/12.4):
//   NoKey -> ExchangeOpen        OLT sends Request_Key
//   ExchangeOpen -> ShadowReady  ONU generates key into shadow register /
//                                OLT reassembles both key fragments
//   ShadowReady -> SwitchScheduled  Key_Switching_Time carries target SFC
//   SwitchScheduled -> Active    frame with target SFC begins: shadow is
//                                promoted to active and old material zeroized
//   Active -> ExchangeOpen       next rekey cycle
enum class KeyPhase : uint8_t {
    NoKey = 0,
    Active,
    ExchangeOpen,
    ShadowReady,
    SwitchScheduled
};

const char* keyPhaseName(KeyPhase phase);

// A key slot bundles the 128-bit key with its expanded AES schedule.
// zeroize() wipes both the raw key and every round key so expired key
// material cannot be recovered from engine memory.
class KeySlot {
public:
    KeySlot() = default;

    void load(const Key128& key, uint64_t generation);
    void zeroize();
    bool valid() const { return valid_; }
    bool isZeroized() const;

    const SecureKey& secureKey() const { return key_; }
    const Key128& keyBytes() const { return key_.bytes(); }
    const Aes& cipher() const { return cipher_; }
    uint64_t generation() const { return generation_; }

private:
    SecureKey key_;
    Aes cipher_;
    uint64_t generation_ = 0;
    bool valid_ = false;
};

struct KeySwitchEvent {
    bool switched = false;       // a promotion happened at this frame
    uint64_t generation = 0;     // generation of the newly active key
    uint8_t keyIndex = 0;        // wire Key_Index of the activated key
    uint32_t targetSfc = 0;      // SFC at which the switch occurred
    uint64_t zeroizationCount = 0; // cumulative material zeroizations
};

struct SwitchTimeAcceptance {
    Status status;
    bool duplicate = false; // identical SwitchTime already scheduled
};

// Collects the two (redundantly transmitted) Encryption_Key fragments on the
// OLT side and validates consistency of repeated copies.
class KeyFragmentCollector {
public:
    void reset();

    // Feeds one parsed fragment. Returns FragmentIncomplete while pieces are
    // still missing; FragmentConflict if repeated copies disagree.
    Status collect(const ploam::KeyFragment& fragment, bool& complete);

    bool complete() const { return haveFirst_ && haveSecond_; }
    uint8_t keyIndex() const { return keyIndex_; }
    unsigned copyCount(uint8_t fragmentIndex) const;
    Key128 assembledKey() const;

private:
    bool haveFirst_ = false;
    bool haveSecond_ = false;
    uint8_t keyIndex_ = 0;
    bool keyIndexKnown_ = false;
    std::array<uint8_t, ploam::KEY_PART_SIZE> first_{};
    std::array<uint8_t, ploam::KEY_PART_SIZE> second_{};
    unsigned firstCopies_ = 0;
    unsigned secondCopies_ = 0;
};

// Two-register key activation manager (active_key_reg + shadow_key_reg) used
// by both the OLT and ONU halves of the engine.
class KeyActivationManager {
public:
    KeyActivationManager() = default;

    KeyPhase phase() const { return phase_; }
    const KeySlot& activeSlot() const { return active_; }
    const KeySlot& shadowSlot() const { return shadow_; }
    bool hasActiveKey() const { return active_.valid(); }

    uint8_t activeKeyIndex() const { return activeKeyIndex_; }
    uint8_t pendingKeyIndex() const { return pendingKeyIndex_; }
    uint32_t switchTargetSfc() const { return switchTargetSfc_; }
    bool switchTargetArmed() const { return phase_ == KeyPhase::SwitchScheduled; }

    uint64_t generation() const { return generation_; }
    uint64_t activationCount() const { return activationCount_; }
    uint64_t zeroizationCount() const { return zeroizationCount_; }
    unsigned acknowledgeCount() const { return acknowledgeCount_; }

    // OLT: mark the start of a key exchange (Request_Key about to be sent).
    Status oltBeginExchange();

    // OLT: ingest Encryption_Key fragments; when both pieces are consistent
    // the assembled key is stored in the shadow register.
    Status oltCollectFragment(const ploam::KeyFragment& fragment);
    bool oltShadowReady() const { return shadow_.valid(); }
    const KeyFragmentCollector& collector() const { return collector_; }

    // ONU: accept the key it generated in response to Request_Key and store
    // it in its shadow register. The returned index is the Key_Index that
    // must be carried by the Encryption_Key fragments.
    uint8_t onuAcceptGeneratedKey(const Key128& key);

    // OLT: arm the switch at an explicit target SFC (or auto = current + lead).
    Status oltScheduleSwitch(uint8_t keyIndex, uint32_t currentSfc,
                              uint32_t targetSfc);
    static uint32_t scheduleTarget(uint32_t currentSfc, uint32_t leadFrames);

    // ONU: process a Key_Switching_Time PLOAM (idempotent for repeated copies).
    SwitchTimeAcceptance onuReceiveSwitchTime(uint8_t keyIndex, uint32_t targetSfc,
                                               uint32_t currentSfc);

    // Count an upstream ACK received by the OLT.
    void noteAcknowledge(uint8_t referencedType, uint8_t keyIndex);

    // Called once per GTC frame with the frame's validated SFC. Performs the
    // atomic shadow -> active promotion exactly at the target frame and
    // zeroizes the previous active key plus the shadow residual.
    KeySwitchEvent onFrame(uint32_t sfc);

    // Zeroize all key material and return to NoKey.
    void reset();

    // Validates that `target` is a future 30-bit SFC relative to `current`
    // using wrap-aware modular distance.
    static Status validateSwitchTarget(uint32_t currentSfc, uint32_t targetSfc,
                                         uint32_t maxLead = GPON_SFC_MOD / 2);

private:
    void zeroizeSlot(KeySlot& slot);

    KeyPhase phase_ = KeyPhase::NoKey;
    KeySlot active_;
    KeySlot shadow_;

    uint8_t activeKeyIndex_ = 0;
    uint8_t pendingKeyIndex_ = 0;
    uint8_t onuNextKeyIndex_ = 0; // ONU assigns Key_Index starting at 0

    uint32_t switchTargetSfc_ = 0;

    uint64_t generation_ = 0;
    uint64_t activationCount_ = 0;
    uint64_t zeroizationCount_ = 0;
    unsigned acknowledgeCount_ = 0;

    KeyFragmentCollector collector_;
};

} // namespace gponsec
