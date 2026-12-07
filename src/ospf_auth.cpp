#include "ospf_crypto/ospf_auth.h"

#include <algorithm>
#include <cstring>
#include <utility>

namespace ospf {
namespace {

inline std::uint16_t read_be16(const std::uint8_t* data)
{
    return static_cast<std::uint16_t>(
        (static_cast<std::uint16_t>(data[0]) << 8u) |
        static_cast<std::uint16_t>(data[1]));
}

inline std::uint32_t read_be32(const std::uint8_t* data)
{
    return (static_cast<std::uint32_t>(data[0]) << 24u) |
           (static_cast<std::uint32_t>(data[1]) << 16u) |
           (static_cast<std::uint32_t>(data[2]) << 8u) |
           static_cast<std::uint32_t>(data[3]);
}

inline void write_be16(std::uint8_t* data, std::uint16_t value)
{
    data[0] = static_cast<std::uint8_t>(value >> 8u);
    data[1] = static_cast<std::uint8_t>(value);
}

inline void write_be32(std::uint8_t* data, std::uint32_t value)
{
    data[0] = static_cast<std::uint8_t>(value >> 24u);
    data[1] = static_cast<std::uint8_t>(value >> 16u);
    data[2] = static_cast<std::uint8_t>(value >> 8u);
    data[3] = static_cast<std::uint8_t>(value);
}

bool constant_time_equal(const std::uint8_t* left, const std::uint8_t* right,
                         std::size_t size)
{
    volatile std::uint8_t difference = 0;
    for (std::size_t i = 0; i < size; ++i) {
        difference = static_cast<std::uint8_t>(difference | (left[i] ^ right[i]));
    }
    return difference == 0;
}

std::optional<std::size_t> options_offset(const OspfHeader& header)
{
    if (header.type == PacketType::Hello) {
        if (header.packet_length < 34) {
            return std::nullopt;
        }
        return kOspfHeaderSize + 9;
    }
    if (header.type == PacketType::DatabaseDescription) {
        if (header.packet_length < 32) {
            return std::nullopt;
        }
        return kOspfHeaderSize + 2;
    }
    return std::nullopt;
}

bool validate_lls_tlvs(const std::uint8_t* data, std::size_t size)
{
    if (size < 2) {
        return false;
    }

    std::size_t position = 2;
    while (position < size) {
        if (size - position < 4) {
            position = size;
            break;
        }
        const std::uint16_t value_length = read_be16(data + position + 2);
        const std::size_t tlv_length = 4u + static_cast<std::size_t>(value_length);
        if (tlv_length > size - position) {
            return false;
        }
        const std::size_t aligned_length = (tlv_length + 3u) & ~std::size_t(3u);
        if (aligned_length > size - position) {
            return false;
        }
        position += aligned_length;
    }

    return position == size;
}

} // namespace

bool is_valid_packet_type(std::uint8_t type)
{
    return type >= static_cast<std::uint8_t>(PacketType::Hello) &&
           type <= static_cast<std::uint8_t>(PacketType::LinkStateAck);
}

const char* auth_error_message(AuthError error)
{
    switch (error) {
    case AuthError::Ok:
        return "ok";
    case AuthError::NullArgument:
        return "null packet pointer";
    case AuthError::TruncatedHeader:
        return "packet shorter than OSPFv2 header";
    case AuthError::BadVersion:
        return "OSPF version is not 2";
    case AuthError::BadPacketType:
        return "invalid OSPF packet type";
    case AuthError::BadPacketLength:
        return "invalid OSPF packet length";
    case AuthError::AuthTypeNotCryptographic:
        return "AuType is not cryptographic authentication type 2";
    case AuthError::AuthDataLengthInvalid:
        return "Auth Data Len is not the SHA-256 digest size";
    case AuthError::AuthTrailerSizeMismatch:
        return "authentication trailer overlaps the OSPF packet";
    case AuthError::LlsLengthInvalid:
        return "invalid LLS block length";
    case AuthError::LlsBoundaryMismatch:
        return "LLS block does not exactly precede the authentication trailer";
    case AuthError::LlsMalformed:
        return "malformed LLS type/length/value chain";
    case AuthError::UnknownKeyId:
        return "unknown Key ID";
    case AuthError::KeyNotYetValid:
        return "key is not yet valid";
    case AuthError::KeyExpired:
        return "key has expired";
    case AuthError::NoUsableKey:
        return "no usable key for transmission";
    case AuthError::DigestMismatch:
        return "HMAC-SHA-256 digest mismatch";
    case AuthError::SequenceRegression:
        return "cryptographic sequence number did not increase";
    case AuthError::RestartWindowExceeded:
        return "restart count is outside the configured window";
    }
    return "unknown authentication error";
}

AuthError parse_packet(const std::uint8_t* data, std::size_t size, PacketLayout& layout)
{
    layout = {};

    if (data == nullptr) {
        return AuthError::NullArgument;
    }
    if (size < kOspfHeaderSize) {
        return AuthError::TruncatedHeader;
    }

    OspfHeader header;
    header.version = data[0];
    if (!is_valid_packet_type(data[1])) {
        return AuthError::BadPacketType;
    }
    header.type = static_cast<PacketType>(data[1]);
    header.packet_length = read_be16(data + 2);
    header.router_id = read_be32(data + 4);
    header.area_id = read_be32(data + 8);
    header.checksum = read_be16(data + 12);
    header.auth_type = read_be16(data + 14);
    header.reserved = read_be16(data + 16);
    header.key_id = data[18];
    header.auth_data_length = data[19];
    header.sequence = read_be32(data + 20);
    layout.header = header;

    if (header.version != 2) {
        return AuthError::BadVersion;
    }
    if (header.packet_length < kOspfHeaderSize || header.packet_length > size) {
        return AuthError::BadPacketLength;
    }
    if (header.type == PacketType::Hello && header.packet_length < 34) {
        return AuthError::BadPacketLength;
    }
    if (header.type == PacketType::DatabaseDescription && header.packet_length < 32) {
        return AuthError::BadPacketLength;
    }
    if (header.auth_type != kCryptographicAuthType) {
        return AuthError::AuthTypeNotCryptographic;
    }
    if (header.auth_data_length != kSha256DigestSize ||
        header.auth_data_length > size - kOspfHeaderSize) {
        return AuthError::AuthDataLengthInvalid;
    }

    const std::size_t digest_offset = size - header.auth_data_length;
    if (digest_offset < header.packet_length) {
        return AuthError::AuthTrailerSizeMismatch;
    }

    bool has_lls = false;
    if (const auto offset = options_offset(header)) {
        has_lls = (data[*offset] & kLlsOptionBit) != 0;
    }

    const std::size_t lls_offset = header.packet_length;
    std::size_t lls_bytes = 0;

    if (has_lls) {
        if (lls_offset + 4u > digest_offset) {
            return AuthError::LlsLengthInvalid;
        }
        const std::uint16_t lls_words = read_be16(data + lls_offset);
        if (lls_words == 0) {
            return AuthError::LlsLengthInvalid;
        }
        lls_bytes = static_cast<std::size_t>(lls_words) * 4u;
        if (lls_offset + lls_bytes != digest_offset) {
            return AuthError::LlsBoundaryMismatch;
        }
    } else if (lls_offset != digest_offset) {
        return AuthError::LlsBoundaryMismatch;
    }

    layout.ospf_bytes = header.packet_length;
    layout.has_lls = has_lls;
    layout.lls_offset = lls_offset;
    layout.lls_bytes = lls_bytes;
    layout.digest_offset = digest_offset;
    layout.total_bytes = size;
    return AuthError::Ok;
}

std::array<std::uint8_t, kSha256DigestSize>
make_apad(std::optional<std::uint32_t> source_address)
{
    std::array<std::uint8_t, kSha256DigestSize> apad{};
    for (std::size_t i = 0; i < apad.size(); ++i) {
        apad[i] = 0x87u;
        apad[i + 1] = 0x8Fu;
        apad[i + 2] = 0xE1u;
        apad[i + 3] = 0xF3u;
        i += 3;
    }
    if (source_address.has_value()) {
        write_be32(apad.data(), *source_address);
    }
    return apad;
}

bool KeyRing::add(AuthKey key)
{
    if (key.secret.empty() || !(key.valid_from < key.valid_until)) {
        return false;
    }
    keys_.push_back(std::move(key));
    return true;
}

bool KeyRing::add(std::uint8_t key_id, const std::vector<std::uint8_t>& secret)
{
    AuthKey key;
    key.key_id = key_id;
    key.secret = secret;
    return add(std::move(key));
}

bool KeyRing::add(std::uint8_t key_id, const std::string& secret)
{
    std::vector<std::uint8_t> bytes(secret.begin(), secret.end());
    return add(key_id, bytes);
}

bool KeyRing::add(std::uint8_t key_id, const std::vector<std::uint8_t>& secret,
                  TimePoint valid_from, TimePoint valid_until)
{
    AuthKey key;
    key.key_id = key_id;
    key.secret = secret;
    key.valid_from = valid_from;
    key.valid_until = valid_until;
    return add(std::move(key));
}

bool KeyRing::add(std::uint8_t key_id, const std::string& secret,
                  TimePoint valid_from, TimePoint valid_until)
{
    std::vector<std::uint8_t> bytes(secret.begin(), secret.end());
    return add(key_id, bytes, valid_from, valid_until);
}

std::vector<const AuthKey*> KeyRing::find_by_id(std::uint8_t key_id) const
{
    std::vector<const AuthKey*> result;
    for (const auto& key : keys_) {
        if (key.key_id == key_id) {
            result.push_back(&key);
        }
    }
    return result;
}

const AuthKey* KeyRing::select_for_send(TimePoint now) const
{
    const AuthKey* selected = nullptr;
    for (const auto& key : keys_) {
        if (!key.valid_at(now)) {
            continue;
        }
        if (selected == nullptr || key.valid_from > selected->valid_from ||
            (key.valid_from == selected->valid_from && key.key_id > selected->key_id)) {
            selected = &key;
        }
    }
    return selected;
}

std::size_t KeyRing::size() const
{
    return keys_.size();
}

bool KeyRing::empty() const
{
    return keys_.empty();
}

void KeyRing::clear()
{
    keys_.clear();
}

std::vector<AuthKey> KeyRing::keys() const
{
    return keys_;
}

AuthEngine::AuthEngine(KeyRing keys, AuthConfig config)
    : keys_(std::move(keys)), config_(config)
{
}

AuthEngine::AuthEngine(AuthConfig config)
    : config_(config)
{
}

AuthResult AuthEngine::verify(const std::uint8_t* data, std::size_t size,
                              std::optional<std::uint32_t> source_address,
                              TimePoint now)
{
    AuthResult result;

    if (data == nullptr) {
        result.error = AuthError::NullArgument;
        return result;
    }

    PacketLayout layout;
    const AuthError parsed = parse_packet(data, size, layout);
    if (parsed != AuthError::Ok) {
        result.error = parsed;
        result.header = layout.header;
        return result;
    }

    result.header = layout.header;
    result.lls_bytes = layout.lls_bytes;
    result.digest_offset = layout.digest_offset;

    if (layout.header.auth_type != kCryptographicAuthType) {
        result.error = AuthError::AuthTypeNotCryptographic;
        return result;
    }

    const auto candidates = keys_.find_by_id(layout.header.key_id);
    if (candidates.empty()) {
        result.error = AuthError::UnknownKeyId;
        return result;
    }

    bool any_valid = false;
    bool any_future = false;
    bool any_expired = false;
    for (const auto* key : candidates) {
        if (key->valid_at(now)) {
            any_valid = true;
        } else if (now < key->valid_from) {
            any_future = true;
        } else {
            any_expired = true;
        }
    }
    if (!any_valid) {
        result.error = any_future && !any_expired ? AuthError::KeyNotYetValid
                                                  : AuthError::KeyExpired;
        return result;
    }

    const auto apad = make_apad(source_address);
    bool digest_matched = false;
    for (const auto* key : candidates) {
        if (!key->valid_at(now)) {
            continue;
        }
        HmacSha256 hmac(key->secret);
        hmac.update(data, layout.digest_offset);
        hmac.update(apad.data(), apad.size());
        const auto expected = hmac.finalize();
        if (constant_time_equal(expected.data(), data + layout.digest_offset,
                                expected.size())) {
            digest_matched = true;
            result.matched_key_id = key->key_id;
            break;
        }
    }
    if (!digest_matched) {
        result.error = AuthError::DigestMismatch;
        return result;
    }

    if (layout.has_lls && config_.validate_lls_tlvs &&
        !validate_lls_tlvs(data + layout.lls_offset, layout.lls_bytes)) {
        result.error = AuthError::LlsMalformed;
        return result;
    }

    ReplayKey replay_key;
    replay_key.area_id = layout.header.area_id;
    replay_key.router_id = layout.header.router_id;
    replay_key.type = layout.header.type;

    const AuthError sequence_error =
        check_and_commit_sequence(replay_key, layout.header.sequence);
    if (sequence_error != AuthError::Ok) {
        result.error = sequence_error;
        return result;
    }

    result.accepted = true;
    result.error = AuthError::Ok;
    return result;
}

AuthResult AuthEngine::verify(const std::vector<std::uint8_t>& packet,
                              std::optional<std::uint32_t> source_address,
                              TimePoint now)
{
    return verify(packet.data(), packet.size(), source_address, now);
}

SignResult AuthEngine::sign(std::vector<std::uint8_t> packet, const SignOptions& options)
{
    SignResult result;

    if (packet.size() < kOspfHeaderSize) {
        result.error = AuthError::TruncatedHeader;
        return result;
    }
    if (packet[0] != 2) {
        result.error = AuthError::BadVersion;
        return result;
    }
    if (!is_valid_packet_type(packet[1])) {
        result.error = AuthError::BadPacketType;
        return result;
    }

    OspfHeader header;
    header.type = static_cast<PacketType>(packet[1]);
    header.packet_length = read_be16(packet.data() + 2);
    if (header.packet_length < kOspfHeaderSize || header.packet_length > packet.size()) {
        result.error = AuthError::BadPacketLength;
        return result;
    }
    if (header.type == PacketType::Hello && header.packet_length < 34) {
        result.error = AuthError::BadPacketLength;
        return result;
    }
    if (header.type == PacketType::DatabaseDescription && header.packet_length < 32) {
        result.error = AuthError::BadPacketLength;
        return result;
    }

    bool has_lls = false;
    if (const auto offset = options_offset(header)) {
        has_lls = (packet[*offset] & kLlsOptionBit) != 0;
    }

    const std::size_t lls_offset = header.packet_length;
    std::size_t lls_bytes = 0;
    if (has_lls) {
        if (lls_offset + 4u > packet.size()) {
            result.error = AuthError::LlsLengthInvalid;
            return result;
        }
        const std::uint16_t lls_words = read_be16(packet.data() + lls_offset);
        if (lls_words == 0) {
            result.error = AuthError::LlsLengthInvalid;
            return result;
        }
        lls_bytes = static_cast<std::size_t>(lls_words) * 4u;
        if (lls_offset + lls_bytes != packet.size()) {
            result.error = AuthError::LlsBoundaryMismatch;
            return result;
        }
        if (config_.validate_lls_tlvs &&
            !validate_lls_tlvs(packet.data() + lls_offset, lls_bytes)) {
            result.error = AuthError::LlsMalformed;
            return result;
        }
    } else if (packet.size() != lls_offset) {
        result.error = AuthError::LlsBoundaryMismatch;
        return result;
    }

    const AuthKey* selected_key = nullptr;
    if (options.key_id.has_value()) {
        const auto candidates = keys_.find_by_id(*options.key_id);
        if (candidates.empty()) {
            result.error = AuthError::UnknownKeyId;
            return result;
        }
        bool any_future = false;
        bool any_expired = false;
        for (const auto* key : candidates) {
            if (!key->valid_at(options.now)) {
                if (options.now < key->valid_from) {
                    any_future = true;
                } else {
                    any_expired = true;
                }
                continue;
            }
            if (selected_key == nullptr || key->valid_from > selected_key->valid_from ||
                (key->valid_from == selected_key->valid_from &&
                 key->key_id > selected_key->key_id)) {
                selected_key = key;
            }
        }
        if (selected_key == nullptr) {
            result.error = any_future && !any_expired ? AuthError::KeyNotYetValid
                                                      : AuthError::KeyExpired;
            return result;
        }
    } else {
        selected_key = keys_.select_for_send(options.now);
        if (selected_key == nullptr) {
            result.error = AuthError::NoUsableKey;
            return result;
        }
    }

    const std::size_t authenticated_size = packet.size();
    packet.resize(authenticated_size + kSha256DigestSize, 0);

    packet[12] = 0;
    packet[13] = 0;
    write_be16(packet.data() + 14, kCryptographicAuthType);
    write_be16(packet.data() + 16, 0);
    packet[18] = selected_key->key_id;
    packet[19] = static_cast<std::uint8_t>(kSha256DigestSize);
    write_be32(packet.data() + 20, options.sequence);

    const auto apad = make_apad(options.source_address);
    HmacSha256 hmac(selected_key->secret);
    hmac.update(packet.data(), authenticated_size);
    hmac.update(apad.data(), apad.size());
    const auto digest = hmac.finalize();
    std::copy(digest.begin(), digest.end(), packet.begin() + authenticated_size);

    result.error = AuthError::Ok;
    result.key_id = selected_key->key_id;
    result.packet = std::move(packet);
    return result;
}

KeyRing& AuthEngine::keys()
{
    return keys_;
}

const KeyRing& AuthEngine::keys() const
{
    return keys_;
}

const AuthConfig& AuthEngine::config() const
{
    return config_;
}

void AuthEngine::set_config(const AuthConfig& config)
{
    config_ = config;
}

void AuthEngine::clear_replay_state()
{
    replay_states_.clear();
}

void AuthEngine::forget_neighbor(std::uint32_t area_id, std::uint32_t router_id)
{
    for (auto it = replay_states_.begin(); it != replay_states_.end();) {
        if (it->first.area_id == area_id && it->first.router_id == router_id) {
            it = replay_states_.erase(it);
        } else {
            ++it;
        }
    }
}

std::size_t AuthEngine::replay_state_count() const
{
    return replay_states_.size();
}

AuthError AuthEngine::check_and_commit_sequence(const ReplayKey& key,
                                                std::uint32_t sequence)
{
    auto it = replay_states_.find(key);
    if (it == replay_states_.end()) {
        ReplayState state;
        state.last_sequence = sequence;
        state.accepted_packets = 1;
        replay_states_.emplace(key, state);
        return AuthError::Ok;
    }

    if (sequence <= it->second.last_sequence) {
        return AuthError::SequenceRegression;
    }

    const std::uint32_t restart_delta =
        (sequence >> 16u) - (it->second.last_sequence >> 16u);
    if (restart_delta > config_.restart_window) {
        return AuthError::RestartWindowExceeded;
    }

    it->second.last_sequence = sequence;
    ++it->second.accepted_packets;
    return AuthError::Ok;
}

} // namespace ospf
