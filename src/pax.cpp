#include "eap_pax/pax.hpp"

#include <algorithm>
#include <array>
#include <cstring>
#include <limits>
#include <random>
#include <string>
#include <string_view>
#include <utility>

namespace eap_pax {
namespace {

constexpr std::array<std::uint8_t, 16> kZeroKey = {
    0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0
};

constexpr std::string_view kAdeMagic = "PAXA";
constexpr std::uint8_t kAdeVersion = 1;

Bytes concat(std::initializer_list<Bytes> parts) {
    Bytes result;
    std::size_t total = 0;
    for (const auto& part : parts) {
        total += part.size();
    }
    result.reserve(total);
    for (const auto& part : parts) {
        result.insert(result.end(), part.begin(), part.end());
    }
    return result;
}

Bytes bytes_of(std::string_view value) {
    return Bytes(value.begin(), value.end());
}

void append_u16(Bytes& output, std::size_t value) {
    if (value > std::numeric_limits<std::uint16_t>::max()) {
        throw PaxError(ErrorCode::InvalidLength, "length exceeds 16-bit field");
    }
    output.push_back(static_cast<std::uint8_t>(value >> 8u));
    output.push_back(static_cast<std::uint8_t>(value));
}

std::uint16_t read_u16(const Bytes& input, std::size_t offset) {
    if (offset + 2 > input.size()) {
        throw PaxError(ErrorCode::InvalidLength, "truncated 16-bit length");
    }
    return static_cast<std::uint16_t>((static_cast<std::uint16_t>(input[offset]) << 8u) |
                                      static_cast<std::uint16_t>(input[offset + 1]));
}

Bytes read_value(const Bytes& input, std::size_t& cursor) {
    const std::uint16_t length = read_u16(input, cursor);
    cursor += 2;
    if (cursor + length > input.size()) {
        throw PaxError(ErrorCode::InvalidLength, "value exceeds frame payload");
    }
    Bytes value(input.begin() + static_cast<std::ptrdiff_t>(cursor),
                input.begin() + static_cast<std::ptrdiff_t>(cursor + length));
    cursor += length;
    return value;
}

Bytes pack_value(const Bytes& value) {
    Bytes packed;
    append_u16(packed, value.size());
    packed.insert(packed.end(), value.begin(), value.end());
    return packed;
}

bool is_known_op(std::uint8_t op) {
    return op == static_cast<std::uint8_t>(OpCode::Std1) ||
           op == static_cast<std::uint8_t>(OpCode::Std2) ||
           op == static_cast<std::uint8_t>(OpCode::Std3) ||
           op == static_cast<std::uint8_t>(OpCode::Std4) ||
           op == static_cast<std::uint8_t>(OpCode::Ack);
}

Bytes truncate_16(const Bytes& value) {
    if (value.size() < 16) {
        throw PaxError(ErrorCode::CryptoFailure, "HMAC output is truncated");
    }
    return Bytes(value.begin(), value.begin() + 16);
}

Bytes ade_key(const KeySchedule& keys, OpCode op, const Bytes& entropy) {
    Bytes seed = entropy;
    seed.push_back(static_cast<std::uint8_t>(op));
    return pax_kdf_16(keys.mak, "ADE Encryption Key", seed);
}

Bytes ade_iv(const KeySchedule& keys, OpCode op, const Bytes& entropy) {
    Bytes seed = entropy;
    seed.push_back(static_cast<std::uint8_t>(op));
    return pax_kdf_16(keys.mak, "ADE Initialization Vector", seed);
}

Bytes outgoing_ade(const KeySchedule& keys,
                   OpCode op,
                   const std::vector<AdeElement>& elements,
                   bool encrypted,
                   const Bytes& entropy) {
    if (elements.empty()) {
        if (encrypted) {
            throw PaxError(ErrorCode::InvalidAde, "encrypted ADE has no elements");
        }
        return {};
    }
    return encrypted ? encrypt_ade(keys, op, elements, entropy) : encode_ade(elements);
}

Frame build_frame(std::uint8_t code,
                  std::uint8_t identifier,
                  OpCode op,
                  std::uint8_t flags,
                  Bytes a,
                  Bytes b,
                  Bytes cid,
                  Bytes mac_ck,
                  Bytes ade_raw) {
    Frame frame;
    frame.code = code;
    frame.identifier = identifier;
    frame.op = static_cast<std::uint8_t>(op);
    frame.flags = flags;
    frame.mac_id = kMacHmacSha256_128;
    frame.dh_group_id = 0;
    frame.public_key_id = 0;
    frame.a = std::move(a);
    frame.b = std::move(b);
    frame.cid = std::move(cid);
    frame.mac_ck = std::move(mac_ck);
    frame.ade_raw = std::move(ade_raw);
    return frame;
}

void validate_op_payload(const Frame& frame) {
    const auto op = static_cast<OpCode>(frame.op);
    switch (op) {
    case OpCode::Std1:
        if (frame.a.size() != kNonceLength || !frame.b.empty() || !frame.cid.empty() ||
            !frame.mac_ck.empty() || !frame.ade_raw.empty()) {
            throw PaxError(ErrorCode::InvalidA, "PAX_STD-1 payload must contain only A");
        }
        break;
    case OpCode::Std2:
        if (frame.b.size() != kNonceLength || frame.mac_ck.size() != kMacLength ||
            !frame.a.empty()) {
            throw PaxError(ErrorCode::InvalidB, "PAX_STD-2 payload is malformed");
        }
        break;
    case OpCode::Std3:
        if (frame.mac_ck.size() != kMacLength || !frame.a.empty() || !frame.b.empty() ||
            !frame.cid.empty()) {
            throw PaxError(ErrorCode::InvalidMacCk, "PAX_STD-3 payload is malformed");
        }
        break;
    case OpCode::Std4:
    case OpCode::Ack:
        if (!frame.a.empty() || !frame.b.empty() || !frame.cid.empty() ||
            !frame.mac_ck.empty()) {
            throw PaxError(ErrorCode::UnexpectedAde, "PAX_STD-4 payload is malformed");
        }
        break;
    default:
        throw PaxError(ErrorCode::UnsupportedOp, "unsupported PAX op-code");
    }
}

Bytes frame_payload(const Frame& frame) {
    validate_op_payload(frame);
    if ((frame.flags & static_cast<std::uint8_t>(Flag::AdeIncluded)) != 0 &&
        frame.ade_raw.empty()) {
        throw PaxError(ErrorCode::MissingAde, "AI is set without ADE data");
    }
    if ((frame.flags & static_cast<std::uint8_t>(Flag::AdeIncluded)) == 0 &&
        !frame.ade_raw.empty()) {
        throw PaxError(ErrorCode::UnexpectedAde, "ADE data is present without AI");
    }
    if ((frame.flags & static_cast<std::uint8_t>(Flag::CiphertextEnabled)) != 0 &&
        (frame.flags & static_cast<std::uint8_t>(Flag::AdeIncluded)) == 0) {
        throw PaxError(ErrorCode::InconsistentCe, "CE is set without AI");
    }

    Bytes payload;
    switch (static_cast<OpCode>(frame.op)) {
    case OpCode::Std1:
        payload = pack_value(frame.a);
        break;
    case OpCode::Std2:
        payload = pack_value(frame.b);
        {
            const Bytes cid = pack_value(frame.cid);
            payload.insert(payload.end(), cid.begin(), cid.end());
        }
        {
            const Bytes mac = pack_value(frame.mac_ck);
            payload.insert(payload.end(), mac.begin(), mac.end());
        }
        break;
    case OpCode::Std3:
        payload = pack_value(frame.mac_ck);
        break;
    case OpCode::Std4:
    case OpCode::Ack:
        break;
    default:
        throw PaxError(ErrorCode::UnsupportedOp, "unsupported PAX op-code");
    }
    payload.insert(payload.end(), frame.ade_raw.begin(), frame.ade_raw.end());
    return payload;
}

} // namespace

PaxError::PaxError(ErrorCode code, const std::string& message)
    : std::runtime_error(message), code_(code) {}

ErrorCode PaxError::code() const noexcept {
    return code_;
}

std::string error_message(ErrorCode code) {
    switch (code) {
    case ErrorCode::MalformedFrame: return "malformed EAP-PAX frame";
    case ErrorCode::InvalidLength: return "invalid field length";
    case ErrorCode::UnsupportedType: return "unsupported EAP type";
    case ErrorCode::UnsupportedOp: return "unsupported PAX op-code";
    case ErrorCode::IllegalTransition: return "illegal state transition";
    case ErrorCode::SessionMismatch: return "session identifier mismatch";
    case ErrorCode::UnsupportedMacId: return "unsupported or downgraded MAC ID";
    case ErrorCode::UnsupportedDhGroup: return "unsupported DH group";
    case ErrorCode::UnsupportedPublicKey: return "unsupported public key ID";
    case ErrorCode::UnsupportedFlags: return "unsupported flags";
    case ErrorCode::InconsistentCe: return "inconsistent CE/AI flags";
    case ErrorCode::UnexpectedAde: return "unexpected ADE data";
    case ErrorCode::MissingAde: return "missing ADE data";
    case ErrorCode::InvalidAde: return "invalid ADE block";
    case ErrorCode::DecryptionFailed: return "ADE decryption failed";
    case ErrorCode::InvalidA: return "invalid A value";
    case ErrorCode::InvalidB: return "invalid B value";
    case ErrorCode::InvalidCid: return "invalid client identifier";
    case ErrorCode::InvalidMacCk: return "invalid MAC_CK";
    case ErrorCode::InvalidIcv: return "invalid ICV";
    case ErrorCode::SessionFailed: return "session already failed";
    case ErrorCode::CryptoFailure: return "cryptographic failure";
    }
    return "unknown EAP-PAX error";
}

Bytes derive_authentication_key(const Bytes& password) {
    if (password.empty()) {
        throw PaxError(ErrorCode::CryptoFailure, "password must not be empty");
    }
    if (password.size() == 16) {
        return password;
    }
    const Bytes label = bytes_of("EAP-PAX-AK");
    const Bytes material = concat({label, password});
    const auto digest = crypto::sha256(material);
    return Bytes(digest.begin(), digest.begin() + 16);
}

Bytes pax_kdf_16(const Bytes& key, const std::string& label, const Bytes& entropy) {
    const Bytes label_bytes(label.begin(), label.end());
    Bytes input = concat({label_bytes, entropy});
    input.push_back(0x01);
    return truncate_16(crypto::hmac_sha256(key, input));
}

Bytes pax_kdf_64(const Bytes& key, const std::string& label, const Bytes& entropy) {
    const Bytes label_bytes(label.begin(), label.end());
    Bytes output;
    output.reserve(64);
    for (std::uint8_t counter = 1; counter <= 4; ++counter) {
        Bytes input = concat({label_bytes, entropy});
        input.push_back(counter);
        const Bytes block = truncate_16(crypto::hmac_sha256(key, input));
        output.insert(output.end(), block.begin(), block.end());
    }
    return output;
}

KeySchedule derive_key_schedule(const Bytes& authentication_key,
                                const Bytes& a,
                                const Bytes& b) {
    if (authentication_key.size() != 16) {
        throw PaxError(ErrorCode::CryptoFailure, "AK must be 16 octets");
    }
    if (a.size() != kNonceLength || b.size() != kNonceLength) {
        throw PaxError(ErrorCode::InvalidLength, "A and B must be 32 octets");
    }
    const Bytes entropy = concat({a, b});
    KeySchedule keys;
    keys.authentication_key_next = pax_kdf_16(authentication_key, "Authentication Key", entropy);
    keys.mak = pax_kdf_16(authentication_key, "Master Key", entropy);
    keys.mk = keys.mak;
    keys.ck = pax_kdf_16(keys.mak, "Confirmation Key", entropy);
    keys.ick = pax_kdf_16(keys.mak, "Integrity Check Key", entropy);
    keys.mid = pax_kdf_16(keys.mak, "Method ID", entropy);
    keys.msk = pax_kdf_64(keys.mak, "Master Session Key", entropy);
    keys.emsk = pax_kdf_64(keys.mak, "Extended Master Session Key", entropy);
    keys.iv = pax_kdf_64(Bytes(kZeroKey.begin(), kZeroKey.end()), "Initialization Vector", entropy);
    return keys;
}

Frame parse_frame(const Bytes& raw) {
    if (raw.size() < kFixedHeaderLength + kIcvLength) {
        throw PaxError(ErrorCode::InvalidLength, "frame is shorter than EAP-PAX minimum");
    }
    if (raw.size() > std::numeric_limits<std::uint16_t>::max()) {
        throw PaxError(ErrorCode::InvalidLength, "frame exceeds EAP length field");
    }
    const std::uint16_t declared_length = read_u16(raw, 2);
    if (declared_length != raw.size()) {
        throw PaxError(ErrorCode::InvalidLength, "EAP length does not match frame size");
    }
    if (raw[0] != kEapRequest && raw[0] != kEapResponse) {
        throw PaxError(ErrorCode::MalformedFrame, "EAP-PAX must be a request or response");
    }
    if (raw[4] != kEapPaxType) {
        throw PaxError(ErrorCode::UnsupportedType, "EAP type is not EAP-PAX");
    }

    Frame frame;
    frame.code = raw[0];
    frame.identifier = raw[1];
    frame.op = raw[5];
    frame.flags = raw[6];
    frame.mac_id = raw[7];
    frame.dh_group_id = raw[8];
    frame.public_key_id = raw[9];
    frame.raw = raw;
    if (!is_known_op(frame.op)) {
        throw PaxError(ErrorCode::UnsupportedOp, "unknown PAX op-code");
    }
    if ((frame.flags & static_cast<std::uint8_t>(Flag::ReservedMask)) != 0) {
        throw PaxError(ErrorCode::UnsupportedFlags, "reserved flag bits are set");
    }

    Bytes payload(raw.begin() + static_cast<std::ptrdiff_t>(kFixedHeaderLength),
                  raw.end() - static_cast<std::ptrdiff_t>(kIcvLength));
    std::size_t cursor = 0;
    switch (static_cast<OpCode>(frame.op)) {
    case OpCode::Std1:
        frame.a = read_value(payload, cursor);
        if (frame.a.size() != kNonceLength) {
            throw PaxError(ErrorCode::InvalidA, "A is not 32 octets");
        }
        break;
    case OpCode::Std2:
        frame.b = read_value(payload, cursor);
        frame.cid = read_value(payload, cursor);
        frame.mac_ck = read_value(payload, cursor);
        if (frame.b.size() != kNonceLength) {
            throw PaxError(ErrorCode::InvalidB, "B is not 32 octets");
        }
        if (frame.mac_ck.size() != kMacLength) {
            throw PaxError(ErrorCode::InvalidMacCk, "MAC_CK is not 16 octets");
        }
        break;
    case OpCode::Std3:
        frame.mac_ck = read_value(payload, cursor);
        if (frame.mac_ck.size() != kMacLength) {
            throw PaxError(ErrorCode::InvalidMacCk, "MAC_CK is not 16 octets");
        }
        break;
    case OpCode::Std4:
    case OpCode::Ack:
        break;
    default:
        throw PaxError(ErrorCode::UnsupportedOp, "unknown PAX op-code");
    }

    const bool has_ade = (frame.flags & static_cast<std::uint8_t>(Flag::AdeIncluded)) != 0;
    const std::size_t remaining = payload.size() - cursor;
    if (has_ade) {
        if (remaining == 0) {
            throw PaxError(ErrorCode::MissingAde, "AI is set but ADE is empty");
        }
        frame.ade_raw.assign(payload.begin() + static_cast<std::ptrdiff_t>(cursor), payload.end());
    } else if (remaining != 0) {
        throw PaxError(ErrorCode::UnexpectedAde, "payload contains undeclared ADE bytes");
    }
    return frame;
}

Bytes encode_frame(const Frame& frame, const Bytes& icv_key) {
    const Bytes payload = frame_payload(frame);
    const std::size_t total = kFixedHeaderLength + payload.size() + kIcvLength;
    if (total > std::numeric_limits<std::uint16_t>::max()) {
        throw PaxError(ErrorCode::InvalidLength, "frame exceeds EAP length field");
    }

    Bytes raw;
    raw.reserve(total);
    raw.push_back(frame.code);
    raw.push_back(frame.identifier);
    append_u16(raw, total);
    raw.push_back(kEapPaxType);
    raw.push_back(frame.op);
    raw.push_back(frame.flags);
    raw.push_back(frame.mac_id);
    raw.push_back(frame.dh_group_id);
    raw.push_back(frame.public_key_id);
    raw.insert(raw.end(), payload.begin(), payload.end());

    const Bytes tag = truncate_16(crypto::hmac_sha256(icv_key, raw));
    raw.insert(raw.end(), tag.begin(), tag.end());
    return raw;
}

void verify_icv(const Bytes& raw, const Bytes& icv_key) {
    if (raw.size() < kFixedHeaderLength + kIcvLength) {
        throw PaxError(ErrorCode::InvalidIcv, "ICV is truncated");
    }
    Bytes authenticated(raw.begin(), raw.end() - static_cast<std::ptrdiff_t>(kIcvLength));
    const Bytes expected = truncate_16(crypto::hmac_sha256(icv_key, authenticated));
    const std::size_t offset = raw.size() - kIcvLength;
    if (!crypto::constant_time_equal(expected.data(), raw.data() + offset, kIcvLength)) {
        throw PaxError(ErrorCode::InvalidIcv, "ICV verification failed");
    }
}

Bytes encode_ade(const std::vector<AdeElement>& elements) {
    Bytes output(kAdeMagic.begin(), kAdeMagic.end());
    output.push_back(kAdeVersion);
    for (const auto& element : elements) {
        if (element.value.size() > std::numeric_limits<std::uint16_t>::max()) {
            throw PaxError(ErrorCode::InvalidAde, "ADE element exceeds 16-bit length");
        }
        output.push_back(element.type);
        append_u16(output, element.value.size());
        output.insert(output.end(), element.value.begin(), element.value.end());
    }
    return output;
}

std::vector<AdeElement> decode_ade(const Bytes& plaintext) {
    if (plaintext.size() < kAdeMagic.size() + 1) {
        throw PaxError(ErrorCode::InvalidAde, "ADE plaintext is truncated");
    }
    if (!std::equal(kAdeMagic.begin(), kAdeMagic.end(), plaintext.begin())) {
        throw PaxError(ErrorCode::InvalidAde, "ADE magic does not match");
    }
    const std::uint8_t version = plaintext[kAdeMagic.size()];
    if (version != kAdeVersion) {
        throw PaxError(ErrorCode::InvalidAde, "unsupported ADE version");
    }

    std::vector<AdeElement> elements;
    std::size_t cursor = kAdeMagic.size() + 1;
    while (cursor < plaintext.size()) {
        if (cursor + 3 > plaintext.size()) {
            throw PaxError(ErrorCode::InvalidAde, "ADE element header is truncated");
        }
        AdeElement element;
        element.type = plaintext[cursor++];
        const std::uint16_t length = read_u16(plaintext, cursor);
        cursor += 2;
        if (cursor + length > plaintext.size()) {
            throw PaxError(ErrorCode::InvalidAde, "ADE element exceeds plaintext");
        }
        element.value.assign(plaintext.begin() + static_cast<std::ptrdiff_t>(cursor),
                             plaintext.begin() + static_cast<std::ptrdiff_t>(cursor + length));
        cursor += length;
        elements.push_back(std::move(element));
    }
    return elements;
}

Bytes encrypt_ade(const KeySchedule& keys,
                  OpCode op,
                  const std::vector<AdeElement>& elements,
                  const Bytes& entropy) {
    const Bytes plaintext = encode_ade(elements);
    const Bytes key = ade_key(keys, op, entropy);
    const Bytes iv = ade_iv(keys, op, entropy);
    try {
        return crypto::aes128_cbc_encrypt(key, iv, plaintext);
    } catch (const std::exception& error) {
        throw PaxError(ErrorCode::CryptoFailure, error.what());
    }
}

std::vector<AdeElement> decrypt_ade(const KeySchedule& keys,
                                    OpCode op,
                                    const Bytes& ciphertext,
                                    const Bytes& entropy) {
    const Bytes key = ade_key(keys, op, entropy);
    const Bytes iv = ade_iv(keys, op, entropy);
    Bytes plaintext;
    try {
        plaintext = crypto::aes128_cbc_decrypt(key, iv, ciphertext);
    } catch (const std::exception& error) {
        throw PaxError(ErrorCode::DecryptionFailed, error.what());
    }
    try {
        return decode_ade(plaintext);
    } catch (const PaxError& error) {
        throw PaxError(ErrorCode::InvalidAde, error.what());
    }
}

PaxEndpoint::PaxEndpoint(Config config)
    : config_(std::move(config)) {
    if (config_.password.empty()) {
        throw std::invalid_argument("password is required");
    }
    if (config_.cid.empty()) {
        throw std::invalid_argument("client identifier is required");
    }
    if (!config_.fixed_nonce.empty() && config_.fixed_nonce.size() != kNonceLength) {
        throw std::invalid_argument("fixed nonce must be 32 octets");
    }
    authentication_key_ = derive_authentication_key(config_.password);
}

Role PaxEndpoint::role() const noexcept {
    return config_.role;
}

State PaxEndpoint::state() const noexcept {
    return state_;
}

bool PaxEndpoint::complete() const noexcept {
    return state_ == State::Complete;
}

std::uint8_t PaxEndpoint::identifier() const noexcept {
    return identifier_;
}

const KeySchedule& PaxEndpoint::keys() const {
    if (!has_keys_) {
        throw PaxError(ErrorCode::IllegalTransition, "session keys are not available yet");
    }
    return keys_;
}

const Frame& PaxEndpoint::last_frame() const {
    return last_frame_;
}

const std::vector<AdeElement>& PaxEndpoint::last_ade() const {
    return last_ade_;
}

void PaxEndpoint::set_ade(OpCode op, std::vector<AdeElement> elements, bool encrypted) {
    if (elements.empty() && encrypted) {
        throw std::invalid_argument("encrypted ADE requires at least one element");
    }
    PendingAde pending{std::move(elements), encrypted};
    switch (op) {
    case OpCode::Std2:
        std2_ade_ = std::move(pending);
        break;
    case OpCode::Std3:
        std3_ade_ = std::move(pending);
        break;
    case OpCode::Std4:
    case OpCode::Ack:
        std4_ade_ = std::move(pending);
        break;
    default:
        throw std::invalid_argument("ADE can only be attached to STD-2, STD-3, or STD-4");
    }
}

Bytes PaxEndpoint::start(std::uint8_t identifier) {
    if (config_.role != Role::Server) {
        throw PaxError(ErrorCode::IllegalTransition, "only the server starts PAX_STD");
    }
    if (state_ != State::Idle) {
        throw PaxError(ErrorCode::IllegalTransition, "PAX_STD has already started");
    }
    identifier_ = identifier;
    expected_identifier_ = identifier;
    return make_std1(identifier);
}

std::optional<Bytes> PaxEndpoint::feed(const Bytes& raw) {
    if (state_ == State::Failed) {
        throw PaxError(ErrorCode::SessionFailed, error_message(ErrorCode::SessionFailed));
    }
    if (state_ == State::Complete) {
        throw PaxError(ErrorCode::IllegalTransition, "session is already complete");
    }
    try {
        Frame frame = parse_frame(raw);
        last_frame_ = frame;
        if (config_.role == Role::Client) {
            if (state_ == State::Idle) {
                return handle_std1(frame);
            }
            if (state_ == State::WaitStd3) {
                return handle_std3(frame);
            }
        } else {
            if (state_ == State::WaitStd2) {
                return handle_std2(frame);
            }
            if (state_ == State::WaitStd4) {
                return handle_std4(frame);
            }
        }
        throw PaxError(ErrorCode::IllegalTransition, "frame is not valid in the current state");
    } catch (const PaxError&) {
        mark_failed();
        throw;
    } catch (const std::exception& error) {
        mark_failed();
        throw PaxError(ErrorCode::CryptoFailure, error.what());
    }
}

void PaxEndpoint::validate_suite(const Frame& frame) const {
    if (frame.mac_id != kMacHmacSha256_128) {
        throw PaxError(ErrorCode::UnsupportedMacId, error_message(ErrorCode::UnsupportedMacId));
    }
    if (frame.dh_group_id != 0) {
        throw PaxError(ErrorCode::UnsupportedDhGroup, error_message(ErrorCode::UnsupportedDhGroup));
    }
    if (frame.public_key_id != 0) {
        throw PaxError(ErrorCode::UnsupportedPublicKey,
                       error_message(ErrorCode::UnsupportedPublicKey));
    }
}

void PaxEndpoint::validate_flags(const Frame& frame) const {
    if ((frame.flags & static_cast<std::uint8_t>(Flag::MoreFragments)) != 0) {
        throw PaxError(ErrorCode::UnsupportedFlags, "fragmented frames are not supported");
    }
    if ((frame.flags & static_cast<std::uint8_t>(Flag::ReservedMask)) != 0) {
        throw PaxError(ErrorCode::UnsupportedFlags, error_message(ErrorCode::UnsupportedFlags));
    }
    const bool ce = (frame.flags & static_cast<std::uint8_t>(Flag::CiphertextEnabled)) != 0;
    const bool ai = (frame.flags & static_cast<std::uint8_t>(Flag::AdeIncluded)) != 0;
    if (ce && !ai) {
        throw PaxError(ErrorCode::InconsistentCe, error_message(ErrorCode::InconsistentCe));
    }
}

void PaxEndpoint::validate_expected_op(const Frame& frame, OpCode expected) const {
    if (frame.op != static_cast<std::uint8_t>(expected)) {
        throw PaxError(ErrorCode::IllegalTransition, "unexpected PAX op-code");
    }
}

void PaxEndpoint::validate_expected_code(const Frame& frame, std::uint8_t expected) const {
    if (frame.code != expected) {
        throw PaxError(ErrorCode::SessionMismatch, "EAP request/response direction mismatch");
    }
}

void PaxEndpoint::mark_failed() {
    state_ = State::Failed;
    has_keys_ = false;
    std::fill(authentication_key_.begin(), authentication_key_.end(), 0);
    std::fill(nonce_.begin(), nonce_.end(), 0);
    std::fill(peer_nonce_.begin(), peer_nonce_.end(), 0);
}

Bytes PaxEndpoint::generate_nonce() const {
    if (!config_.fixed_nonce.empty()) {
        return config_.fixed_nonce;
    }
    std::random_device device;
    std::mt19937_64 engine(device());
    Bytes nonce(kNonceLength);
    for (std::size_t index = 0; index < nonce.size(); index += 8) {
        const std::uint64_t value = engine();
        for (std::size_t byte = 0; byte < 8; ++byte) {
            nonce[index + byte] = static_cast<std::uint8_t>(value >> (8u * (7u - byte)));
        }
    }
    return nonce;
}

Bytes PaxEndpoint::make_std1(std::uint8_t identifier) {
    nonce_ = generate_nonce();
    if (nonce_.size() != kNonceLength) {
        throw PaxError(ErrorCode::InvalidA, "generated A is not 32 octets");
    }
    Frame frame = build_frame(kEapRequest, identifier, OpCode::Std1, 0,
                              nonce_, {}, {}, {}, {});
    Bytes raw = encode_frame(frame, {});
    state_ = State::WaitStd2;
    return raw;
}

std::optional<Bytes> PaxEndpoint::handle_std1(Frame frame) {
    validate_expected_code(frame, kEapRequest);
    validate_expected_op(frame, OpCode::Std1);
    validate_suite(frame);
    validate_flags(frame);
    if ((frame.flags & static_cast<std::uint8_t>(Flag::AdeIncluded)) != 0) {
        throw PaxError(ErrorCode::UnexpectedAde, "PAX_STD-1 cannot carry ADE");
    }
    peer_nonce_ = frame.a;
    if (peer_nonce_.size() != kNonceLength) {
        throw PaxError(ErrorCode::InvalidA, error_message(ErrorCode::InvalidA));
    }
    identifier_ = frame.identifier;
    expected_identifier_ = static_cast<std::uint8_t>(identifier_ + 1);
    verify_icv(frame.raw, {});
    return make_std2(frame.identifier);
}

std::optional<Bytes> PaxEndpoint::handle_std2(Frame frame) {
    validate_expected_code(frame, kEapResponse);
    validate_expected_op(frame, OpCode::Std2);
    validate_suite(frame);
    validate_flags(frame);
    if (frame.identifier != expected_identifier_) {
        throw PaxError(ErrorCode::SessionMismatch, "STD-2 identifier does not match STD-1");
    }
    if (frame.cid != config_.cid) {
        throw PaxError(ErrorCode::InvalidCid, error_message(ErrorCode::InvalidCid));
    }
    if (frame.b.size() != kNonceLength || frame.b == nonce_) {
        throw PaxError(ErrorCode::InvalidB, error_message(ErrorCode::InvalidB));
    }
    peer_nonce_ = frame.b;
    keys_ = derive_key_schedule(authentication_key_, nonce_, peer_nonce_);
    has_keys_ = true;

    const Bytes entropy = concat({nonce_, peer_nonce_});
    const Bytes expected_mac = truncate_16(
        crypto::hmac_sha256(keys_.ck, concat({nonce_, peer_nonce_, frame.cid})));
    if (!crypto::constant_time_equal(expected_mac, frame.mac_ck)) {
        throw PaxError(ErrorCode::InvalidMacCk, error_message(ErrorCode::InvalidMacCk));
    }
    verify_icv(frame.raw, keys_.ick);
    last_ade_ = handle_ade(frame, OpCode::Std2);
    return make_std3(static_cast<std::uint8_t>(frame.identifier + 1));
}

std::optional<Bytes> PaxEndpoint::handle_std3(Frame frame) {
    validate_expected_code(frame, kEapRequest);
    validate_expected_op(frame, OpCode::Std3);
    validate_suite(frame);
    validate_flags(frame);
    if (frame.identifier != expected_identifier_) {
        throw PaxError(ErrorCode::SessionMismatch, "STD-3 identifier does not match STD-2");
    }
    const Bytes expected_mac = truncate_16(
        crypto::hmac_sha256(keys_.ck, concat({nonce_, config_.cid})));
    if (!crypto::constant_time_equal(expected_mac, frame.mac_ck)) {
        throw PaxError(ErrorCode::InvalidMacCk, error_message(ErrorCode::InvalidMacCk));
    }
    verify_icv(frame.raw, keys_.ick);
    last_ade_ = handle_ade(frame, OpCode::Std3);
    return make_std4(frame.identifier);
}

std::optional<Bytes> PaxEndpoint::handle_std4(Frame frame) {
    validate_expected_code(frame, kEapResponse);
    if (frame.op == static_cast<std::uint8_t>(OpCode::Std4)) {
        validate_expected_op(frame, OpCode::Std4);
    } else if (config_.accept_legacy_ack &&
               frame.op == static_cast<std::uint8_t>(OpCode::Ack)) {
        validate_expected_op(frame, OpCode::Ack);
    } else {
        throw PaxError(ErrorCode::IllegalTransition, "expected PAX_STD-4 or PAX-ACK");
    }
    validate_suite(frame);
    validate_flags(frame);
    if (frame.identifier != expected_identifier_) {
        throw PaxError(ErrorCode::SessionMismatch, "STD-4 identifier does not match STD-3");
    }
    verify_icv(frame.raw, keys_.ick);
    last_ade_ = handle_ade(frame, OpCode::Std4);
    state_ = State::Complete;
    return std::nullopt;
}

Bytes PaxEndpoint::make_std2(std::uint8_t identifier) {
    nonce_ = generate_nonce();
    if (nonce_.size() != kNonceLength || nonce_ == peer_nonce_) {
        throw PaxError(ErrorCode::InvalidB, error_message(ErrorCode::InvalidB));
    }
    keys_ = derive_key_schedule(authentication_key_, peer_nonce_, nonce_);
    has_keys_ = true;
    const Bytes entropy = session_entropy();
    const PendingAde pending = pending_ade(OpCode::Std2);
    const Bytes ade = outgoing_ade(keys_, OpCode::Std2, pending.elements, pending.encrypted,
                                   entropy);
    std::uint8_t flags = ade.empty() ? 0 : static_cast<std::uint8_t>(Flag::AdeIncluded);
    if (!ade.empty() && pending.encrypted) {
        flags |= static_cast<std::uint8_t>(Flag::CiphertextEnabled);
    }
    const Bytes mac = truncate_16(
        crypto::hmac_sha256(keys_.ck, concat({peer_nonce_, nonce_, config_.cid})));
    Frame frame = build_frame(kEapResponse, identifier, OpCode::Std2, flags,
                              {}, nonce_, config_.cid, mac, ade);
    const Bytes raw = encode_frame(frame, keys_.ick);
    state_ = State::WaitStd3;
    return raw;
}

Bytes PaxEndpoint::make_std3(std::uint8_t identifier) {
    identifier_ = identifier;
    expected_identifier_ = identifier;
    const Bytes entropy = concat({nonce_, peer_nonce_});
    const PendingAde pending = pending_ade(OpCode::Std3);
    const Bytes ade = outgoing_ade(keys_, OpCode::Std3, pending.elements, pending.encrypted,
                                   entropy);
    std::uint8_t flags = ade.empty() ? 0 : static_cast<std::uint8_t>(Flag::AdeIncluded);
    if (!ade.empty() && pending.encrypted) {
        flags |= static_cast<std::uint8_t>(Flag::CiphertextEnabled);
    }
    const Bytes mac = truncate_16(
        crypto::hmac_sha256(keys_.ck, concat({peer_nonce_, config_.cid})));
    Frame frame = build_frame(kEapRequest, identifier, OpCode::Std3, flags,
                              {}, {}, {}, mac, ade);
    const Bytes raw = encode_frame(frame, keys_.ick);
    state_ = State::WaitStd4;
    return raw;
}

Bytes PaxEndpoint::make_std4(std::uint8_t identifier) {
    identifier_ = identifier;
    const Bytes entropy = concat({peer_nonce_, nonce_});
    const PendingAde pending = pending_ade(OpCode::Std4);
    const Bytes ade = outgoing_ade(keys_, OpCode::Std4, pending.elements, pending.encrypted,
                                   entropy);
    std::uint8_t flags = ade.empty() ? 0 : static_cast<std::uint8_t>(Flag::AdeIncluded);
    if (!ade.empty() && pending.encrypted) {
        flags |= static_cast<std::uint8_t>(Flag::CiphertextEnabled);
    }
    const OpCode op = config_.emit_legacy_ack ? OpCode::Ack : OpCode::Std4;
    Frame frame = build_frame(kEapResponse, identifier, op, flags,
                              {}, {}, {}, {}, ade);
    const Bytes raw = encode_frame(frame, keys_.ick);
    state_ = State::Complete;
    return raw;
}

std::vector<AdeElement> PaxEndpoint::handle_ade(const Frame& frame, OpCode op) {
    if (!(frame.flags & static_cast<std::uint8_t>(Flag::AdeIncluded))) {
        return {};
    }
    if (frame.ade_raw.empty()) {
        throw PaxError(ErrorCode::MissingAde, error_message(ErrorCode::MissingAde));
    }
    const Bytes entropy = concat({peer_nonce_, nonce_});
    if ((frame.flags & static_cast<std::uint8_t>(Flag::CiphertextEnabled)) != 0) {
        return decrypt_ade(keys_, op, frame.ade_raw, entropy);
    }
    return decode_ade(frame.ade_raw);
}

Bytes PaxEndpoint::session_entropy() const {
    if (config_.role == Role::Client) {
        return concat({peer_nonce_, nonce_});
    }
    return concat({nonce_, peer_nonce_});
}

PaxEndpoint::PendingAde PaxEndpoint::pending_ade(OpCode op) const {
    switch (op) {
    case OpCode::Std2:
        return std2_ade_.value_or(PendingAde{});
    case OpCode::Std3:
        return std3_ade_.value_or(PendingAde{});
    case OpCode::Std4:
    case OpCode::Ack:
        return std4_ade_.value_or(PendingAde{});
    default:
        return {};
    }
}

} // namespace eap_pax
