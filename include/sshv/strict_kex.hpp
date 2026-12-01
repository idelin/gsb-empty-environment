#ifndef SSHV_STRICT_KEX_HPP
#define SSHV_STRICT_KEX_HPP

#include "sshv/error.hpp"
#include "sshv/kexinit.hpp"
#include "sshv/policy.hpp"

#include <array>
#include <cstdint>

namespace sshv {

struct StrictKexConfig {
    // Block SSH_MSG_IGNORE/DEBUG/UNIMPLEMENTED inside the KEX window once the
    // strict contract is armed (joint marker or the direction's own marker).
    bool enforceWindowControls = true;
    // Require the post-NEWKEYS epoch sequence to start at zero under strict.
    bool requireSequenceReset = true;
    // Enforce the RFC 8308 EXT_INFO-first rule after NEWKEYS.
    bool checkExtInfo = true;
};

// Per-direction state of the Strict KEX / Terrapin defense machine.
class StrictKexMachine {
public:
    explicit StrictKexMachine(StrictKexConfig config = StrictKexConfig{});

    // Observe one validated plaintext binary frame in the pre-NEWKEYS epoch.
    // `seq` is the transport sequence number (starting at 0 for the first
    // binary packet of the direction). `kex` must be non-null when type is
    // SSH_MSG_KEXINIT.
    Error onClearPacket(Direction direction,
                        std::uint32_t seq,
                        std::uint8_t messageType,
                        const KexInitMessage* kex);

    // Observe one decrypted packet in the post-NEWKEYS epoch (the crypto
    // termination plane supplies the authenticated sequence number and the
    // inner message type).
    Error onEncrypted(Direction direction, std::uint32_t seq, std::uint8_t messageType);

    // Signal end of a direction's byte stream (used to detect a missing
    // EXT_INFO that was silently stripped).
    Error onStreamEnd(Direction direction);

    const Negotiation& negotiation() const { return negotiation_; }
    bool strictActive() const { return negotiation_.strictEnabled(); }
    Error fatalError() const { return fatal_; }

    // Sequence counters / phase introspection for the data plane and tests.
    std::uint32_t clearExpectedSeq(Direction direction) const;
    std::uint32_t postNewkeysExpectedSeq(Direction direction) const;
    bool newKeysSeen(Direction direction) const;
    bool sequenceResetDone(Direction direction) const;
    bool extInfoAwaiting(Direction direction) const;
    bool extInfoReceived(Direction direction) const;

private:
    enum class ClearPhase {
        ExpectKexInit,  // seq 0 must be KEXINIT
        KexWindow,      // KEXINIT seen, awaiting NEWKEYS
        NewKeysDone,    // NEWKEYS processed; cleartext epoch finished
    };

    struct DirectionState {
        ClearPhase phase = ClearPhase::ExpectKexInit;
        std::uint32_t clearSeq = 0;       // next expected cleartext sequence
        std::uint32_t postSeq = 0;        // next expected encrypted sequence
        bool newKeys = false;
        bool resetDone = false;
        bool strictMarker = false;
        bool strictMarkerFirst = false;
        bool extAdvertised = false;
        bool awaitExtInfo = false;
        bool extReceived = false;
        bool disconnectSeen = false;
    };

    DirectionState& state(Direction direction);
    const DirectionState& state(Direction direction) const;
    void fail(Error error);
    void ingestKexInit(Direction direction, const KexInitMessage& kex);
    void armExtInfo(DirectionState& state);
    static bool isKexWindowMessage(std::uint8_t type);

    StrictKexConfig config_;
    std::array<DirectionState, 2> states_;
    Negotiation negotiation_;
    Error fatal_ = Error::Ok;
};

}  // namespace sshv

#endif  // SSHV_STRICT_KEX_HPP
