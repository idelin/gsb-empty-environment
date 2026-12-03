#include "lorawan11/join.hpp"

#include "lorawan11/frame.hpp"

#include <cstring>

namespace lorawan11 {

int versionRank(ProtocolVersion version) {
    return static_cast<int>(version);
}

const char* protocolVersionToString(ProtocolVersion version) {
    switch (version) {
        case ProtocolVersion::V1_0_2: return "LoRaWAN 1.0.2";
        case ProtocolVersion::V1_0_3: return "LoRaWAN 1.0.3";
        case ProtocolVersion::V1_0_4: return "LoRaWAN 1.0.4";
        case ProtocolVersion::V1_1: return "LoRaWAN 1.1";
    }
    return "Unknown";
}

bool isLoRaWAN11(ProtocolVersion version) {
    return version == ProtocolVersion::V1_1;
}

namespace {

constexpr std::size_t kJoinMicSize = 4;
constexpr std::size_t kCfListSize = 16;

JoinAcceptParseResult parseWithVersion(const uint8_t* data, std::size_t length,
                                      ProtocolVersion version, bool strictVersion) {
    JoinAcceptParseResult result;
    if (data == nullptr || length < 5) {
        result.status = Status::TruncatedJoinAccept;
        return result;
    }

    JoinAcceptInfo& info = result.info;
    info.mhdrRaw = data[0];
    const Mhdr mhdr = Mhdr::parse(data[0]);
    if (mhdr.major != 0 || mhdr.mtype != MType::JoinAccept) {
        result.status = Status::BadMhdr;
        return result;
    }

    const bool v11 = version == ProtocolVersion::V1_1;
    info.version = version;
    info.v11Layout = v11;

    // Fixed body prefix sizes: 1.0 = nonce(3)+netid(3)+addr(4)+settings(1)+delay(1) = 12
    //                         1.1 = nonce(3)+joineui(8)+addr(4)+settings(1)+delay(1) = 17
    const std::size_t fixedBody = v11 ? 17u : 12u;
    const std::size_t minTotal = 1u + fixedBody + kJoinMicSize;  // 22 / 17
    if (length < minTotal) {
        result.status = Status::TruncatedJoinAccept;
        return result;
    }

    const std::size_t bodyWithMic = length - 1u;  // bytes after MHDR
    const std::size_t bodyLength = bodyWithMic - kJoinMicSize;
    const std::size_t cfListLength = bodyLength - fixedBody;

    // CFList is either absent or exactly 16 octets.
    if (cfListLength != 0 && cfListLength != kCfListSize) {
        result.status = Status::BadJoinAcceptLayout;
        return result;
    }

    if (strictVersion) {
        // Auto-detection cross-checks the length-derived generation.
        const ProtocolVersion detected =
            (length == 22 || length == 38) ? ProtocolVersion::V1_1
                                           : ProtocolVersion::V1_0_4;
        if (detected != version) {
            result.status = Status::BadJoinAcceptLayout;
            return result;
        }
    }

    const uint8_t* body = data + 1;
    std::memcpy(info.nonce, body, 3);

    if (v11) {
        std::memcpy(info.identity, body + 3, 8);  // JoinEUI wire order
        info.devAddr = loadLe32(body + 11);
        info.dlSettings = body[15];
        info.rxDelay = body[16];
        if (cfListLength == kCfListSize) {
            info.cfList = ByteView(body + 17, kCfListSize);
        }
    } else {
        std::memcpy(info.identity, body + 3, 3);  // NetID in first 3 bytes
        info.devAddr = loadLe32(body + 6);
        info.dlSettings = body[10];
        info.rxDelay = body[11];
        if (cfListLength == kCfListSize) {
            info.cfList = ByteView(body + 12, kCfListSize);
        }
    }

    info.mic = ByteView(data + length - kJoinMicSize, kJoinMicSize);
    info.message = ByteView(data, length - kJoinMicSize);
    result.status = Status::Ok;
    return result;
}

}  // namespace

JoinAcceptParseResult parseJoinAccept(const uint8_t* data, std::size_t length) {
    // Length-based generation detection (ciphertext preserves plaintext length).
    ProtocolVersion detected;
    if (length == 22 || length == 38) {
        detected = ProtocolVersion::V1_1;
    } else if (length == 17 || length == 33) {
        detected = ProtocolVersion::V1_0_4;  // legacy 1.0.x layout family
    } else {
        // Let the strict parser report the precise structural error using the
        // closest family; it re-validates CFList cardinality.
        detected = (length >= 22) ? ProtocolVersion::V1_1
                                  : ProtocolVersion::V1_0_4;
    }
    return parseWithVersion(data, length, detected, /*strictVersion=*/true);
}

JoinAcceptParseResult parseJoinAccept(ByteView frame) {
    return parseJoinAccept(frame.data(), frame.size());
}

JoinAcceptParseResult parseJoinAcceptAs(const uint8_t* data, std::size_t length,
                                        ProtocolVersion version) {
    return parseWithVersion(data, length, version, /*strictVersion=*/false);
}

JoinAcceptParseResult parseJoinAcceptAs(ByteView frame, ProtocolVersion version) {
    return parseJoinAcceptAs(frame.data(), frame.size(), version);
}

DowngradeGuard::DowngradeGuard(JoinNegotiationPolicy policy)
    : policy_(policy), established_(policy.minimumVersion) {}

void DowngradeGuard::beginSession(ProtocolVersion sessionVersion) {
    // The deployment policy floor always applies; a session may only raise it.
    established_ = versionRank(sessionVersion) > versionRank(policy_.minimumVersion)
                       ? sessionVersion
                       : policy_.minimumVersion;
    hasSession_ = true;
}

void DowngradeGuard::reset() {
    established_ = policy_.minimumVersion;
    hasSession_ = false;
}

bool DowngradeGuard::isDowngrade(ProtocolVersion offered, ProtocolVersion floor) {
    return versionRank(offered) < versionRank(floor);
}

JoinEvaluation DowngradeGuard::evaluateOffer(ProtocolVersion offered) {
    JoinEvaluation evaluation;
    evaluation.offered = offered;

    const ProtocolVersion sessionFloor =
        hasSession_ ? established_ : policy_.minimumVersion;
    evaluation.floor = policy_.trackEstablished ? sessionFloor
                                               : policy_.minimumVersion;

    if (offered != ProtocolVersion::V1_0_2 &&
        offered != ProtocolVersion::V1_0_3 &&
        offered != ProtocolVersion::V1_0_4 &&
        offered != ProtocolVersion::V1_1) {
        evaluation.decision = JoinDecision::UnsupportedVersion;
        evaluation.reason = "unknown LoRaWAN protocol version";
        return evaluation;
    }

    if (isDowngrade(offered, evaluation.floor) && !policy_.allowDowngrade) {
        evaluation.decision = JoinDecision::DowngradeBlocked;
        evaluation.reason =
            "JoinAccept offers an older LoRaWAN version than the negotiated floor";
        return evaluation;
    }

    evaluation.decision = JoinDecision::Accepted;
    evaluation.reason = policy_.allowDowngrade &&
                             isDowngrade(offered, evaluation.floor)
                             ? "legacy JoinAccept accepted in explicit interop mode"
                             : "JoinAccept version accepted";

    // Monotonic negotiation: a newer offer raises the floor; a legacy offer in
    // interop mode must never lower it.
    if (policy_.trackEstablished && versionRank(offered) > versionRank(established_)) {
        established_ = offered;
    }
    hasSession_ = true;
    return evaluation;
}

JoinEvaluation DowngradeGuard::evaluate(const JoinAcceptInfo& accept) {
    return evaluateOffer(accept.version);
}

JoinEvaluation negotiateJoinAccept(DowngradeGuard& guard,
                                 const uint8_t* data, std::size_t length,
                                 JoinAcceptParseResult* parsedOut) {
    JoinAcceptParseResult parsed = parseJoinAccept(data, length);
    if (parsedOut != nullptr) {
        *parsedOut = parsed;
    }
    if (!parsed.ok()) {
        JoinEvaluation evaluation;
        evaluation.decision = JoinDecision::Malformed;
        evaluation.reason = statusToString(parsed.status);
        return evaluation;
    }
    return guard.evaluate(parsed.info);
}

JoinEvaluation negotiateJoinAccept(DowngradeGuard& guard, ByteView frame,
                                 JoinAcceptParseResult* parsedOut) {
    return negotiateJoinAccept(guard, frame.data(), frame.size(), parsedOut);
}

}  // namespace lorawan11
