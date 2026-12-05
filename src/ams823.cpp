#include "arinc823/ams823.hpp"

#include <algorithm>
#include <cstring>
#include <deque>
#include <limits>
#include <utility>

namespace arinc823 {

const char* error_code_name(ErrorCode code) {
    switch (code) {
    case ErrorCode::Ok: return "Ok";
    case ErrorCode::InvalidArgument: return "InvalidArgument";
    case ErrorCode::InvalidFrame: return "InvalidFrame";
    case ErrorCode::UnsupportedVersion: return "UnsupportedVersion";
    case ErrorCode::UnknownMessageType: return "UnknownMessageType";
    case ErrorCode::IdMismatch: return "IdMismatch";
    case ErrorCode::PolicyMismatch: return "PolicyMismatch";
    case ErrorCode::DirectionMismatch: return "DirectionMismatch";
    case ErrorCode::TimestampSkew: return "TimestampSkew";
    case ErrorCode::CounterInvalid: return "CounterInvalid";
    case ErrorCode::ReplayDetected: return "ReplayDetected";
    case ErrorCode::AuthenticationFailed: return "AuthenticationFailed";
    case ErrorCode::SignatureInvalid: return "SignatureInvalid";
    case ErrorCode::SignatureCallbackMissing: return "SignatureCallbackMissing";
    case ErrorCode::PolicyDowngrade: return "PolicyDowngrade";
    case ErrorCode::RateLimited: return "RateLimited";
    case ErrorCode::HandshakeState: return "HandshakeState";
    case ErrorCode::RekeyState: return "RekeyState";
    case ErrorCode::RekeyRequired: return "RekeyRequired";
    case ErrorCode::KeyExhausted: return "KeyExhausted";
    case ErrorCode::CallbackFailed: return "CallbackFailed";
    case ErrorCode::FrameTooLarge: return "FrameTooLarge";
    case ErrorCode::PeerError: return "PeerError";
    }
    return "UnknownErrorCode";
}

PolicyTable::PolicyTable() : default_mode_(ProtectMode::EncryptMac) {}

PolicyTable::PolicyTable(ProtectMode default_mode) : default_mode_(default_mode) {}

void PolicyTable::add_rule(const std::string& ground_id,
                           const std::string& policy_id,
                           const std::string& category,
                           ProtectMode required_mode) {
    rules_.push_back(PolicyRule{ground_id, policy_id, category, required_mode});
}

ProtectMode PolicyTable::required_mode(const std::string& ground_id,
                                      const std::string& policy_id,
                                      const std::string& category) const {
    ProtectMode result = default_mode_;
    const auto strength = [](ProtectMode mode) {
        return static_cast<int>(mode);
    };
    for (const PolicyRule& rule : rules_) {
        const bool entity_matches =
            rule.ground_id == ground_id && rule.policy_id == policy_id;
        const bool category_matches =
            rule.category == "*" || rule.category == category;
        if (entity_matches && category_matches &&
            strength(rule.required_mode) > strength(result)) {
            result = rule.required_mode;
        }
    }
    return result;
}

bool PolicyTable::accepts(ProtectMode mode, const std::string& ground_id,
                         const std::string& policy_id,
                         const std::string& category) const {
    return static_cast<int>(mode) >=
           static_cast<int>(required_mode(ground_id, policy_id, category));
}

ReplayWindow::ReplayWindow(std::uint32_t window_size)
    : window_size_(window_size == 0 ? 32u : std::min(window_size, 64u)) {}

bool ReplayWindow::accept(std::uint32_t count) {
    if (count == 0 || count > kMaxMsgCount24) {
        return false;
    }

    if (high_water_ == 0) {
        high_water_ = count;
        bits_ = 1ULL;
        return true;
    }

    if (count > high_water_) {
        const std::uint32_t delta = count - high_water_;
        if (delta >= 64u) {
            bits_ = 0;
        } else {
            bits_ <<= delta;
        }
        high_water_ = count;
        bits_ |= 1ULL;
        return true;
    }

    const std::uint32_t distance = high_water_ - count;
    if (distance >= window_size_) {
        return false;
    }

    const std::uint64_t mask = 1ULL << distance;
    if ((bits_ & mask) != 0) {
        return false;
    }
    bits_ |= mask;
    return true;
}

void ReplayWindow::reset() {
    high_water_ = 0;
    bits_ = 0;
}

namespace {

constexpr std::size_t kWireHeaderSize = 66;

void append_u8(Bytes& output, std::uint8_t value) {
    output.push_back(value);
}

void append_u16_be(Bytes& output, std::uint16_t value) {
    output.push_back(static_cast<std::uint8_t>((value >> 8) & 0xffu));
    output.push_back(static_cast<std::uint8_t>(value & 0xffu));
}

void append_u24_be(Bytes& output, std::uint32_t value) {
    output.push_back(static_cast<std::uint8_t>((value >> 16) & 0xffu));
    output.push_back(static_cast<std::uint8_t>((value >> 8) & 0xffu));
    output.push_back(static_cast<std::uint8_t>(value & 0xffu));
}

void append_u64_be(Bytes& output, std::uint64_t value) {
    for (std::size_t index = 0; index < 8; ++index) {
        const std::size_t shift = 56u - index * 8u;
        output.push_back(static_cast<std::uint8_t>((value >> shift) & 0xffu));
    }
}

std::uint8_t read_u8(const Bytes& input, std::size_t& position) {
    return input[position++];
}

std::uint16_t read_u16_be(const Bytes& input, std::size_t& position) {
    const std::uint16_t value =
        static_cast<std::uint16_t>((static_cast<std::uint16_t>(input[position]) << 8) |
                                  input[position + 1]);
    position += 2;
    return value;
}

std::uint32_t read_u24_be(const Bytes& input, std::size_t& position) {
    const std::uint32_t value =
        (static_cast<std::uint32_t>(input[position]) << 16) |
        (static_cast<std::uint32_t>(input[position + 1]) << 8) |
        static_cast<std::uint32_t>(input[position + 2]);
    position += 3;
    return value;
}

std::uint64_t read_u64_be(const Bytes& input, std::size_t& position) {
    std::uint64_t value = 0;
    for (std::size_t index = 0; index < 8; ++index) {
        value = (value << 8) | input[position++];
    }
    return value;
}

void append_fixed_id(Bytes& output, const std::string& identifier) {
    Bytes field(kIdFieldSize, 0);
    const std::size_t length =
        std::min(identifier.size(), kIdFieldSize - 1);
    std::memcpy(field.data(), identifier.data(), length);
    output.insert(output.end(), field.begin(), field.end());
}

std::string read_fixed_id(const Bytes& input, std::size_t& position) {
    const std::size_t start = position;
    while (position < start + kIdFieldSize && input[position] != 0) {
        ++position;
    }
    const std::string identifier(
        reinterpret_cast<const char*>(input.data() + start), position - start);
    position = start + kIdFieldSize;
    return identifier;
}

void append_prefixed_string(Bytes& output, const std::string& value) {
    append_u16_be(output, static_cast<std::uint16_t>(value.size()));
    output.insert(output.end(), value.begin(), value.end());
}

Bytes concat_bytes(std::initializer_list<Bytes> parts) {
    std::size_t total = 0;
    for (const Bytes& part : parts) {
        total += part.size();
    }
    Bytes result;
    result.reserve(total);
    for (const Bytes& part : parts) {
        result.insert(result.end(), part.begin(), part.end());
    }
    return result;
}

Bytes serialize_header(const AmsHeader& header) {
    Bytes result;
    result.reserve(kWireHeaderSize);
    append_u8(result, header.version);
    append_u8(result, static_cast<std::uint8_t>(header.type));
    append_u8(result, static_cast<std::uint8_t>(header.mode));
    append_u8(result, header.flags);
    append_u64_be(result, header.timestamp_ms);
    append_u24_be(result, header.msg_count);
    append_u8(result, static_cast<std::uint8_t>(header.direction));
    append_u8(result, header.epoch);
    append_u8(result, 0);
    append_fixed_id(result, header.ids.aircraft_id);
    append_fixed_id(result, header.ids.ground_id);
    append_fixed_id(result, header.ids.policy_id);
    return result;
}

std::size_t inferred_tag_length(const AmsHeader& header) {
    if (header.type == MsgType::Init) {
        return 0;
    }
    if (header.type == MsgType::Resp) {
        return kTagSize;
    }
    return header.mode == ProtectMode::None ? 0 : kTagSize;
}

bool timestamp_within_window(std::uint64_t timestamp_ms, std::int64_t now_ms,
                             std::int64_t skew_ms) {
    const std::int64_t timestamp = static_cast<std::int64_t>(timestamp_ms);
    const std::int64_t difference =
        now_ms >= timestamp ? now_ms - timestamp : timestamp - now_ms;
    return difference <= skew_ms;
}

Direction opposite_direction(Direction direction) {
    return direction == Direction::GroundToAir ? Direction::AirToGround
                                                 : Direction::GroundToAir;
}

Bytes encode_random_payload(const Bytes& random, const Bytes& signature) {
    Bytes payload;
    payload.reserve(kRandomSize + 2 + signature.size());
    payload.insert(payload.end(), random.begin(), random.end());
    append_u16_be(payload, static_cast<std::uint16_t>(signature.size()));
    payload.insert(payload.end(), signature.begin(), signature.end());
    return payload;
}

bool decode_random_payload(const Bytes& payload, Bytes& random, Bytes& signature) {
    if (payload.size() < kRandomSize + 2) {
        return false;
    }
    random.assign(payload.begin(), payload.begin() + kRandomSize);
    std::size_t position = kRandomSize;
    const std::uint16_t signature_length = read_u16_be(payload, position);
    if (payload.size() != kRandomSize + 2u + signature_length) {
        return false;
    }
    signature.assign(payload.begin() + static_cast<std::ptrdiff_t>(position),
                     payload.end());
    return true;
}

Bytes encode_data_payload(const std::string& category, const Bytes& body) {
    Bytes payload;
    payload.reserve(2 + category.size() + body.size());
    append_u16_be(payload, static_cast<std::uint16_t>(category.size()));
    payload.insert(payload.end(), category.begin(), category.end());
    payload.insert(payload.end(), body.begin(), body.end());
    return payload;
}

bool decode_data_payload(const Bytes& payload, std::string& category,
                         Bytes& body) {
    if (payload.size() < 2) {
        return false;
    }
    std::size_t position = 0;
    const std::uint16_t category_length = read_u16_be(payload, position);
    if (payload.size() < position + category_length) {
        return false;
    }
    category.assign(reinterpret_cast<const char*>(payload.data() + position),
                    category_length);
    position += category_length;
    body.assign(payload.begin() + static_cast<std::ptrdiff_t>(position),
                payload.end());
    return true;
}

Bytes make_kdf_info(const std::string& label, const EntityIds& ids,
                    std::uint8_t epoch) {
    Bytes info;
    append_prefixed_string(info, label);
    append_prefixed_string(info, ids.aircraft_id);
    append_prefixed_string(info, ids.ground_id);
    append_prefixed_string(info, ids.policy_id);
    info.push_back(epoch);
    return info;
}

DirectionKeys derive_direction_keys(const Bytes& root, Direction direction,
                                    const EntityIds& ids,
                                    std::uint8_t epoch) {
    DirectionKeys keys;
    keys.epoch = epoch;
    const std::string direction_label =
        "AMS823/v1/direction-key/" +
        std::to_string(static_cast<unsigned>(direction));
    keys.mac_key = hkdf_sha256(
        root, Bytes{}, make_kdf_info(direction_label + "/mac", ids, epoch),
        kTagSize);
    keys.encryption_key = hkdf_sha256(
        root, Bytes{}, make_kdf_info(direction_label + "/enc", ids, epoch),
        kTagSize);
    return keys;
}

Bytes encrypt_body(const DirectionKeys& keys, const AmsHeader& header,
                   const Bytes& plaintext) {
    Bytes count_bytes;
    append_u24_be(count_bytes, header.msg_count);
    const Bytes nonce_input = concat_bytes(
        {Bytes{'A', 'M', 'S', '8', '2', '3', '-', 'H', 'M', 'A', 'C', '-',
               'C', 'T', 'R', '-', 'N', 'O', 'N', 'C', 'E'},
         Bytes{static_cast<std::uint8_t>(header.direction)},
         Bytes{header.epoch}, count_bytes});
    const Bytes nonce = hmac_sha256(keys.encryption_key, nonce_input);

    Bytes ciphertext(plaintext.size());
    std::uint64_t block_counter = 0;
    std::size_t offset = 0;
    while (offset < plaintext.size()) {
        Bytes block_input = nonce;
        append_u64_be(block_input, block_counter);
        const Bytes keystream = hmac_sha256(keys.encryption_key, block_input);
        const std::size_t take =
            std::min(keystream.size(), plaintext.size() - offset);
        for (std::size_t index = 0; index < take; ++index) {
            ciphertext[offset + index] =
                static_cast<std::uint8_t>(plaintext[offset + index] ^
                                          keystream[index]);
        }
        offset += take;
        ++block_counter;
    }
    return ciphertext;
}

Bytes frame_mac_input(const AmsFrame& frame) {
    return concat_bytes({serialize_header(frame.header), frame.payload});
}

Bytes compute_frame_tag(const DirectionKeys& keys, const AmsFrame& frame) {
    return hmac_sha256(keys.mac_key, frame_mac_input(frame));
}

bool verify_frame_tag(const DirectionKeys& keys, const AmsFrame& frame) {
    if (frame.tag.size() != kTagSize) {
        return false;
    }
    const Bytes expected = compute_frame_tag(keys, frame);
    return constant_time_equal(expected, frame.tag);
}

void purge_failures(std::deque<std::int64_t>& failures, std::int64_t now_ms,
                    std::uint32_t window_ms) {
    while (!failures.empty() &&
           now_ms - failures.front() >= static_cast<std::int64_t>(window_ms)) {
        failures.pop_front();
    }
}

void record_failure(std::deque<std::int64_t>& failures, std::int64_t now_ms,
                    std::uint32_t window_ms) {
    purge_failures(failures, now_ms, window_ms);
    failures.push_back(now_ms);
}

} // namespace

Bytes AmsFrame::encode() const {
    Bytes wire = serialize_header(header);
    wire.insert(wire.end(), payload.begin(), payload.end());
    wire.insert(wire.end(), tag.begin(), tag.end());
    return wire;
}

bool AmsFrame::decode(const Bytes& wire, AmsFrame& output, ErrorCode& error) {
    if (wire.size() < kWireHeaderSize) {
        error = ErrorCode::InvalidFrame;
        return false;
    }

    std::size_t position = 0;
    AmsHeader header;
    header.version = read_u8(wire, position);

    const std::uint8_t type_byte = read_u8(wire, position);
    if (type_byte < static_cast<std::uint8_t>(MsgType::Init) ||
        type_byte > static_cast<std::uint8_t>(MsgType::Err)) {
        error = ErrorCode::UnknownMessageType;
        return false;
    }
    header.type = static_cast<MsgType>(type_byte);

    const std::uint8_t mode_byte = read_u8(wire, position);
    if (mode_byte > static_cast<std::uint8_t>(ProtectMode::EncryptMac)) {
        error = ErrorCode::InvalidFrame;
        return false;
    }
    header.mode = static_cast<ProtectMode>(mode_byte);
    header.flags = read_u8(wire, position);
    header.timestamp_ms = read_u64_be(wire, position);
    header.msg_count = read_u24_be(wire, position);
    if (header.msg_count > kMaxMsgCount24) {
        error = ErrorCode::CounterInvalid;
        return false;
    }

    const std::uint8_t direction_byte = read_u8(wire, position);
    if (direction_byte < static_cast<std::uint8_t>(Direction::GroundToAir) ||
        direction_byte > static_cast<std::uint8_t>(Direction::AirToGround)) {
        error = ErrorCode::InvalidFrame;
        return false;
    }
    header.direction = static_cast<Direction>(direction_byte);
    header.epoch = read_u8(wire, position);
    position += 1;

    header.ids.aircraft_id = read_fixed_id(wire, position);
    header.ids.ground_id = read_fixed_id(wire, position);
    header.ids.policy_id = read_fixed_id(wire, position);

    if (position != kWireHeaderSize) {
        error = ErrorCode::InvalidFrame;
        return false;
    }

    const std::size_t tag_length = inferred_tag_length(header);
    if (wire.size() < kWireHeaderSize + tag_length) {
        error = ErrorCode::InvalidFrame;
        return false;
    }

    output.header = header;
    output.payload.assign(wire.begin() + kWireHeaderSize,
                          wire.end() - static_cast<std::ptrdiff_t>(tag_length));
    output.tag.assign(wire.end() - static_cast<std::ptrdiff_t>(tag_length),
                      wire.end());
    error = ErrorCode::Ok;
    return true;
}

Bytes derive_handshake_mac_key(const AmsConfig& config, const EntityIds& ids,
                               const Bytes& initiator_random,
                               const Bytes& responder_random) {
    const Bytes salt = concat_bytes({initiator_random, responder_random});
    const Bytes info =
        make_kdf_info("AMS823/v1/handshake-auth", ids, 0);
    return hkdf_sha256(config.provisioned_secret, salt, info, kTagSize);
}

SessionKeys derive_session_keys(const AmsConfig& config, const EntityIds& ids,
                                const Bytes& initiator_random,
                                const Bytes& responder_random) {
    const Bytes salt = concat_bytes({initiator_random, responder_random});
    SessionKeys keys;
    keys.root = hkdf_sha256(
        config.provisioned_secret, salt,
        make_kdf_info("AMS823/v1/session-root", ids, 0), kTagSize);
    keys.ground_to_air =
        derive_direction_keys(keys.root, Direction::GroundToAir, ids, 0);
    keys.air_to_ground =
        derive_direction_keys(keys.root, Direction::AirToGround, ids, 0);
    return keys;
}

SessionKeys derive_rekey_keys(const SessionKeys& previous,
                              const Bytes& initiator_random,
                              const Bytes& responder_random,
                              const EntityIds& ids, std::uint8_t new_epoch) {
    const Bytes salt = concat_bytes({initiator_random, responder_random});
    SessionKeys keys;
    keys.root = hkdf_sha256(
        previous.root, salt,
        make_kdf_info("AMS823/v1/rekey-root", ids, new_epoch), kTagSize);
    keys.ground_to_air = derive_direction_keys(
        keys.root, Direction::GroundToAir, ids, new_epoch);
    keys.air_to_ground = derive_direction_keys(
        keys.root, Direction::AirToGround, ids, new_epoch);
    return keys;
}

AmsDirectionChannel::AmsDirectionChannel(Direction direction, EntityIds ids,
                                         DirectionKeys keys, AmsConfig config,
                                         PolicyTable policy, ClockFn clock)
    : direction_(direction),
      ids_(std::move(ids)),
      keys_(std::move(keys)),
      config_(std::move(config)),
      policy_(std::move(policy)),
      clock_(clock ? std::move(clock)
                   : ClockFn([]() -> std::int64_t { return system_now_ms(); })),
      replay_window_(config_.replay_window) {}

std::uint32_t AmsDirectionChannel::last_sent_count() const {
    return next_send_count_ <= 1u ? 0u : next_send_count_ - 1u;
}

bool AmsDirectionChannel::rekey_required() const {
    return next_send_count_ >= config_.rekey_at_count;
}

void AmsDirectionChannel::replace_keys(DirectionKeys keys) {
    secure_erase(keys_.mac_key);
    secure_erase(keys_.encryption_key);
    keys_ = std::move(keys);
    replay_window_.reset();
    next_send_count_ = 1;
}

AmsResult<Bytes> AmsDirectionChannel::seal_data(const std::string& category,
                                                const Bytes& plaintext,
                                                ProtectMode mode) {
    if (category.empty() || category.size() > 0xffffu) {
        return ams_error<Bytes>(ErrorCode::InvalidArgument,
                                 "Invalid message category");
    }
    if (mode != ProtectMode::None && mode != ProtectMode::MacOnly &&
        mode != ProtectMode::EncryptMac) {
        return ams_error<Bytes>(ErrorCode::InvalidArgument, "Invalid mode");
    }
    if (next_send_count_ >= config_.rekey_at_count) {
        return ams_error<Bytes>(ErrorCode::RekeyRequired,
                                "Counter threshold reached; rekey required");
    }
    if (next_send_count_ > kMaxMsgCount24) {
        return ams_error<Bytes>(ErrorCode::KeyExhausted,
                                "24-bit message counter exhausted");
    }

    AmsHeader header;
    header.version = config_.protocol_version;
    header.type = MsgType::Data;
    header.mode = mode;
    header.timestamp_ms = static_cast<std::uint64_t>(clock_());
    header.msg_count = next_send_count_;
    header.direction = direction_;
    header.epoch = keys_.epoch;
    header.ids = ids_;

    Bytes protected_body = plaintext;
    if (mode == ProtectMode::EncryptMac) {
        protected_body = encrypt_body(keys_, header, plaintext);
    }

    AmsFrame frame;
    frame.header = header;
    frame.payload = encode_data_payload(category, protected_body);
    if (mode != ProtectMode::None) {
        frame.tag = compute_frame_tag(keys_, frame);
    }

    Bytes wire = frame.encode();
    ++next_send_count_;
    return ams_ok(std::move(wire));
}

AmsResult<AmsOpenedData> AmsDirectionChannel::open_data(const AmsFrame& frame) {
    const AmsHeader& header = frame.header;
    if (header.type != MsgType::Data) {
        return ams_error<AmsOpenedData>(ErrorCode::InvalidFrame,
                                        "Expected S_DATA");
    }
    if (header.version != config_.protocol_version) {
        return ams_error<AmsOpenedData>(ErrorCode::UnsupportedVersion,
                                         "Unsupported AMS version");
    }
    if (header.ids.aircraft_id != ids_.aircraft_id ||
        header.ids.ground_id != ids_.ground_id) {
        return ams_error<AmsOpenedData>(ErrorCode::IdMismatch,
                                         "Entity identifiers do not match");
    }
    if (header.ids.policy_id != ids_.policy_id) {
        return ams_error<AmsOpenedData>(ErrorCode::PolicyMismatch,
                                         "Policy identifier does not match");
    }

    if (header.mode == ProtectMode::MacOnly ||
        header.mode == ProtectMode::EncryptMac) {
        if (!verify_frame_tag(keys_, frame)) {
            return ams_error<AmsOpenedData>(ErrorCode::AuthenticationFailed,
                                            "S_DATA authentication tag mismatch");
        }
    } else if (header.mode != ProtectMode::None) {
        return ams_error<AmsOpenedData>(ErrorCode::InvalidFrame,
                                        "Unknown protection mode");
    }

    if (header.direction != direction_) {
        return ams_error<AmsOpenedData>(ErrorCode::DirectionMismatch,
                                        "Direction-bound channel mismatch");
    }
    if (!timestamp_within_window(header.timestamp_ms, clock_(),
                                 config_.clock_skew_ms)) {
        return ams_error<AmsOpenedData>(ErrorCode::TimestampSkew,
                                        "Timestamp outside configured window");
    }

    std::string category;
    Bytes protected_body;
    if (!decode_data_payload(frame.payload, category, protected_body)) {
        return ams_error<AmsOpenedData>(ErrorCode::InvalidFrame,
                                        "Malformed S_DATA payload");
    }

    if (!policy_.accepts(header.mode, ids_.ground_id, ids_.policy_id,
                         category)) {
        return ams_error<AmsOpenedData>(ErrorCode::PolicyDowngrade,
                                        "Protection mode violates policy");
    }

    Bytes plaintext;
    if (header.mode == ProtectMode::EncryptMac) {
        plaintext = encrypt_body(keys_, header, protected_body);
    } else {
        plaintext = std::move(protected_body);
    }

    if (header.msg_count == 0 || header.msg_count > kMaxMsgCount24) {
        return ams_error<AmsOpenedData>(ErrorCode::CounterInvalid,
                                        "Invalid 24-bit message count");
    }
    if (!replay_window_.accept(header.msg_count)) {
        return ams_error<AmsOpenedData>(ErrorCode::ReplayDetected,
                                        "Replayed or wrapped message count");
    }

    AmsOpenedData opened;
    opened.category = std::move(category);
    opened.plaintext = std::move(plaintext);
    opened.mode = header.mode;
    opened.msg_count = header.msg_count;
    opened.epoch = header.epoch;
    return ams_ok(std::move(opened));
}

AmsResult<Bytes> AmsDirectionChannel::seal_rekey_request(const Bytes& random) {
    if (random.size() != kRandomSize) {
        return ams_error<Bytes>(ErrorCode::InvalidArgument, "Bad rekey random");
    }
    if (next_send_count_ > kMaxMsgCount24) {
        return ams_error<Bytes>(ErrorCode::KeyExhausted,
                                "Counter exhausted before rekey");
    }

    AmsHeader header;
    header.version = config_.protocol_version;
    header.type = MsgType::Rekey;
    header.mode = ProtectMode::MacOnly;
    header.flags = kRekeyRequestFlag;
    header.timestamp_ms = static_cast<std::uint64_t>(clock_());
    header.msg_count = next_send_count_;
    header.direction = direction_;
    header.epoch = keys_.epoch;
    header.ids = ids_;

    AmsFrame frame;
    frame.header = header;
    frame.payload = random;
    frame.tag = compute_frame_tag(keys_, frame);
    Bytes wire = frame.encode();
    ++next_send_count_;
    return ams_ok(std::move(wire));
}

AmsResult<Bytes> AmsDirectionChannel::seal_rekey_response_binding(
    const Bytes& random, const Bytes& binding_random) {
    if (random.size() != kRandomSize || binding_random.size() != kRandomSize) {
        return ams_error<Bytes>(ErrorCode::InvalidArgument, "Bad rekey randoms");
    }
    if (next_send_count_ > kMaxMsgCount24) {
        return ams_error<Bytes>(ErrorCode::KeyExhausted,
                                "Counter exhausted before rekey response");
    }

    AmsHeader header;
    header.version = config_.protocol_version;
    header.type = MsgType::Rekey;
    header.mode = ProtectMode::MacOnly;
    header.flags = kRekeyResponseFlag;
    header.timestamp_ms = static_cast<std::uint64_t>(clock_());
    header.msg_count = next_send_count_;
    header.direction = direction_;
    header.epoch = keys_.epoch;
    header.ids = ids_;

    AmsFrame frame;
    frame.header = header;
    frame.payload = random;
    const Bytes tag_input =
        concat_bytes({binding_random, serialize_header(header), random});
    frame.tag = hmac_sha256(keys_.mac_key, tag_input);
    Bytes wire = frame.encode();
    ++next_send_count_;
    return ams_ok(std::move(wire));
}

AmsResult<Bytes> AmsDirectionChannel::verify_rekey_request(const AmsFrame& frame) {
    const AmsHeader& header = frame.header;
    if (header.type != MsgType::Rekey ||
        (header.flags & kRekeyRequestFlag) == 0 ||
        (header.flags & kRekeyResponseFlag) != 0) {
        return ams_error<Bytes>(ErrorCode::InvalidFrame, "Expected S_REKEY request");
    }
    if (header.version != config_.protocol_version ||
        header.ids.aircraft_id != ids_.aircraft_id ||
        header.ids.ground_id != ids_.ground_id ||
        header.ids.policy_id != ids_.policy_id) {
        return ams_error<Bytes>(ErrorCode::IdMismatch, "Rekey identity mismatch");
    }
    if (header.mode != ProtectMode::MacOnly || !verify_frame_tag(keys_, frame)) {
        return ams_error<Bytes>(ErrorCode::AuthenticationFailed,
                                "Rekey request authentication failed");
    }
    if (header.direction != direction_) {
        return ams_error<Bytes>(ErrorCode::DirectionMismatch,
                                 "Rekey direction mismatch");
    }
    if (!timestamp_within_window(header.timestamp_ms, clock_(),
                                 config_.clock_skew_ms)) {
        return ams_error<Bytes>(ErrorCode::TimestampSkew, "Rekey timestamp skew");
    }
    if (frame.payload.size() != kRandomSize) {
        return ams_error<Bytes>(ErrorCode::InvalidFrame, "Malformed rekey random");
    }
    if (!replay_window_.accept(header.msg_count)) {
        return ams_error<Bytes>(ErrorCode::ReplayDetected,
                                "Rekey counter replay rejected");
    }
    return ams_ok(frame.payload);
}

AmsResult<Bytes> AmsDirectionChannel::verify_rekey_response(
    const AmsFrame& frame, const Bytes& binding_random) {
    const AmsHeader& header = frame.header;
    if (header.type != MsgType::Rekey ||
        (header.flags & kRekeyResponseFlag) == 0 ||
        (header.flags & kRekeyRequestFlag) != 0) {
        return ams_error<Bytes>(ErrorCode::InvalidFrame, "Expected S_REKEY response");
    }
    if (binding_random.size() != kRandomSize ||
        header.version != config_.protocol_version ||
        header.ids.aircraft_id != ids_.aircraft_id ||
        header.ids.ground_id != ids_.ground_id ||
        header.ids.policy_id != ids_.policy_id) {
        return ams_error<Bytes>(ErrorCode::IdMismatch, "Rekey response identity mismatch");
    }
    if (header.mode != ProtectMode::MacOnly) {
        return ams_error<Bytes>(ErrorCode::AuthenticationFailed,
                                 "Rekey response mode invalid");
    }

    const Bytes tag_input =
        concat_bytes({binding_random, serialize_header(header), frame.payload});
    if (frame.tag.size() != kTagSize ||
        !constant_time_equal(hmac_sha256(keys_.mac_key, tag_input), frame.tag)) {
        return ams_error<Bytes>(ErrorCode::AuthenticationFailed,
                                "Rekey response authentication failed");
    }
    if (header.direction != direction_) {
        return ams_error<Bytes>(ErrorCode::DirectionMismatch,
                                 "Rekey response direction mismatch");
    }
    if (!timestamp_within_window(header.timestamp_ms, clock_(),
                                 config_.clock_skew_ms)) {
        return ams_error<Bytes>(ErrorCode::TimestampSkew,
                                "Rekey response timestamp skew");
    }
    if (frame.payload.size() != kRandomSize) {
        return ams_error<Bytes>(ErrorCode::InvalidFrame, "Malformed rekey response");
    }
    if (!replay_window_.accept(header.msg_count)) {
        return ams_error<Bytes>(ErrorCode::ReplayDetected,
                                "Rekey response counter replay rejected");
    }
    return ams_ok(frame.payload);
}

AmsResult<Bytes> AmsDirectionChannel::open_error(const AmsFrame& frame) {
    const AmsHeader& header = frame.header;
    if (header.type != MsgType::Err) {
        return ams_error<Bytes>(ErrorCode::InvalidFrame, "Expected S_ERR");
    }
    if (header.version != config_.protocol_version ||
        header.ids.aircraft_id != ids_.aircraft_id ||
        header.ids.ground_id != ids_.ground_id ||
        header.ids.policy_id != ids_.policy_id) {
        return ams_error<Bytes>(ErrorCode::IdMismatch, "S_ERR identity mismatch");
    }
    if (header.mode == ProtectMode::None ||
        (header.mode == ProtectMode::MacOnly && !verify_frame_tag(keys_, frame)) ||
        (header.mode == ProtectMode::EncryptMac && !verify_frame_tag(keys_, frame))) {
        return ams_error<Bytes>(ErrorCode::AuthenticationFailed,
                                "Unauthenticated S_ERR ignored");
    }
    if (header.direction != direction_) {
        return ams_error<Bytes>(ErrorCode::DirectionMismatch, "S_ERR direction mismatch");
    }
    if (!timestamp_within_window(header.timestamp_ms, clock_(),
                                 config_.clock_skew_ms)) {
        return ams_error<Bytes>(ErrorCode::TimestampSkew, "S_ERR timestamp skew");
    }
    if (!replay_window_.accept(header.msg_count)) {
        return ams_error<Bytes>(ErrorCode::ReplayDetected, "S_ERR counter replay");
    }
    return ams_ok(frame.payload);
}

AmsEndpoint::AmsEndpoint(AmsConfig config, Role role, EntityIds ids,
                         PolicyTable policy, SignatureCallbacks signatures,
                         ClockFn clock)
    : config_(std::move(config)),
      role_(role),
      ids_(std::move(ids)),
      policy_(std::move(policy)),
      signatures_(std::move(signatures)),
      clock_(clock ? std::move(clock)
                   : ClockFn([]() -> std::int64_t { return system_now_ms(); })) {}

AmsStatus AmsEndpoint::validate_config() const {
    if (config_.protocol_version != kProtocolVersion) {
        return AmsStatus::failure(ErrorCode::UnsupportedVersion,
                                  "Only AMS protocol version 1 is supported");
    }
    if (config_.provisioned_secret.size() < 16) {
        return AmsStatus::failure(ErrorCode::InvalidArgument,
                                  "Provisioned shared secret is too short");
    }
    if (config_.clock_skew_ms < 0) {
        return AmsStatus::failure(ErrorCode::InvalidArgument,
                                  "Clock skew window cannot be negative");
    }
    if (config_.replay_window == 0 || config_.replay_window > 64) {
        return AmsStatus::failure(ErrorCode::InvalidArgument,
                                  "Replay window must be between 1 and 64");
    }
    if (config_.rekey_at_count < 1 || config_.rekey_at_count > kMaxMsgCount24) {
        return AmsStatus::failure(ErrorCode::InvalidArgument,
                                  "Rekey threshold outside 24-bit counter range");
    }
    if (config_.max_frame_bytes < kWireHeaderSize + kTagSize) {
        return AmsStatus::failure(ErrorCode::InvalidArgument,
                                  "Maximum frame size is too small");
    }
    if (config_.max_failures_per_window == 0) {
        return AmsStatus::failure(ErrorCode::InvalidArgument,
                                  "Failure rate limit must be nonzero");
    }
    if (!ids_.valid()) {
        return AmsStatus::failure(ErrorCode::InvalidArgument,
                                  "Entity and policy identifiers are invalid");
    }
    return AmsStatus::success();
}

Direction AmsEndpoint::expected_incoming_direction() const {
    return role_ == Role::Aircraft ? Direction::GroundToAir
                                    : Direction::AirToGround;
}

Direction AmsEndpoint::local_outgoing_direction() const {
    return opposite_direction(expected_incoming_direction());
}

const std::string& AmsEndpoint::local_signer_id() const {
    return role_ == Role::Aircraft ? ids_.aircraft_id : ids_.ground_id;
}

ErrorCode AmsEndpoint::check_identities(const EntityIds& ids) const {
    if (ids.aircraft_id != ids_.aircraft_id ||
        ids.ground_id != ids_.ground_id) {
        return ErrorCode::IdMismatch;
    }
    if (ids.policy_id != ids_.policy_id) {
        return ErrorCode::PolicyMismatch;
    }
    return ErrorCode::Ok;
}

bool AmsEndpoint::timestamp_valid(std::uint64_t timestamp_ms) const {
    return timestamp_within_window(timestamp_ms, clock_(),
                                   config_.clock_skew_ms);
}

void AmsEndpoint::install_session_keys(SessionKeys keys, std::uint8_t epoch) {
    if (established_ && ground_to_air_ && air_to_ground_) {
        ground_to_air_->replace_keys(keys.ground_to_air);
        air_to_ground_->replace_keys(keys.air_to_ground);
    } else {
        ground_to_air_ = std::make_unique<AmsDirectionChannel>(
            Direction::GroundToAir, ids_, keys.ground_to_air, config_, policy_,
            clock_);
        air_to_ground_ = std::make_unique<AmsDirectionChannel>(
            Direction::AirToGround, ids_, keys.air_to_ground, config_, policy_,
            clock_);
    }

    secure_erase(session_keys_.root);
    secure_erase(session_keys_.ground_to_air.mac_key);
    secure_erase(session_keys_.ground_to_air.encryption_key);
    secure_erase(session_keys_.air_to_ground.mac_key);
    secure_erase(session_keys_.air_to_ground.encryption_key);

    session_keys_ = std::move(keys);
    epoch_ = epoch;
    established_ = true;
}

AmsDirectionChannel& AmsEndpoint::channel(Direction direction) {
    return direction == Direction::GroundToAir ? *ground_to_air_
                                               : *air_to_ground_;
}

const AmsDirectionChannel& AmsEndpoint::channel(Direction direction) const {
    return direction == Direction::GroundToAir ? *ground_to_air_
                                               : *air_to_ground_;
}

std::uint32_t AmsEndpoint::last_send_count(Direction direction) const {
    if (!established_) {
        return 0;
    }
    return channel(direction).last_sent_count();
}

AmsResult<Bytes> AmsEndpoint::start_handshake() {
    AmsStatus configuration = validate_config();
    if (!configuration.ok) {
        return ams_error<Bytes>(configuration.code, configuration.message);
    }
    if (!signatures_.verify) {
        return ams_error<Bytes>(ErrorCode::SignatureCallbackMissing,
                                "Host signature verification callback is required");
    }

    const Bytes initiator_random = random_bytes(kRandomSize);
    AmsHeader header;
    header.version = config_.protocol_version;
    header.type = MsgType::Init;
    header.mode = ProtectMode::None;
    header.timestamp_ms = static_cast<std::uint64_t>(clock_());
    header.msg_count = 0;
    header.direction = local_outgoing_direction();
    header.epoch = 0;
    header.ids = ids_;

    const Bytes header_bytes = serialize_header(header);
    const Bytes signature_transcript =
        concat_bytes({header_bytes, initiator_random});
    Bytes signature;
    if (signatures_.sign) {
        signature = signatures_.sign(local_signer_id(), signature_transcript);
    }
    if (signature.size() > 0xffffu) {
        return ams_error<Bytes>(ErrorCode::CallbackFailed,
                                "Host signature is too large");
    }

    AmsFrame frame;
    frame.header = header;
    frame.payload = encode_random_payload(initiator_random, signature);
    const Bytes wire = frame.encode();

    handshake_init_header_ = header_bytes;
    handshake_init_random_ = initiator_random;
    handshake_init_direction_ = header.direction;
    handshake_active_ = true;
    handshake_is_initiator_ = true;
    return ams_ok(wire);
}

AmsIncoming AmsEndpoint::handle_initialization(const AmsFrame& frame) {
    AmsIncoming incoming;
    AmsStatus configuration = validate_config();
    if (!configuration.ok) {
        incoming.status = configuration;
        return incoming;
    }

    const AmsHeader& header = frame.header;
    if (header.version != config_.protocol_version) {
        incoming.status = AmsStatus::failure(ErrorCode::UnsupportedVersion,
                                             "Unsupported S_INIT version");
        return incoming;
    }
    const ErrorCode identity_error = check_identities(header.ids);
    if (identity_error != ErrorCode::Ok) {
        incoming.status = AmsStatus::failure(identity_error,
                                             "S_INIT identity tuple mismatch");
        return incoming;
    }
    if (header.direction != expected_incoming_direction()) {
        incoming.status = AmsStatus::failure(ErrorCode::DirectionMismatch,
                                             "S_INIT arrived on wrong direction");
        return incoming;
    }
    if (!timestamp_valid(header.timestamp_ms)) {
        incoming.status = AmsStatus::failure(ErrorCode::TimestampSkew,
                                             "S_INIT timestamp outside window");
        return incoming;
    }

    Bytes initiator_random;
    Bytes signature;
    if (!decode_random_payload(frame.payload, initiator_random, signature)) {
        incoming.status = AmsStatus::failure(ErrorCode::InvalidFrame,
                                             "Malformed S_INIT payload");
        return incoming;
    }
    if (!signatures_.verify) {
        incoming.status = AmsStatus::failure(
            ErrorCode::SignatureCallbackMissing,
            "Host signature verification callback is required");
        return incoming;
    }

    const std::string signer_id =
        header.direction == Direction::AirToGround ? ids_.aircraft_id
                                                    : ids_.ground_id;
    const Bytes signature_transcript =
        concat_bytes({serialize_header(header), initiator_random});
    if (!signatures_.verify(signer_id, signature_transcript, signature)) {
        incoming.status = AmsStatus::failure(ErrorCode::SignatureInvalid,
                                             "S_INIT asymmetric signature invalid");
        return incoming;
    }

    const Bytes responder_random = random_bytes(kRandomSize);
    SessionKeys keys =
        derive_session_keys(config_, ids_, initiator_random, responder_random);
    const Bytes handshake_mac_key = derive_handshake_mac_key(
        config_, ids_, initiator_random, responder_random);

    AmsHeader response_header;
    response_header.version = config_.protocol_version;
    response_header.type = MsgType::Resp;
    response_header.mode = ProtectMode::MacOnly;
    response_header.timestamp_ms = static_cast<std::uint64_t>(clock_());
    response_header.msg_count = 0;
    response_header.direction = opposite_direction(header.direction);
    response_header.epoch = 0;
    response_header.ids = ids_;

    const Bytes response_header_bytes = serialize_header(response_header);
    const Bytes asymmetric_transcript = concat_bytes(
        {serialize_header(header), initiator_random, response_header_bytes,
         responder_random});
    Bytes response_signature;
    if (signatures_.sign) {
        response_signature =
            signatures_.sign(local_signer_id(), asymmetric_transcript);
    }

    AmsFrame response_frame;
    response_frame.header = response_header;
    response_frame.payload =
        encode_random_payload(responder_random, response_signature);
    const Bytes tag_input = concat_bytes(
        {serialize_header(header), initiator_random, response_header_bytes,
         response_frame.payload});
    response_frame.tag = hmac_sha256(handshake_mac_key, tag_input);
    incoming.response = response_frame.encode();

    install_session_keys(std::move(keys), 0);
    handshake_active_ = false;
    handshake_is_initiator_ = false;
    handshake_init_header_.clear();
    handshake_init_random_.clear();
    rekey_pending_ = RekeyPendingState{};
    incoming.status = AmsStatus::success();
    return incoming;
}

AmsStatus AmsEndpoint::handle_response(const AmsFrame& frame) {
    if (!handshake_active_ || !handshake_is_initiator_) {
        return AmsStatus::failure(ErrorCode::HandshakeState,
                                   "No pending S_INIT handshake");
    }

    const AmsHeader& header = frame.header;
    if (header.version != config_.protocol_version) {
        return AmsStatus::failure(ErrorCode::UnsupportedVersion,
                                 "Unsupported S_RESP version");
    }
    const ErrorCode identity_error = check_identities(header.ids);
    if (identity_error != ErrorCode::Ok) {
        return AmsStatus::failure(identity_error, "S_RESP identity tuple mismatch");
    }
    if (header.direction != opposite_direction(handshake_init_direction_)) {
        return AmsStatus::failure(ErrorCode::DirectionMismatch,
                                   "S_RESP arrived on wrong direction");
    }
    if (!timestamp_valid(header.timestamp_ms)) {
        return AmsStatus::failure(ErrorCode::TimestampSkew,
                                   "S_RESP timestamp outside window");
    }

    Bytes responder_random;
    Bytes signature;
    if (!decode_random_payload(frame.payload, responder_random, signature)) {
        return AmsStatus::failure(ErrorCode::InvalidFrame,
                                   "Malformed S_RESP payload");
    }
    if (!signatures_.verify) {
        return AmsStatus::failure(ErrorCode::SignatureCallbackMissing,
                                   "Host signature verification callback is required");
    }

    const std::string signer_id =
        header.direction == Direction::GroundToAir ? ids_.ground_id
                                                    : ids_.aircraft_id;
    const Bytes signature_transcript = concat_bytes(
        {handshake_init_header_, handshake_init_random_,
         serialize_header(header), responder_random});
    if (!signatures_.verify(signer_id, signature_transcript, signature)) {
        return AmsStatus::failure(ErrorCode::SignatureInvalid,
                                   "S_RESP asymmetric signature invalid");
    }

    SessionKeys keys = derive_session_keys(
        config_, ids_, handshake_init_random_, responder_random);
    const Bytes handshake_mac_key = derive_handshake_mac_key(
        config_, ids_, handshake_init_random_, responder_random);
    const Bytes tag_input = concat_bytes(
        {handshake_init_header_, handshake_init_random_, serialize_header(header),
         frame.payload});
    if (frame.tag.size() != kTagSize ||
        !constant_time_equal(hmac_sha256(handshake_mac_key, tag_input),
                             frame.tag)) {
        return AmsStatus::failure(ErrorCode::AuthenticationFailed,
                                   "S_RESP transcript tag mismatch");
    }

    install_session_keys(std::move(keys), 0);
    handshake_active_ = false;
    handshake_is_initiator_ = false;
    handshake_init_header_.clear();
    handshake_init_random_.clear();
    return AmsStatus::success();
}

AmsResult<Bytes> AmsEndpoint::send_data(const std::string& category,
                                        const Bytes& plaintext,
                                        ProtectMode mode) {
    if (!established_) {
        return ams_error<Bytes>(ErrorCode::HandshakeState,
                                 "Session is not established");
    }
    AmsStatus configuration = validate_config();
    if (!configuration.ok) {
        return ams_error<Bytes>(configuration.code, configuration.message);
    }

    const Direction direction = local_outgoing_direction();
    AmsResult<Bytes> sealed =
        channel(direction).seal_data(category, plaintext, mode);
    if (!sealed.ok) {
        return ams_error<Bytes>(sealed.code, sealed.message);
    }
    return ams_ok(std::move(sealed.value));
}

AmsResult<Bytes> AmsEndpoint::start_rekey(Direction direction) {
    if (!established_) {
        return ams_error<Bytes>(ErrorCode::HandshakeState,
                                 "Session is not established");
    }
    const Bytes rekey_random = random_bytes(kRandomSize);
    AmsResult<Bytes> request =
        channel(direction).seal_rekey_request(rekey_random);
    if (!request.ok) {
        return ams_error<Bytes>(request.code, request.message);
    }

    rekey_pending_.active = true;
    rekey_pending_.initiator = true;
    rekey_pending_.direction = direction;
    rekey_pending_.initiator_random = rekey_random;
    rekey_pending_.epoch = epoch_;
    return ams_ok(std::move(request.value));
}

AmsIncoming AmsEndpoint::handle_rekey(const AmsFrame& frame) {
    AmsIncoming incoming;
    const AmsHeader& header = frame.header;

    const bool is_request =
        (header.flags & kRekeyRequestFlag) != 0 &&
        (header.flags & kRekeyResponseFlag) == 0;
    const bool is_response =
        (header.flags & kRekeyResponseFlag) != 0 &&
        (header.flags & kRekeyRequestFlag) == 0;
    if (!is_request && !is_response) {
        incoming.status = AmsStatus::failure(ErrorCode::InvalidFrame,
                                               "Invalid S_REKEY flags");
        return incoming;
    }
    if (!established_) {
        incoming.status = AmsStatus::failure(ErrorCode::HandshakeState,
                                             "No established session for S_REKEY");
        return incoming;
    }

    if (is_request) {
        if (header.direction != expected_incoming_direction()) {
            incoming.status = AmsStatus::failure(ErrorCode::DirectionMismatch,
                                                   "S_REKEY request wrong direction");
            return incoming;
        }

        AmsResult<Bytes> request_random_result =
            channel(header.direction).verify_rekey_request(frame);
        if (!request_random_result.ok) {
            incoming.status = AmsStatus::failure(request_random_result.code,
                                                  request_random_result.message);
            return incoming;
        }

        if (epoch_ == std::numeric_limits<std::uint8_t>::max()) {
            incoming.status = AmsStatus::failure(ErrorCode::KeyExhausted,
                                                  "Rekey epoch exhausted");
            return incoming;
        }

        const Bytes response_random = random_bytes(kRandomSize);
        const std::uint8_t new_epoch = static_cast<std::uint8_t>(epoch_ + 1u);
        SessionKeys new_keys = derive_rekey_keys(
            session_keys_, request_random_result.value, response_random, ids_,
            new_epoch);
        const Direction response_direction = opposite_direction(header.direction);
        AmsResult<Bytes> response =
            channel(response_direction)
                .seal_rekey_response_binding(response_random,
                                             request_random_result.value);
        if (!response.ok) {
            incoming.status =
                AmsStatus::failure(response.code, response.message);
            return incoming;
        }

        Bytes response_wire = std::move(response.value);
        install_session_keys(std::move(new_keys), new_epoch);
        rekey_pending_ = RekeyPendingState{};
        incoming.response = std::move(response_wire);
        incoming.status = AmsStatus::success();
        return incoming;
    }

    if (!rekey_pending_.active || !rekey_pending_.initiator) {
        incoming.status = AmsStatus::failure(ErrorCode::RekeyState,
                                             "No pending S_REKEY request");
        return incoming;
    }
    if (header.direction != opposite_direction(rekey_pending_.direction)) {
        incoming.status = AmsStatus::failure(ErrorCode::DirectionMismatch,
                                             "S_REKEY response wrong direction");
        return incoming;
    }

    AmsResult<Bytes> response_random_result =
        channel(header.direction)
            .verify_rekey_response(frame, rekey_pending_.initiator_random);
    if (!response_random_result.ok) {
        incoming.status = AmsStatus::failure(response_random_result.code,
                                              response_random_result.message);
        return incoming;
    }
    if (epoch_ == std::numeric_limits<std::uint8_t>::max()) {
        incoming.status = AmsStatus::failure(ErrorCode::KeyExhausted,
                                              "Rekey epoch exhausted");
        return incoming;
    }

    const std::uint8_t new_epoch = static_cast<std::uint8_t>(epoch_ + 1u);
    SessionKeys new_keys = derive_rekey_keys(
        session_keys_, rekey_pending_.initiator_random,
        response_random_result.value, ids_, new_epoch);
    install_session_keys(std::move(new_keys), new_epoch);
    rekey_pending_ = RekeyPendingState{};
    incoming.status = AmsStatus::success();
    return incoming;
}

AmsIncoming AmsEndpoint::handle_error(const AmsFrame& frame) {
    AmsIncoming incoming;
    if (!established_) {
        incoming.status = AmsStatus::failure(
            ErrorCode::PeerError, "Unauthenticated S_ERR ignored without state reset");
        return incoming;
    }
    if (frame.header.direction != expected_incoming_direction()) {
        incoming.status = AmsStatus::failure(ErrorCode::DirectionMismatch,
                                               "S_ERR wrong direction");
        return incoming;
    }

    AmsResult<Bytes> error_payload = channel(frame.header.direction).open_error(frame);
    if (!error_payload.ok) {
        incoming.status =
            AmsStatus::failure(error_payload.code, error_payload.message);
        return incoming;
    }

    incoming.status = AmsStatus::success();
    incoming.peer_error = true;
    incoming.peer_error_text.assign(
        reinterpret_cast<const char*>(error_payload.value.data()),
        error_payload.value.size());
    return incoming;
}

AmsIncoming AmsEndpoint::process(const Bytes& wire) {
    AmsIncoming incoming;
    const std::int64_t now_ms = clock_();
    purge_failures(failure_times_, now_ms, config_.failure_window_ms);

    if (failure_times_.size() >= config_.max_failures_per_window) {
        incoming.status = AmsStatus::failure(
            ErrorCode::RateLimited, "Too many invalid AMS messages in window");
        return incoming;
    }
    if (wire.size() > config_.max_frame_bytes) {
        record_failure(failure_times_, now_ms, config_.failure_window_ms);
        incoming.status = AmsStatus::failure(ErrorCode::FrameTooLarge,
                                              "AMS frame exceeds configured limit");
        return incoming;
    }

    AmsFrame frame;
    ErrorCode decode_error = ErrorCode::Ok;
    if (!AmsFrame::decode(wire, frame, decode_error)) {
        record_failure(failure_times_, now_ms, config_.failure_window_ms);
        incoming.status = AmsStatus::failure(
            decode_error, "AMS frame decoding failed: " +
                              std::string(error_code_name(decode_error)));
        return incoming;
    }

    switch (frame.header.type) {
    case MsgType::Init:
        incoming = handle_initialization(frame);
        break;
    case MsgType::Resp: {
        AmsStatus response_status = handle_response(frame);
        incoming.status = response_status;
        break;
    }
    case MsgType::Data: {
        if (!established_) {
            incoming.status = AmsStatus::failure(ErrorCode::HandshakeState,
                                                 "S_DATA before session establishment");
            break;
        }
        if (frame.header.direction != expected_incoming_direction()) {
            incoming.status = AmsStatus::failure(ErrorCode::DirectionMismatch,
                                                  "S_DATA arrived on wrong direction");
            break;
        }
        AmsResult<AmsOpenedData> opened =
            channel(frame.header.direction).open_data(frame);
        if (opened.ok) {
            incoming.status = AmsStatus::success();
            incoming.data = std::move(opened.value);
        } else {
            incoming.status =
                AmsStatus::failure(opened.code, opened.message);
        }
        break;
    }
    case MsgType::Rekey:
        incoming = handle_rekey(frame);
        break;
    case MsgType::Err:
        incoming = handle_error(frame);
        break;
    }

    if (!incoming.status.ok) {
        record_failure(failure_times_, clock_(), config_.failure_window_ms);
    }
    return incoming;
}

} // namespace arinc823
