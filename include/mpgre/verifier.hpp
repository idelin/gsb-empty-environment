#ifndef MPGRE_VERIFIER_HPP
#define MPGRE_VERIFIER_HPP

#include "mpgre/authority.hpp"
#include "mpgre/error.hpp"
#include "mpgre/replay.hpp"

#include <array>
#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

namespace mpgre {

// Tunable strictness knobs. The defaults implement the hardened PE policy
// described by the task: key-bound tunnels, depth cap, no TTL-zero labels,
// reserved-label rejection, tenant label/prefix binding and no nested tunnels.
struct Policy {
    std::uint8_t maxLabelDepth = kDefaultMaxLabelDepth; // hard cap, inclusive
    bool verifyOuterIpChecksum = true;
    bool rejectFragmentedOuter = true;
    bool requireGreKey = true;       // K=1 mandatory and must authorize
    bool enforceReplayWindow = true; // S=1 sequences feed the sliding window
    bool rejectReservedLabels = true; // reject labels 0..15 for untrusted peers
    // When true, reserved labels are also rejected on trusted tunnels.
    bool rejectReservedLabelsForTrusted = true;
    bool enforceVpnLabelRegistry = true; // bottom label must belong to tunnel VRF
    bool rejectNestedTunnels = true;
    bool verifyInnerSourcePrefix = true;
    std::uint32_t replayWindowSize = 64U;
};

struct MplsLabel {
    std::uint32_t label = 0;  // 20-bit Label field
    std::uint8_t tc = 0;     // 3-bit Traffic Class (EXP)
    std::uint8_t ttl = 0;    // 8-bit TTL
    bool bottom = false;     // Bottom-of-Stack (S) bit
    std::size_t offset = 0;  // byte offset of this label word from packet start
};

// Parsed view of a packet, populated even when verification fails so callers
// can log how far the parser progressed.
struct ParsedPacket {
    std::uint8_t outerIpVersion = 0;
    std::uint8_t outerIhlBytes = 0;
    std::uint16_t outerTotalLength = 0;
    std::uint32_t outerSourceIp = 0;
    std::uint32_t outerDestinationIp = 0;
    std::uint8_t outerProtocol = 0;

    bool greC = false;
    bool greK = false;
    bool greS = false;
    std::uint16_t greFlags = 0;
    std::uint16_t greProtocol = 0;
    std::uint16_t greChecksum = 0;
    std::uint32_t greKey = 0;
    std::uint32_t greSequence = 0;
    std::size_t greOffset = 0;
    std::size_t greHeaderLength = 0;

    std::vector<MplsLabel> labels;
    std::size_t mplsStackLength = 0;

    std::uint8_t innerVersion = 0;
    std::uint8_t innerSourceFamily = 0; // 4 or 6
    std::array<std::uint8_t, 16> innerSource{}; // network-order bytes
    std::array<std::uint8_t, 16> innerDestination{};
    std::uint16_t innerTotalLength = 0;

    std::uint32_t matchedVrf = kNoVrf;
    std::uint32_t bottomVpnLabel = 0;
};

struct VerificationResult {
    VerifyError error = VerifyError::Ok;
    std::string message;
    ParsedPacket packet;

    bool ok() const noexcept { return error == VerifyError::Ok; }
};

// Stateless-with-respect-to-packets verifier. The Authority must outlive the
// Verifier. Replay state is kept per flow and is internally synchronized.
class Verifier {
public:
    Verifier(const Authority& authority, Policy policy = Policy{});

    VerificationResult verify(const std::uint8_t* packet, std::size_t length) const;
    VerificationResult verify(const std::vector<std::uint8_t>& packet) const;

    void resetReplay();

private:
    const Authority& authority_;
    Policy policy_;
    mutable ReplayTracker replay_;
};

} // namespace mpgre

#endif // MPGRE_VERIFIER_HPP
