#include "gsb/challenge.hpp"

#include "gsb/crypto.hpp"

#include <cstring>
#include <vector>

namespace gsb {

namespace {

// Domain separation labels keep the two proof directions and the protocol
// version unambiguous.
constexpr char kDeviceProofLabel[] = "GSB-SL2/DEVICE-PROOF/v1";
constexpr char kHostProofLabel[] = "GSB-SL2/HOST-PROOF/v1";

void appendBytes(std::vector<uint8_t>& message, const void* data,
                 std::size_t length) {
    const auto* bytes = static_cast<const uint8_t*>(data);
    message.insert(message.end(), bytes, bytes + length);
}

void appendRouteLe64(std::vector<uint8_t>& message, RouteString route) {
    uint8_t encoded[8];
    for (int i = 0; i < 8; ++i) {
        encoded[i] = static_cast<uint8_t>((route >> (8 * i)) & 0xFFu);
    }
    appendBytes(message, encoded, sizeof(encoded));
}

std::vector<uint8_t> buildTranscriptMessage(const char* label,
                                             const ChallengeTranscript& t) {
    std::vector<uint8_t> message;
    message.reserve(std::strlen(label) + kNonceSize + kChallengeSize * 2 +
                    sizeof(RouteString) + 16);
    appendBytes(message, label, std::strlen(label));
    appendBytes(message, t.nonce.data(), t.nonce.size());
    appendBytes(message, t.host_challenge.data(), t.host_challenge.size());
    appendBytes(message, t.device_challenge.data(), t.device_challenge.size());
    appendRouteLe64(message, t.route);
    appendBytes(message, t.uuid.bytes.data(), t.uuid.bytes.size());
    return message;
}

} // namespace

Mac deviceResponseMac(const DeviceKey& key,
                      const ChallengeTranscript& transcript) {
    std::vector<uint8_t> message =
        buildTranscriptMessage(kDeviceProofLabel, transcript);
    return hmacSha256(key.data(), key.size(), message.data(), message.size());
}

Mac hostResponseMac(const DeviceKey& key,
                    const ChallengeTranscript& transcript) {
    std::vector<uint8_t> message =
        buildTranscriptMessage(kHostProofLabel, transcript);
    return hmacSha256(key.data(), key.size(), message.data(), message.size());
}

Sl2ChallengeBroker::Sl2ChallengeBroker(RandomSource& random)
    : random_(random) {}

Result<ChallengeInitiation> Sl2ChallengeBroker::begin(RouteString route,
                                                      const Uuid& uuid) {
    ChallengeSession session{};
    session.session_id = next_session_id_++;
    session.sequence = next_sequence_++;
    session.route = route;
    session.uuid = uuid;
    session.phase = ChallengePhase::PendingDeviceResponse;

    // Fresh single-session nonce and 32-byte host challenge.
    random_.fill(session.nonce.data(), session.nonce.size());
    random_.fill(session.host_challenge.data(), session.host_challenge.size());

    sessions_.push_back(session);

    ChallengeInitiation initiation;
    initiation.session_id = session.session_id;
    initiation.nonce = session.nonce;
    initiation.host_challenge = session.host_challenge;
    return Result<ChallengeInitiation>::success(std::move(initiation));
}

ChallengeSession* Sl2ChallengeBroker::findSession(uint64_t session_id) {
    for (ChallengeSession& session : sessions_) {
        if (session.session_id == session_id) return &session;
    }
    return nullptr;
}

const ChallengeSession* Sl2ChallengeBroker::session(uint64_t session_id) const {
    for (const ChallengeSession& session : sessions_) {
        if (session.session_id == session_id) return &session;
    }
    return nullptr;
}

Result<DeviceResponseResult> Sl2ChallengeBroker::submitDeviceResponse(
    uint64_t session_id,
    const DeviceKey& key,
    const Challenge& device_challenge,
    const Mac& device_mac) {
    ChallengeSession* session = findSession(session_id);
    if (session == nullptr) {
        return Result<DeviceResponseResult>::failure(
            Error::UnknownChallengeSession);
    }

    if (session->phase == ChallengePhase::DeviceProofVerified ||
        session->phase == ChallengePhase::MutualConfirmed) {
        // The session was already consumed: replaying the same proof is a
        // replay attack.
        return Result<DeviceResponseResult>::failure(Error::ChallengeReplayed);
    }
    if (session->phase != ChallengePhase::PendingDeviceResponse) {
        return Result<DeviceResponseResult>::failure(
            Error::ChallengeStateInvalid);
    }

    ChallengeTranscript transcript;
    transcript.route = session->route;
    transcript.uuid = session->uuid;
    transcript.nonce = session->nonce;
    transcript.host_challenge = session->host_challenge;
    transcript.device_challenge = device_challenge;

    const Mac expected = deviceResponseMac(key, transcript);
    if (!constantTimeEquals(expected.data(), device_mac.data(), kMacSize)) {
        session->phase = ChallengePhase::Rejected;
        return Result<DeviceResponseResult>::failure(Error::ChallengeMismatch);
    }

    session->device_challenge = device_challenge;
    session->device_mac = device_mac;
    session->host_mac = hostResponseMac(key, transcript);
    session->phase = ChallengePhase::DeviceProofVerified;

    DeviceResponseResult result;
    result.host_mac = session->host_mac;
    return Result<DeviceResponseResult>::success(std::move(result));
}

Status Sl2ChallengeBroker::confirmMutual(uint64_t session_id) {
    ChallengeSession* session = findSession(session_id);
    if (session == nullptr) {
        return Status::failure(Error::UnknownChallengeSession);
    }
    if (session->phase == ChallengePhase::MutualConfirmed) {
        return Status::failure(Error::ChallengeReplayed);
    }
    if (session->phase != ChallengePhase::DeviceProofVerified) {
        return Status::failure(Error::ChallengeStateInvalid);
    }
    session->phase = ChallengePhase::MutualConfirmed;
    return Status::success();
}

std::size_t Sl2ChallengeBroker::invalidateForRoute(RouteString route) {
    std::size_t removed = 0;
    for (auto it = sessions_.begin(); it != sessions_.end();) {
        if (it->route == route) {
            it = sessions_.erase(it);
            ++removed;
        } else {
            ++it;
        }
    }
    return removed;
}

std::size_t Sl2ChallengeBroker::invalidateAll() {
    const std::size_t removed = sessions_.size();
    sessions_.clear();
    return removed;
}

} // namespace gsb
