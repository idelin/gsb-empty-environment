// JoinAccept layout parsing and protocol-downgrade blocking.
#pragma once

#include "lorawan11/types.hpp"

#include <cstdint>

namespace lorawan11 {

// LoRaWAN protocol generations that participate in JoinAccept negotiation.
// Rank order matches release order so numeric comparison implements
// "older < newer".
enum class ProtocolVersion : uint8_t {
    V1_0_2 = 1,
    V1_0_3 = 2,
    V1_0_4 = 3,
    V1_1 = 4,
};

int versionRank(ProtocolVersion version);
const char* protocolVersionToString(ProtocolVersion version);
bool isLoRaWAN11(ProtocolVersion version);

// Structured view of a JoinAccept PHYPayload.
//
// Wire layouts (body lengths exclude MHDR and the trailing MIC):
//   1.0.x: JoinNonce/AppNonce(3) | NetID(3) | DevAddr(4) |
//          DLSettings(1) | RxDelay(1) | CFList(0|16)
//          total PHYPayload = 17 (no CFList) or 33 (with CFList)
//   1.1  : JoinNonce(3) | JoinEUI(8) | DevAddr(4) |
//          DLSettings(1) | RxDelay(1) | CFList(0|16)
//          total PHYPayload = 22 (no CFList) or 38 (with CFList)
struct JoinAcceptInfo {
    ProtocolVersion version = ProtocolVersion::V1_1;
    bool v11Layout = true;
    uint8_t nonce[3] = {};       // JoinNonce / AppNonce in wire order
    uint8_t identity[8] = {};     // 1.1 JoinEUI; 1.0 NetID occupies [0..2]
    uint32_t devAddr = 0;
    uint8_t dlSettings = 0;
    uint8_t rxDelay = 0;
    ByteView cfList;              // empty or exactly 16 octets
    ByteView mic;                 // trailing 4 octets
    ByteView message;             // MHDR | body (MIC input)
    uint8_t mhdrRaw = 0;
};

struct JoinAcceptParseResult {
    Status status = Status::Ok;
    JoinAcceptInfo info{};

    bool ok() const { return status == Status::Ok; }
};

// Auto-detect the generation from the exact wire length and validate every
// structural constraint (MHDR MType=JoinAccept, Major=0, CFList cardinality).
JoinAcceptParseResult parseJoinAccept(const uint8_t* data, std::size_t length);
JoinAcceptParseResult parseJoinAccept(ByteView frame);

// Parse using a version already established by the JoinRequest / policy
// context. A length inconsistent with the declared version is an error.
JoinAcceptParseResult parseJoinAcceptAs(const uint8_t* data, std::size_t length,
                                        ProtocolVersion version);
JoinAcceptParseResult parseJoinAcceptAs(ByteView frame, ProtocolVersion version);

enum class JoinDecision : uint8_t {
    Accepted = 0,
    DowngradeBlocked = 1,
    UnsupportedVersion = 2,
    Malformed = 3,
};

struct JoinEvaluation {
    JoinDecision decision = JoinDecision::Malformed;
    ProtocolVersion offered = ProtocolVersion::V1_1;
    ProtocolVersion floor = ProtocolVersion::V1_1;
    const char* reason = "";

    bool accepted() const { return decision == JoinDecision::Accepted; }
    bool blocked() const { return decision == JoinDecision::DowngradeBlocked; }
};

struct JoinNegotiationPolicy {
    // Minimum generation the MAC engine is willing to negotiate. Default is
    // LoRaWAN 1.1 (fail-closed against 1.0 downgrade).
    ProtocolVersion minimumVersion = ProtocolVersion::V1_1;
    // Explicit legacy interop mode: allow older JoinAccepts but never lower
    // the established session floor.
    bool allowDowngrade = false;
    // Keep a monotonic per-session negotiated version.
    bool trackEstablished = true;
};

// Stateful downgrade guard for one device JoinAccept negotiation. The guard
// is consulted BEFORE any MIC/crypto verification so that a downgrade attempt
// is rejected fail-closed even if the legacy frame would authenticate.
class DowngradeGuard {
public:
    explicit DowngradeGuard(JoinNegotiationPolicy policy = {});

    // Begin (or restart) a join negotiation for a device that supports
    // `sessionVersion` (typically the version signalled by its JoinRequest).
    void beginSession(ProtocolVersion sessionVersion);
    void reset();

    const JoinNegotiationPolicy& policy() const { return policy_; }
    ProtocolVersion establishedVersion() const { return established_; }
    bool hasSession() const { return hasSession_; }

    // Evaluate an offer; on acceptance the established floor advances
    // monotonically to the offered version.
    JoinEvaluation evaluate(const JoinAcceptInfo& accept);
    JoinEvaluation evaluateOffer(ProtocolVersion offered);

    // Pure downgrade test: `offered` is older than `floor`.
    static bool isDowngrade(ProtocolVersion offered, ProtocolVersion floor);

private:
    JoinNegotiationPolicy policy_;
    ProtocolVersion established_ = ProtocolVersion::V1_1;
    bool hasSession_ = false;
};

// One-shot convenience: parse a JoinAccept frame and run the guard. The guard
// state is updated only when the offer is accepted (monotonic negotiation).
JoinEvaluation negotiateJoinAccept(DowngradeGuard& guard,
                                 const uint8_t* data, std::size_t length,
                                 JoinAcceptParseResult* parsedOut = nullptr);
JoinEvaluation negotiateJoinAccept(DowngradeGuard& guard, ByteView frame,
                                 JoinAcceptParseResult* parsedOut = nullptr);

}  // namespace lorawan11
