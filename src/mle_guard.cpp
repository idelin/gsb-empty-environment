#include "mle_guard/mle_guard.hpp"

#include <algorithm>
#include <limits>
#include <utility>

namespace mle_guard {

const char* rejectReasonName(RejectReason reason) noexcept {
    switch (reason) {
        case RejectReason::None:
            return "None";
        case RejectReason::EmptyFrame:
            return "EmptyFrame";
        case RejectReason::UnknownSecuritySuite:
            return "UnknownSecuritySuite";
        case RejectReason::PlaintextCommandNotAllowed:
            return "PlaintextCommandNotAllowed";
        case RejectReason::MissingCcmCallback:
            return "MissingCcmCallback";
        case RejectReason::AuxHeaderTruncated:
            return "AuxHeaderTruncated";
        case RejectReason::InvalidSecurityControl:
            return "InvalidSecurityControl";
        case RejectReason::ProtectedPayloadTruncated:
            return "ProtectedPayloadTruncated";
        case RejectReason::MleCommandTruncated:
            return "MleCommandTruncated";
        case RejectReason::CcmAuthenticationFailed:
            return "CcmAuthenticationFailed";
        case RejectReason::TlvHeaderTruncated:
            return "TlvHeaderTruncated";
        case RejectReason::ExtendedLengthTruncated:
            return "ExtendedLengthTruncated";
        case RejectReason::TlvLengthOverflow:
            return "TlvLengthOverflow";
        case RejectReason::TlvValueTruncated:
            return "TlvValueTruncated";
        case RejectReason::DuplicateCriticalTlv:
            return "DuplicateCriticalTlv";
        case RejectReason::InvalidSourceAddressTlv:
            return "InvalidSourceAddressTlv";
        case RejectReason::SourceAddressMismatch:
            return "SourceAddressMismatch";
        case RejectReason::InvalidChallengeTlv:
            return "InvalidChallengeTlv";
        case RejectReason::InvalidResponseTlv:
            return "InvalidResponseTlv";
        case RejectReason::InvalidLeaderDataTlv:
            return "InvalidLeaderDataTlv";
        case RejectReason::InvalidMleFrameCounterTlv:
            return "InvalidMleFrameCounterTlv";
        case RejectReason::ResponseWithoutChallenge:
            return "ResponseWithoutChallenge";
        case RejectReason::ChallengeAddressMismatch:
            return "ChallengeAddressMismatch";
        case RejectReason::ChallengeExpired:
            return "ChallengeExpired";
        case RejectReason::LinkAcceptWithoutChallenge:
            return "LinkAcceptWithoutChallenge";
        case RejectReason::StaleKeySequence:
            return "StaleKeySequence";
        case RejectReason::CounterSaturated:
            return "CounterSaturated";
        case RejectReason::CounterReplay:
            return "CounterReplay";
        case RejectReason::InternalError:
            return "InternalError";
    }
    return "UnknownRejectReason";
}

bool eui64Equal(const Eui64& left, const Eui64& right) noexcept {
    return left == right;
}

const Tlv* findTlv(const std::vector<Tlv>& tlvs, TlvType type) {
    const uint8_t wanted = static_cast<uint8_t>(type);
    for (const Tlv& tlv : tlvs) {
        if (tlv.type == wanted) {
            return &tlv;
        }
    }
    return nullptr;
}

const Tlv* VerificationResult::findTlv(TlvType type) const {
    return mle_guard::findTlv(tlvs, type);
}

bool decodeAuxSecurityHeader(ByteView frame, size_t offset,
                             AuxSecurityHeader& header,
                             RejectReason& error) {
    if (offset > frame.size() ||
        frame.size() - offset < kAuxSecurityHeaderSize) {
        error = RejectReason::AuxHeaderTruncated;
        return false;
    }

    const uint8_t* p = frame.data() + offset;
    header.security_control = p[0];
    header.security_level = static_cast<uint8_t>(p[0] & 0x07);
    header.key_id_mode = static_cast<uint8_t>((p[0] >> 3) & 0x03);
    header.frame_counter = loadLe32(p + 1);
    header.key_source = loadBe32(p + 5);
    header.key_index = p[9];
    error = RejectReason::None;
    return true;
}

std::array<uint8_t, kCcmNonceSize> buildCcmNonce(
    const Eui64& source_address, uint32_t frame_counter,
    uint8_t security_level) {
    std::array<uint8_t, kCcmNonceSize> nonce{};
    for (size_t i = 0; i < source_address.size(); ++i) {
        nonce[i] = source_address[i];
    }
    storeLe32(nonce.data() + 8, frame_counter);
    nonce[12] = security_level;
    return nonce;
}

bool parseTlvSequence(ByteView payload, std::vector<Tlv>& output,
                      RejectReason& error, std::string* detail) {
    output.clear();
    size_t position = 0;

    while (position < payload.size()) {
        if (payload.size() - position < 2) {
            error = RejectReason::TlvHeaderTruncated;
            if (detail != nullptr) {
                *detail = "TLV type/length header is truncated";
            }
            return false;
        }

        const uint8_t type = payload[position];
        const uint8_t length_marker = payload[position + 1];
        size_t header_size = 2;
        uint16_t length = length_marker;

        if (length_marker == 0xFF) {
            if (payload.size() - position < 4) {
                error = RejectReason::ExtendedLengthTruncated;
                if (detail != nullptr) {
                    *detail = "0xFF length escape is missing its 2-byte big-endian length";
                }
                return false;
            }
            length = loadBe16(payload.data() + position + 2);
            header_size = 4;
        }

        const size_t value_offset = position + header_size;
        if (length > payload.size() - value_offset) {
            error = RejectReason::TlvValueTruncated;
            if (detail != nullptr) {
                *detail = "TLV type " + std::to_string(type) +
                          " length " + std::to_string(length) +
                          " exceeds remaining payload";
            }
            return false;
        }

        Tlv tlv;
        tlv.type = type;
        tlv.length = length;
        tlv.header_size = header_size;
        tlv.value_offset = value_offset;
        tlv.value = payload.subspan(value_offset, length);
        output.push_back(tlv);

        position = value_offset + static_cast<size_t>(length);
    }

    error = RejectReason::None;
    return true;
}

NeighborState* NeighborTable::find(const Eui64& address) {
    auto it = neighbors_.find(address);
    return it == neighbors_.end() ? nullptr : &it->second;
}

const NeighborState* NeighborTable::find(const Eui64& address) const {
    auto it = neighbors_.find(address);
    return it == neighbors_.end() ? nullptr : &it->second;
}

NeighborState& NeighborTable::getOrCreate(const Eui64& address) {
    auto [it, inserted] = neighbors_.emplace(address, NeighborState{});
    if (inserted) {
        it->second.address = address;
    }
    return it->second;
}

bool NeighborTable::erase(const Eui64& address) {
    return neighbors_.erase(address) > 0;
}

size_t NeighborTable::size() const noexcept {
    return neighbors_.size();
}

void NeighborTable::clear() {
    neighbors_.clear();
}

void ChallengeRegistry::registerChallenge(const Eui64& address,
                                         ByteView value, uint64_t now_ms,
                                         uint64_t ttl_ms) {
    PendingChallenge pending;
    pending.address = address;
    pending.value.assign(value.data(), value.data() + value.size());
    pending.created_at_ms = now_ms;
    pending.expires_at_ms = (ttl_ms == 0)
                                ? std::numeric_limits<uint64_t>::max()
                                : now_ms + ttl_ms;
    challenges_.push_back(std::move(pending));
}

ChallengeMatch ChallengeRegistry::inspectResponse(
    const Eui64& address, ByteView response, uint64_t now_ms) const {
    bool expired_for_address = false;
    bool address_mismatch = false;

    for (const PendingChallenge& pending : challenges_) {
        if (pending.value.size() != response.size()) {
            continue;
        }
        if (!std::equal(pending.value.begin(), pending.value.end(),
                        response.begin())) {
            continue;
        }

        if (pending.address == address) {
            if (now_ms <= pending.expires_at_ms) {
                return ChallengeMatch::Matched;
            }
            expired_for_address = true;
        } else {
            address_mismatch = true;
        }
    }

    if (expired_for_address) {
        return ChallengeMatch::Expired;
    }
    if (address_mismatch) {
        return ChallengeMatch::AddressMismatch;
    }
    return ChallengeMatch::NotFound;
}

bool ChallengeRegistry::consumeMatching(const Eui64& address,
                                         ByteView response,
                                         uint64_t now_ms) {
    for (auto it = challenges_.begin(); it != challenges_.end(); ++it) {
        if (it->address != address || it->value.size() != response.size()) {
            continue;
        }
        if (now_ms > it->expires_at_ms) {
            continue;
        }
        if (std::equal(it->value.begin(), it->value.end(), response.begin())) {
            challenges_.erase(it);
            return true;
        }
    }
    return false;
}

bool ChallengeRegistry::hasValidChallenge(const Eui64& address,
                                         uint64_t now_ms) const {
    return std::any_of(challenges_.begin(), challenges_.end(),
                       [&](const PendingChallenge& pending) {
                           return pending.address == address &&
                                  now_ms <= pending.expires_at_ms;
                       });
}

void ChallengeRegistry::expire(uint64_t now_ms) {
    challenges_.erase(
        std::remove_if(challenges_.begin(), challenges_.end(),
                        [&](const PendingChallenge& pending) {
                            return now_ms > pending.expires_at_ms;
                        }),
        challenges_.end());
}

void ChallengeRegistry::clear() noexcept {
    challenges_.clear();
}

size_t ChallengeRegistry::size() const noexcept {
    return challenges_.size();
}

MleGuard::MleGuard(MleGuardConfig config) : config_(std::move(config)) {}

namespace {

VerificationResult reject(RejectReason reason, std::string detail = {}) {
    VerificationResult result;
    result.accepted = false;
    result.reason = reason;
    result.detail = std::move(detail);
    return result;
}

bool commandAllowed(const std::vector<MleCommand>& commands,
                   MleCommand command) {
    return std::any_of(commands.begin(), commands.end(),
                       [&](MleCommand allowed) { return allowed == command; });
}

}  // namespace

VerificationResult MleGuard::verify(const FrameInput& input) {
    VerificationResult result;
    const ByteView frame = input.frame;

    if (frame.empty()) {
        return reject(RejectReason::EmptyFrame, "inbound MLE frame is empty");
    }

    const uint8_t suite = frame[0];
    if (suite != kSecuritySuiteAuxiliary &&
        suite != kSecuritySuitePlaintext) {
        return reject(RejectReason::UnknownSecuritySuite,
                      "security suite marker must be 0x00 or 0xFF");
    }

    MleCommand command = input.command_hint;
    ByteView tlv_payload;
    AuxSecurityHeader security_header;

    if (suite == kSecuritySuitePlaintext) {
        result.payload.assign(frame.data() + 1, frame.data() + frame.size());
        const ByteView body(result.payload);

        if (config_.command_prefix) {
            if (body.empty()) {
                return reject(RejectReason::MleCommandTruncated,
                              "decoded MLE payload is missing its command byte");
            }
            command = static_cast<MleCommand>(body[0]);
            tlv_payload = body.subspan(1);
        } else {
            tlv_payload = body;
        }
        result.command = command;
    } else {
        RejectReason header_error = RejectReason::None;
        if (!decodeAuxSecurityHeader(frame, 1, security_header,
                                     header_error)) {
            return reject(header_error, "auxiliary security header is truncated");
        }

        if (security_header.security_control != kAuxSecurityControlFixed) {
            return reject(RejectReason::InvalidSecurityControl,
                          "expected Security Control 0x15 (Level 5, Key ID Mode 2)");
        }
        if (security_header.security_level != kSecurityLevelEncMic32 ||
            security_header.key_id_mode != kKeyIdMode2) {
            return reject(RejectReason::InvalidSecurityControl,
                          "Security Level 5 and Key ID Mode 2 are required");
        }

        const size_t protected_offset = 1 + kAuxSecurityHeaderSize;
        if (frame.size() < protected_offset + kLevel5MicSize) {
            return reject(RejectReason::ProtectedPayloadTruncated,
                          "encrypted payload and 4-byte MIC are missing");
        }

        const ByteView protected_body = frame.subspan(protected_offset);
        const ByteView mic =
            protected_body.subspan(protected_body.size() - kLevel5MicSize);
        const ByteView ciphertext =
            protected_body.subspan(0, protected_body.size() - kLevel5MicSize);
        const std::array<uint8_t, kCcmNonceSize> nonce = buildCcmNonce(
            input.source_eui64, security_header.frame_counter,
            security_header.security_level);

        CcmRequest request;
        request.source_address = input.source_eui64;
        request.security = security_header;
        request.nonce = nonce;
        request.aad = frame.subspan(0, protected_offset);
        request.ciphertext = ciphertext;
        request.mic = mic;
        request.mic_length = kLevel5MicSize;

        if (!input.ccm) {
            return reject(RejectReason::MissingCcmCallback,
                          "AES-128-CCM* callback is not installed");
        }
        if (!input.ccm(request, result.payload)) {
            return reject(RejectReason::CcmAuthenticationFailed,
                          "CCM* MIC verification or key derivation failed");
        }
        if (result.payload.empty()) {
            return reject(RejectReason::CcmAuthenticationFailed,
                          "CCM* callback returned an empty plaintext");
        }

        const ByteView body(result.payload);
        if (config_.command_prefix) {
            if (body.empty()) {
                return reject(RejectReason::MleCommandTruncated,
                              "decrypted MLE payload is missing its command byte");
            }
            command = static_cast<MleCommand>(body[0]);
            tlv_payload = body.subspan(1);
        } else {
            tlv_payload = body;
        }

        result.command = command;
        result.security = security_header;
        result.key_sequence = security_header.key_source;
        result.frame_counter = security_header.frame_counter;
    }

    std::string tlv_detail;
    RejectReason tlv_error = RejectReason::None;
    if (!parseTlvSequence(tlv_payload, result.tlvs, tlv_error, &tlv_detail)) {
        return reject(tlv_error, std::move(tlv_detail));
    }

    std::array<size_t, 256> tlv_counts{};
    for (const Tlv& tlv : result.tlvs) {
        ++tlv_counts[tlv.type];
    }
    for (uint8_t critical_type : config_.critical_tlv_types) {
        if (tlv_counts[critical_type] > 1) {
            return reject(RejectReason::DuplicateCriticalTlv,
                          std::string("duplicate critical TLV type ") +
                              std::to_string(critical_type));
        }
    }

    for (const Tlv& tlv : result.tlvs) {
        const ByteView value = tlv.value;
        switch (static_cast<TlvType>(tlv.type)) {
            case TlvType::SourceAddress: {
                if (tlv.length != Eui64{}.size()) {
                    return reject(RejectReason::InvalidSourceAddressTlv,
                                  "Source Address TLV must contain 8 EUI-64 bytes");
                }
                Eui64 address{};
                std::copy(value.begin(), value.end(), address.begin());
                result.source_address_tlv = address;
                if (config_.enforce_source_address_binding &&
                    !eui64Equal(address, input.source_eui64)) {
                    return reject(RejectReason::SourceAddressMismatch,
                                  "Source Address TLV does not match frame EUI-64");
                }
                break;
            }
            case TlvType::Challenge:
                if (tlv.length == 0) {
                    return reject(RejectReason::InvalidChallengeTlv,
                                  "Challenge TLV must not be empty");
                }
                result.challenge = Bytes(value.data(), value.data() + value.size());
                break;
            case TlvType::Response:
                if (tlv.length == 0) {
                    return reject(RejectReason::InvalidResponseTlv,
                                  "Response TLV must not be empty");
                }
                result.response = Bytes(value.data(), value.data() + value.size());
                break;
            case TlvType::LeaderData: {
                if (tlv.length != 8) {
                    return reject(RejectReason::InvalidLeaderDataTlv,
                                  "Leader Data TLV must contain 8 bytes");
                }
                LeaderData leader;
                leader.partition_id = loadBe32(value.data());
                leader.data_version = value[4];
                leader.stable_data_version = value[5];
                leader.leader_router_id = value[6];
                leader.leader_weight = value[7];
                result.leader_data = leader;
                break;
            }
            case TlvType::MleFrameCounter:
                if (tlv.length != 4) {
                    return reject(RejectReason::InvalidMleFrameCounterTlv,
                                  "MLE Frame Counter TLV must contain 4 bytes");
                }
                result.mle_frame_counter_tlv = loadBe32(value.data());
                break;
            default:
                break;
        }
    }

    if (suite == kSecuritySuitePlaintext &&
        !commandAllowed(config_.plaintext_allowed_commands, command)) {
        return reject(RejectReason::PlaintextCommandNotAllowed,
                      "plaintext 0xFF suite is only allowed for configured bootstrap commands");
    }

    if (result.response.has_value()) {
        const ChallengeMatch match = challenges_.inspectResponse(
            input.source_eui64, ByteView(*result.response), input.now_ms);
        if (match != ChallengeMatch::Matched) {
            RejectReason reason = RejectReason::ResponseWithoutChallenge;
            if (match == ChallengeMatch::Expired) {
                reason = RejectReason::ChallengeExpired;
            } else if (match == ChallengeMatch::AddressMismatch) {
                reason = RejectReason::ChallengeAddressMismatch;
            }
            return reject(reason,
                          "Response TLV is not bound to an unexpired Challenge for this EUI-64");
        }
    }

    if (config_.enforce_challenge_binding &&
        command == MleCommand::LinkAccept && !result.response.has_value() &&
        !challenges_.hasValidChallenge(input.source_eui64, input.now_ms)) {
        return reject(RejectReason::LinkAcceptWithoutChallenge,
                      "Link Accept has no valid outstanding Challenge bound to its source");
    }

    const NeighborState* existing = neighbors_.find(input.source_eui64);
    const uint32_t incoming_key_sequence = security_header.key_source;
    const uint32_t incoming_frame_counter = security_header.frame_counter;

    if (suite == kSecuritySuiteAuxiliary) {
        if (incoming_frame_counter == kCounterSaturation) {
            return reject(RejectReason::CounterSaturated,
                          "frame counter 0xFFFFFFFF is reserved saturation and cannot be accepted");
        }

        if (existing != nullptr && existing->has_security_state) {
            if (incoming_key_sequence < existing->key_sequence) {
                return reject(RejectReason::StaleKeySequence,
                              "frame uses an older Key Sequence than the committed neighbor state");
            }
            if (incoming_key_sequence == existing->key_sequence &&
                incoming_frame_counter <= existing->mle_frame_counter) {
                return reject(RejectReason::CounterReplay,
                              "frame counter is not strictly greater than the committed counter");
            }
            // A higher Key Sequence reaches this point only after the injected
            // CCM* callback authenticated the frame using the key selected by
            // that Key Source. The state transition is committed atomically
            // below together with the accepted frame.
        }
    }

    if (suite == kSecuritySuiteAuxiliary) {
        NeighborState& state = neighbors_.getOrCreate(input.source_eui64);
        state.address = input.source_eui64;
        state.has_security_state = true;
        state.key_sequence = incoming_key_sequence;
        state.mle_frame_counter = incoming_frame_counter;
        ++state.accepted_frame_count;
        state.last_seen_ms = input.now_ms;
    }

    if (result.response.has_value()) {
        const bool consumed = challenges_.consumeMatching(
            input.source_eui64, ByteView(*result.response), input.now_ms);
        if (!consumed) {
            // The read-only check above passed; this is a defensive invariant.
            return reject(RejectReason::InternalError,
                          "matched Challenge disappeared before commit");
        }
    }
    if (result.challenge.has_value()) {
        challenges_.registerChallenge(input.source_eui64,
                                     ByteView(*result.challenge), input.now_ms,
                                     config_.challenge_ttl_ms);
    }

    result.accepted = true;
    result.reason = RejectReason::None;
    return result;
}

}  // namespace mle_guard
