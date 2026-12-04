#include "isa100/frame_engine.hpp"
#include "isa100/wire_codec.hpp"

#include <algorithm>

namespace isa100 {

const char* error_code_name(ErrorCode code) {
    switch (code) {
        case ErrorCode::Ok: return "Ok";
        case ErrorCode::InvalidArgument: return "InvalidArgument";
        case ErrorCode::TruncatedFrame: return "TruncatedFrame";
        case ErrorCode::LengthOutOfBounds: return "LengthOutOfBounds";
        case ErrorCode::FrameTooLarge: return "FrameTooLarge";
        case ErrorCode::TrailingPlaintext: return "TrailingPlaintext";
        case ErrorCode::MalformedFrame: return "MalformedFrame";
        case ErrorCode::MalformedSecurityHeader: return "MalformedSecurityHeader";
        case ErrorCode::UnsupportedSecurityLevel: return "UnsupportedSecurityLevel";
        case ErrorCode::MicLengthDowngrade: return "MicLengthDowngrade";
        case ErrorCode::PolicyViolation: return "PolicyViolation";
        case ErrorCode::MicInvalid: return "MicInvalid";
        case ErrorCode::KeyNotFound: return "KeyNotFound";
        case ErrorCode::KeyRoleViolation: return "KeyRoleViolation";
        case ErrorCode::UnknownPeer: return "UnknownPeer";
        case ErrorCode::CrossSubnetInjection: return "CrossSubnetInjection";
        case ErrorCode::ShortAddressMismatch: return "ShortAddressMismatch";
        case ErrorCode::NonceReuse: return "NonceReuse";
        case ErrorCode::ReplayDetected: return "ReplayDetected";
        case ErrorCode::CryptoError: return "CryptoError";
    }
    return "Unknown";
}

PeerContract::PeerContract()
    : dl_window(64), tl_window(64), nonces(512) {}

PeerContract::PeerContract(std::uint64_t eui64_value, std::uint16_t short_address,
                           std::uint16_t subnet_id, std::size_t window_width,
                           std::size_t nonce_capacity)
    : eui64(eui64_value),
      short_addr(short_address),
      subnet_id(subnet_id),
      dl_window(window_width),
      tl_window(window_width),
      nonces(nonce_capacity) {}

PeerContract& PeerRegistry::upsert(PeerContract contract) {
    const std::uint64_t key = contract.eui64;
    peers_[key] = std::move(contract);
    return peers_.at(key);
}

PeerContract* PeerRegistry::find(std::uint64_t eui64) {
    auto it = peers_.find(eui64);
    return it == peers_.end() ? nullptr : &it->second;
}

const PeerContract* PeerRegistry::find(std::uint64_t eui64) const {
    auto it = peers_.find(eui64);
    return it == peers_.end() ? nullptr : &it->second;
}

bool PeerRegistry::erase(std::uint64_t eui64) {
    return peers_.erase(eui64) > 0;
}

std::size_t PeerRegistry::size() const {
    return peers_.size();
}

FrameEngine::FrameEngine(SecurityPolicy policy) : policy_(std::move(policy)) {}

namespace {

std::uint32_t required_mic_bits(const SecurityPolicy& policy, FrameClass frame_class) {
    std::uint32_t required = policy.default_min_mic_bits;
    if (frame_class == FrameClass::ControlCommand) {
        required = policy.control_min_mic_bits;
    }
    return required;
}

} // namespace

Result<SealWireResult> FrameEngine::seal_wire(const SealWireRequest& request) {
    const Status context_status = validate_nonce_context(request.identity);
    if (!context_status.ok()) {
        return Result<SealWireResult>(context_status);
    }
    if (request.payload.size() > 0xFFFFu) {
        return Result<SealWireResult>(
            Status::failure(ErrorCode::LengthOutOfBounds, "payload exceeds CCM* L=2 limit"));
    }

    const SecurityLevelInfo level_info = security_level_info(request.level);
    if (!level_info.has_mic) {
        return Result<SealWireResult>(Status::failure(
            ErrorCode::UnsupportedSecurityLevel,
            "engine policy requires a MIC-bearing security level"));
    }

    const KeyRole required_role = required_key_role(request.frame_class);
    if (request.key.role != required_role) {
        return Result<SealWireResult>(Status::failure(
            ErrorCode::KeyRoleViolation,
            std::string("frame class ") + frame_class_name(request.frame_class) +
                " requires " + key_role_name(required_role) + ", but " +
                key_role_name(request.key.role) + " was supplied"));
    }

    const std::uint32_t required_bits = required_mic_bits(policy_, request.frame_class);
    if (level_info.mic_bytes * 8u < required_bits) {
        return Result<SealWireResult>(Status::failure(
            ErrorCode::MicLengthDowngrade,
            std::string("sealed MIC is weaker than policy minimum of ") +
                std::to_string(required_bits) + " bits for this frame class"));
    }
    if (request.frame_class == FrameClass::ControlCommand &&
        policy_.control_require_encryption && !level_info.encrypts_payload) {
        return Result<SealWireResult>(Status::failure(
            ErrorCode::PolicyViolation, "control frames must use an encrypt+MIC level"));
    }

    AuxSecurityHeader ash;
    ash.level = request.level;
    ash.key_mode = request.key_mode;
    ash.key_index = request.key.key_index;
    ash.key_source = request.key.key_source;
    ash.control_raw = make_security_control(ash.level, ash.key_mode);

    Bytes ash_bytes;
    const Status ash_status = ash.encode_into(ash_bytes);
    if (!ash_status.ok()) {
        return Result<SealWireResult>(ash_status);
    }

    Bytes header = wire::build_core_header(request.identity, request.frame_class);
    header.insert(header.end(), ash_bytes.begin(), ash_bytes.end());

    const std::size_t total_size = header.size() + request.payload.size() + level_info.mic_bytes;
    if (total_size > policy_.max_frame_bytes) {
        return Result<SealWireResult>(
            Status::failure(ErrorCode::FrameTooLarge, "frame exceeds policy maximum size"));
    }
    if (total_size > 0xFFFFu) {
        return Result<SealWireResult>(
            Status::failure(ErrorCode::LengthOutOfBounds, "frame exceeds u16 length field"));
    }
    put_be16(header.data(), static_cast<std::uint16_t>(total_size));

    const std::array<Byte, kNonceBytes> nonce = build_nonce(request.identity);
    const CcmStarParams params{
        request.key.key,
        nonce,
        ByteSpan(header),
        level_info.mic_bytes,
        level_info.encrypts_payload,
    };

    Result<Bytes> protected_with_mic = ccm_star_seal(params, request.payload);
    if (!protected_with_mic.ok()) {
        return Result<SealWireResult>(protected_with_mic.status());
    }

    SealWireResult result;
    result.nonce = nonce;
    result.frame = std::move(header);
    result.frame.insert(result.frame.end(),
                        protected_with_mic.value().begin(),
                        protected_with_mic.value().end());
    return Result<SealWireResult>(std::move(result));
}

Result<OpenWireResult> FrameEngine::open_wire(ByteSpan frame) {
    if (frame.size() < wire::kLengthFieldBytes) {
        return Result<OpenWireResult>(
            Status::failure(ErrorCode::TruncatedFrame, "frame shorter than length field"));
    }

    const std::uint16_t declared_length = get_be16(frame.data());
    if (declared_length < wire::kCoreHeaderBytes + 1u) {
        return Result<OpenWireResult>(
            Status::failure(ErrorCode::LengthOutOfBounds, "declared frame length is too small"));
    }
    if (declared_length > policy_.max_frame_bytes) {
        return Result<OpenWireResult>(
            Status::failure(ErrorCode::FrameTooLarge, "declared frame length exceeds policy maximum"));
    }
    if (frame.size() > declared_length) {
        return Result<OpenWireResult>(Status::failure(
            ErrorCode::TrailingPlaintext,
            "bytes follow the declared frame boundary (trailing plaintext smuggling)"));
    }
    if (frame.size() < declared_length) {
        return Result<OpenWireResult>(
            Status::failure(ErrorCode::TruncatedFrame, "frame ends before declared length"));
    }

    const ByteSpan declared_frame = frame.subspan(0, declared_length);

    Result<wire::ParsedCoreHeader> core_result = wire::parse_core_header(declared_frame);
    if (!core_result.ok()) {
        return Result<OpenWireResult>(core_result.status());
    }
    const wire::ParsedCoreHeader core = core_result.value();
    const NonceContext& identity = core.identity;

    Result<DecodedSecurityHeader> ash_result =
        decode_aux_security_header(declared_frame.subspan(wire::kCoreHeaderBytes));
    if (!ash_result.ok()) {
        return Result<OpenWireResult>(ash_result.status());
    }
    const AuxSecurityHeader& ash = ash_result.value().header;
    const std::size_t ash_end = wire::kCoreHeaderBytes + ash_result.value().consumed;

    const SecurityLevelInfo level_info = security_level_info(ash.level);
    if (!level_info.has_mic) {
        return Result<OpenWireResult>(Status::failure(
            ErrorCode::UnsupportedSecurityLevel,
            "frame security level carries no MIC; engine refuses unauthenticated frames"));
    }

    if (declared_frame.size() < ash_end + level_info.mic_bytes) {
        return Result<OpenWireResult>(
            Status::failure(ErrorCode::TruncatedFrame, "frame is truncated before the full MIC"));
    }

    PeerContract* peer = peers_.find(eui64_to_u64(identity.eui64));
    if (peer == nullptr) {
        return Result<OpenWireResult>(Status::failure(
            ErrorCode::UnknownPeer, "no peer contract for source EUI-64"));
    }

    std::uint32_t required_bits =
        std::max(required_mic_bits(policy_, core.frame_class), peer->min_mic_bits);
    if (level_info.mic_bytes * 8u < required_bits) {
        return Result<OpenWireResult>(Status::failure(
            ErrorCode::MicLengthDowngrade,
            std::string("frame MIC-") + std::to_string(level_info.mic_bytes * 8u) +
                " is weaker than contract minimum MIC-" + std::to_string(required_bits)));
    }
    if (core.frame_class == FrameClass::ControlCommand && policy_.control_require_encryption &&
        !level_info.encrypts_payload) {
        return Result<OpenWireResult>(Status::failure(
            ErrorCode::PolicyViolation,
            "control frame is not encrypted at the required security level"));
    }

    if (peer->subnet_id != identity.subnet_id) {
        return Result<OpenWireResult>(Status::failure(
            ErrorCode::CrossSubnetInjection,
            std::string("frame subnet ") + std::to_string(identity.subnet_id) +
                " does not match peer contract subnet " + std::to_string(peer->subnet_id)));
    }
    if (policy_.enforce_peer_short_binding && peer->short_addr != identity.source_short) {
        return Result<OpenWireResult>(Status::failure(
            ErrorCode::ShortAddressMismatch,
            "source short address does not match the peer contract"));
    }

    const KeyRole required_role = required_key_role(core.frame_class);
    const KeyCredential* key = nullptr;
    if (ash.key_mode == KeyIdMode::Implicit) {
        key = key_store_.find(required_role, peer->bound_key_index, ByteSpan{});
        if (key == nullptr) {
            return Result<OpenWireResult>(Status::failure(
                ErrorCode::KeyNotFound, "no implicit key bound to peer contract"));
        }
    } else {
        key = key_store_.find(required_role, ash.key_index, ByteSpan(ash.key_source));
        if (key == nullptr) {
            const KeyCredential* any_role =
                key_store_.find_by_id(ash.key_index, ByteSpan(ash.key_source));
            if (any_role != nullptr) {
                return Result<OpenWireResult>(Status::failure(
                    ErrorCode::KeyRoleViolation,
                    std::string("Key Index ") + std::to_string(ash.key_index) + " resolves to " +
                        key_role_name(any_role->role) + " but frame class " +
                        frame_class_name(core.frame_class) + " requires " +
                        key_role_name(required_role)));
            }
            return Result<OpenWireResult>(Status::failure(
                ErrorCode::KeyNotFound, "no key matches the auxiliary security header Key ID"));
        }
    }
    if (key->role != required_role) {
        return Result<OpenWireResult>(Status::failure(
            ErrorCode::KeyRoleViolation, "resolved key role is not permitted for this frame class"));
    }

    const std::array<Byte, kNonceBytes> nonce = build_nonce(identity);
    const ByteSpan aad = declared_frame.subspan(0, ash_end);
    const ByteSpan secured_with_mic = declared_frame.subspan(ash_end);
    const CcmStarParams params{
        key->key,
        nonce,
        aad,
        level_info.mic_bytes,
        level_info.encrypts_payload,
    };

    Result<Bytes> plaintext = ccm_star_open(params, secured_with_mic);
    if (!plaintext.ok()) {
        return Result<OpenWireResult>(plaintext.status());
    }

    // Replay defenses run only after the frame is authenticated so that
    // unauthenticated traffic cannot perturb peer window state.
    const std::uint64_t sequence = identity.layer == Layer::DataLink
                                      ? identity.asn
                                      : static_cast<std::uint64_t>(identity.time_counter);
    if (peer->nonces.seen(nonce)) {
        return Result<OpenWireResult>(
            Status::failure(ErrorCode::NonceReuse, "13-byte Nonce was already consumed by this peer"));
    }
    ReplayWindow& replay_window =
        identity.layer == Layer::DataLink ? peer->dl_window : peer->tl_window;
    const ReplayWindow::Decision window_decision = replay_window.check(sequence);
    if (window_decision == ReplayWindow::Decision::Duplicate) {
        return Result<OpenWireResult>(
            Status::failure(ErrorCode::ReplayDetected, "ASN/counter already present in replay window"));
    }
    if (window_decision == ReplayWindow::Decision::TooOld) {
        return Result<OpenWireResult>(
            Status::failure(ErrorCode::ReplayDetected, "ASN/counter falls outside the sliding window"));
    }

    replay_window.commit(sequence);
    peer->nonces.insert(nonce);

    OpenWireResult result;
    result.payload = std::move(plaintext).take();
    result.layer = core.layer;
    result.frame_class = core.frame_class;
    result.identity = identity;
    result.security_header = ash;
    result.nonce = nonce;
    result.key = key;
    return Result<OpenWireResult>(std::move(result));
}

} // namespace isa100
