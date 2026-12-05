#include "bfd_guard/bfd_guard.hpp"

#include <algorithm>
#include <cstdio>
#include <cstring>
#include <stdexcept>
#include <utility>

namespace bfd_guard {

std::uint32_t readBigEndian32(const std::uint8_t* data) {
    return (static_cast<std::uint32_t>(data[0]) << 24) |
           (static_cast<std::uint32_t>(data[1]) << 16) |
           (static_cast<std::uint32_t>(data[2]) << 8) |
           static_cast<std::uint32_t>(data[3]);
}

void writeBigEndian32(std::uint8_t* data, std::uint32_t value) {
    data[0] = static_cast<std::uint8_t>((value >> 24) & 0xFFu);
    data[1] = static_cast<std::uint8_t>((value >> 16) & 0xFFu);
    data[2] = static_cast<std::uint8_t>((value >> 8) & 0xFFu);
    data[3] = static_cast<std::uint8_t>(value & 0xFFu);
}

std::string toHex(const std::uint8_t* data, std::size_t size) {
    static const char digits[] = "0123456789abcdef";
    std::string output;
    output.resize(size * 2);
    for (std::size_t i = 0; i < size; ++i) {
        output[i * 2] = digits[(data[i] >> 4) & 0x0F];
        output[i * 2 + 1] = digits[data[i] & 0x0F];
    }
    return output;
}

std::string toHex(const std::vector<std::uint8_t>& data) {
    return toHex(data.data(), data.size());
}

Flags Flags::decode(std::uint8_t raw_flags) {
    Flags flags;
    flags.raw = raw_flags;
    flags.state = static_cast<SessionState>((raw_flags & kStateMask) >> kStateShift);
    flags.poll = (raw_flags & kFlagPoll) != 0;
    flags.final_bit = (raw_flags & kFlagFinal) != 0;
    flags.control_plane_independent = (raw_flags & kFlagControlPlaneIndependent) != 0;
    flags.authentication_present = (raw_flags & kFlagAuthenticationPresent) != 0;
    flags.demand = (raw_flags & kFlagDemand) != 0;
    flags.multipoint_m = (raw_flags & kFlagMultipointM) != 0;
    return flags;
}

std::uint8_t Flags::encode() const {
    std::uint8_t raw = static_cast<std::uint8_t>(
        (static_cast<std::uint8_t>(state) & 0x03u) << kStateShift);
    if (poll) raw = static_cast<std::uint8_t>(raw | kFlagPoll);
    if (final_bit) raw = static_cast<std::uint8_t>(raw | kFlagFinal);
    if (control_plane_independent) raw = static_cast<std::uint8_t>(raw | kFlagControlPlaneIndependent);
    if (authentication_present) raw = static_cast<std::uint8_t>(raw | kFlagAuthenticationPresent);
    if (demand) raw = static_cast<std::uint8_t>(raw | kFlagDemand);
    if (multipoint_m) raw = static_cast<std::uint8_t>(raw | kFlagMultipointM);
    return raw;
}

ParseResult parsePacket(const std::uint8_t* data, std::size_t size, ParseOptions options) {
    ParseResult result;

    if (data == nullptr || size == 0) {
        result.error = ParseError::EmptyInput;
        result.message = "BFD packet is empty";
        return result;
    }
    if (size < kBasicHeaderSize) {
        result.error = ParseError::TruncatedHeader;
        result.message = "BFD basic header requires 24 bytes";
        result.packet.bytes.assign(data, data + size);
        return result;
    }

    result.packet.bytes.assign(data, data + size);
    const std::uint8_t* header = data;
    const std::uint8_t version_diagnostic = header[0];

    if ((version_diagnostic >> 4) != kProtocolVersion) {
        result.error = ParseError::BadVersion;
        result.message = "BFD version must be 1";
        return result;
    }

    result.packet.version = static_cast<std::uint8_t>(version_diagnostic >> 4);
    result.packet.diagnostic = static_cast<std::uint8_t>(version_diagnostic & 0x0Fu);
    result.packet.flags = Flags::decode(header[1]);
    result.packet.detect_mult = header[2];
    result.packet.length = header[3];

    if (result.packet.length < kBasicHeaderSize) {
        result.error = ParseError::LengthBelowHeader;
        result.message = "BFD Length is smaller than the 24-byte mandatory header";
        return result;
    }
    if (result.packet.length > size) {
        result.error = ParseError::LengthExceedsInput;
        result.message = "BFD Length exceeds the supplied packet length";
        return result;
    }
    if (options.require_exact_wire_length && result.packet.length != size) {
        result.error = ParseError::ExactLengthMismatch;
        result.message = "Supplied packet length does not match BFD Length";
        return result;
    }

    result.packet.my_discriminator = readBigEndian32(header + 4);
    result.packet.your_discriminator = readBigEndian32(header + 8);
    result.packet.desired_min_tx_interval = readBigEndian32(header + 12);
    result.packet.required_min_rx_interval = readBigEndian32(header + 16);
    result.packet.required_min_echo_rx_interval = readBigEndian32(header + 20);

    if (result.packet.flags.authentication_present) {
        if (size < kSha1DigestOffset) {
            result.error = ParseError::TruncatedAuthHeader;
            result.message = "SHA-1 authentication section is truncated before sequence";
            return result;
        }

        const std::uint8_t auth_type_byte = header[kSha1AuthOffset];
        const std::uint8_t auth_length = header[kSha1AuthOffset + 1];
        const std::uint8_t key_id = header[kSha1AuthOffset + 2];
        const std::uint8_t reserved = header[kSha1AuthOffset + 3];

        if (auth_type_byte != static_cast<std::uint8_t>(AuthType::KeyedSha1) &&
            auth_type_byte != static_cast<std::uint8_t>(AuthType::MeticulousKeyedSha1)) {
            result.error = ParseError::UnsupportedAuthType;
            result.message = "Only Keyed SHA-1 (4) and Meticulous Keyed SHA-1 (5) are supported";
            return result;
        }
        if (auth_length != kSha1AuthSectionSize) {
            result.error = ParseError::InvalidAuthLength;
            result.message = "SHA-1 authentication section Length must be 28";
            return result;
        }
        if (result.packet.length != kSha1PacketSize) {
            result.error = ParseError::AuthLengthMismatch;
            result.message = "A 28-byte SHA-1 authentication section requires BFD Length 52";
            return result;
        }
        if (size < kSha1PacketSize) {
            result.error = ParseError::TruncatedAuthDigest;
            result.message = "SHA-1 authentication digest is truncated";
            return result;
        }
        if (options.reject_nonzero_auth_reserved && reserved != 0) {
            result.error = ParseError::NonzeroAuthReserved;
            result.message = "Authentication reserved byte must be zero";
            return result;
        }

        AuthSection auth;
        auth.type = static_cast<AuthType>(auth_type_byte);
        auth.section_length = auth_length;
        auth.key_id = key_id;
        auth.reserved = reserved;
        auth.sequence = readBigEndian32(header + kSha1SequenceOffset);
        std::copy(header + kSha1DigestOffset, header + kSha1PacketSize, auth.digest.begin());
        result.packet.authentication = auth;
        result.packet.has_authentication = true;
    } else if (result.packet.length != kBasicHeaderSize &&
               options.require_exact_wire_length) {
        result.error = ParseError::UnexpectedTrailingData;
        result.message = "A bit is clear but BFD Length includes an authentication/trailing section";
        return result;
    }

    if (result.packet.bytes.size() > result.packet.length) {
        result.packet.bytes.resize(result.packet.length);
    }
    result.ok = true;
    return result;
}

ParseResult parsePacket(const std::vector<std::uint8_t>& packet, ParseOptions options) {
    return parsePacket(packet.data(), packet.size(), options);
}

SequenceWindow::SequenceWindow(bool meticulous, std::uint32_t initial_sequence, bool known)
    : known_(known), meticulous_(meticulous), receive_auth_sequence_(initial_sequence) {}

bool SequenceWindow::known() const noexcept {
    return known_;
}

bool SequenceWindow::meticulous() const noexcept {
    return meticulous_;
}

std::uint32_t SequenceWindow::base() const noexcept {
    return receive_auth_sequence_;
}

void SequenceWindow::setMeticulous(bool meticulous) noexcept {
    meticulous_ = meticulous;
}

void SequenceWindow::reset(std::uint32_t sequence) noexcept {
    known_ = true;
    receive_auth_sequence_ = sequence;
}

std::uint32_t SequenceWindow::circularDistance(std::uint32_t from, std::uint32_t to) noexcept {
    return static_cast<std::uint32_t>(to - from);
}

bool SequenceWindow::contains(std::uint32_t sequence, std::uint32_t base,
                             std::uint8_t detect_multiplier, bool meticulous) noexcept {
    const std::uint32_t window_span = static_cast<std::uint32_t>(detect_multiplier) * 3u;
    const std::uint32_t distance = circularDistance(base, sequence);
    if (meticulous) {
        return distance >= 1u && distance <= window_span;
    }
    return distance <= window_span;
}

bool SequenceWindow::contains(std::uint32_t sequence,
                              std::uint8_t detect_multiplier) const noexcept {
    return contains(sequence, receive_auth_sequence_, detect_multiplier, meticulous_);
}

bool SequenceWindow::observe(std::uint32_t sequence,
                             std::uint8_t detect_multiplier) noexcept {
    if (!known_) {
        known_ = true;
        receive_auth_sequence_ = sequence;
        return true;
    }
    if (!contains(sequence, detect_multiplier)) {
        return false;
    }
    receive_auth_sequence_ = sequence;
    return true;
}

bool KeyRegistry::install(std::uint8_t key_id, std::vector<std::uint8_t> key) {
    keys_[key_id] = std::move(key);
    return true;
}

bool KeyRegistry::install(std::uint8_t key_id, const std::uint8_t* key, std::size_t length) {
    if (key == nullptr && length != 0) return false;
    std::vector<std::uint8_t> material(key, key + length);
    keys_[key_id] = std::move(material);
    return true;
}

bool KeyRegistry::remove(std::uint8_t key_id) {
    return keys_.erase(key_id) != 0;
}

bool KeyRegistry::contains(std::uint8_t key_id) const {
    return keys_.find(key_id) != keys_.end();
}

bool KeyRegistry::find(std::uint8_t key_id, std::vector<std::uint8_t>& key) const {
    const auto it = keys_.find(key_id);
    if (it == keys_.end()) return false;
    key = it->second;
    return true;
}

std::vector<std::uint8_t> KeyRegistry::keyIds() const {
    std::vector<std::uint8_t> ids;
    ids.reserve(keys_.size());
    for (const auto& entry : keys_) ids.push_back(entry.first);
    return ids;
}

std::size_t KeyRegistry::size() const {
    return keys_.size();
}

void KeyRegistry::clear() {
    keys_.clear();
}

std::vector<std::uint8_t> makeDigestInput(const BfdPacket& packet,
                                         const std::vector<std::uint8_t>& key) {
    if (packet.length != kSha1PacketSize || packet.bytes.size() < kSha1PacketSize) {
        throw std::invalid_argument("RFC 5880 SHA-1 authentication requires a 52-byte packet");
    }
    if (key.size() > kSha1KeySlotSize) {
        throw std::invalid_argument("RFC 5880 SHA-1 key must fit the 20-byte digest slot");
    }

    std::vector<std::uint8_t> input(kSha1PacketSize);
    std::copy(packet.bytes.begin(), packet.bytes.begin() + kSha1PacketSize, input.begin());

    std::array<std::uint8_t, kSha1DigestSize> key_slot{};
    std::copy(key.begin(), key.end(), key_slot.begin());
    std::copy(key_slot.begin(), key_slot.end(), input.begin() + kSha1DigestOffset);
    return input;
}

bool constantTimeEqual(const std::array<std::uint8_t, kSha1DigestSize>& left,
                      const std::array<std::uint8_t, kSha1DigestSize>& right) noexcept {
    std::uint8_t difference = 0;
    for (std::size_t i = 0; i < kSha1DigestSize; ++i) {
        difference = static_cast<std::uint8_t>(difference | (left[i] ^ right[i]));
    }
    return difference == 0;
}

std::vector<std::uint8_t> buildSha1Packet(const PacketFields& fields,
                                         const AuthCredentials& auth,
                                         const DigestCalculator& digest) {
    if (!digest) throw std::invalid_argument("A SHA-1 digest callback is required");
    if (auth.key.size() > kSha1KeySlotSize) {
        throw std::invalid_argument("RFC 5880 SHA-1 key must be at most 20 bytes");
    }

    std::vector<std::uint8_t> packet(kSha1PacketSize, 0);
    packet[0] = static_cast<std::uint8_t>(
        (kProtocolVersion << 4) | (fields.diagnostic & 0x0Fu));

    Flags flags;
    flags.state = fields.state;
    flags.poll = fields.poll;
    flags.final_bit = fields.final_bit;
    flags.control_plane_independent = fields.control_plane_independent;
    flags.authentication_present = true;
    flags.demand = fields.demand;
    flags.multipoint_m = fields.multipoint_m;
    packet[1] = flags.encode();
    packet[2] = fields.detect_mult;
    packet[3] = static_cast<std::uint8_t>(kSha1PacketSize);

    writeBigEndian32(packet.data() + 4, fields.my_discriminator);
    writeBigEndian32(packet.data() + 8, fields.your_discriminator);
    writeBigEndian32(packet.data() + 12, fields.desired_min_tx_interval);
    writeBigEndian32(packet.data() + 16, fields.required_min_rx_interval);
    writeBigEndian32(packet.data() + 20, fields.required_min_echo_rx_interval);

    packet[kSha1AuthOffset] = static_cast<std::uint8_t>(auth.type);
    packet[kSha1AuthOffset + 1] = static_cast<std::uint8_t>(kSha1AuthSectionSize);
    packet[kSha1AuthOffset + 2] = auth.key_id;
    packet[kSha1AuthOffset + 3] = 0;
    writeBigEndian32(packet.data() + kSha1SequenceOffset, auth.sequence);

    std::array<std::uint8_t, kSha1DigestSize> key_slot{};
    std::copy(auth.key.begin(), auth.key.end(), key_slot.begin());
    std::copy(key_slot.begin(), key_slot.end(), packet.begin() + kSha1DigestOffset);

    const auto calculated = digest(packet.data(), packet.size());
    std::copy(calculated.begin(), calculated.end(), packet.begin() + kSha1DigestOffset);
    return packet;
}

BfdSessionGuard::BfdSessionGuard(GuardConfig config) : config_(std::move(config)) {}

bool BfdSessionGuard::addKey(std::uint8_t key_id, std::vector<std::uint8_t> key) {
    if (key.size() > kSha1KeySlotSize) return false;
    keys_.install(key_id, std::move(key));
    return true;
}

bool BfdSessionGuard::addKey(std::uint8_t key_id, const std::uint8_t* key,
                            std::size_t length) {
    if (length > kSha1KeySlotSize) return false;
    return keys_.install(key_id, key, length);
}

bool BfdSessionGuard::removeKey(std::uint8_t key_id) {
    return keys_.remove(key_id);
}

bool BfdSessionGuard::hasKey(std::uint8_t key_id) const {
    return keys_.contains(key_id);
}

std::vector<std::uint8_t> BfdSessionGuard::keyIds() const {
    return keys_.keyIds();
}

const KeyRegistry& BfdSessionGuard::keys() const {
    return keys_;
}

void BfdSessionGuard::resetSequenceWindow() {
    sequence_known_ = false;
    receive_auth_sequence_ = 0;
    observed_auth_type_ = AuthType::None;
}

void BfdSessionGuard::noteOutgoingPoll() {
    outgoing_poll_outstanding_ = true;
}

void BfdSessionGuard::noteOutgoingFinal() {
    incoming_poll_pending_final_ = false;
}

bool BfdSessionGuard::outgoingPollOutstanding() const noexcept {
    return outgoing_poll_outstanding_;
}

SessionSnapshot BfdSessionGuard::snapshot() const {
    SessionSnapshot snapshot;
    snapshot.authentication_established = authentication_established_;
    snapshot.auth_type = observed_auth_type_;
    snapshot.latest_key_id = latest_key_id_;
    snapshot.sequence_known = sequence_known_;
    snapshot.receive_auth_sequence = receive_auth_sequence_;
    snapshot.peer_discriminator = peer_discriminator_;
    snapshot.remote_state = remote_state_;
    snapshot.accepted_packets = accepted_count_;
    snapshot.rejected_packets = rejected_count_;
    snapshot.outgoing_poll_outstanding = outgoing_poll_outstanding_;
    return snapshot;
}

GuardResult BfdSessionGuard::reject(const BfdPacket& packet, RejectReason reason,
                                    const std::string& detail) const {
    ++rejected_count_;
    GuardResult result;
    result.accepted = false;
    result.reason = reason;
    result.detail = detail;
    result.packet = packet;
    result.snapshot = snapshot();
    return result;
}

GuardResult BfdSessionGuard::rejectParse(const ParseResult& result) const {
    RejectReason reason = RejectReason::MalformedPacket;
    switch (result.error) {
        case ParseError::BadVersion:
            reason = RejectReason::InvalidVersion;
            break;
        case ParseError::TruncatedHeader:
        case ParseError::TruncatedAuthHeader:
        case ParseError::TruncatedAuthDigest:
            reason = RejectReason::TruncatedPacket;
            break;
        case ParseError::LengthBelowHeader:
        case ParseError::LengthExceedsInput:
        case ParseError::ExactLengthMismatch:
        case ParseError::UnexpectedTrailingData:
            reason = RejectReason::InvalidLength;
            break;
        case ParseError::UnsupportedAuthType:
            reason = RejectReason::UnsupportedAuthType;
            break;
        case ParseError::InvalidAuthLength:
        case ParseError::AuthLengthMismatch:
            reason = RejectReason::InvalidAuthLength;
            break;
        case ParseError::NonzeroAuthReserved:
            reason = RejectReason::PolicyRejected;
            break;
        case ParseError::EmptyInput:
        case ParseError::None:
            break;
    }

    GuardResult guard_result = reject(result.packet, reason, result.message);
    guard_result.parse_error = result.error;
    return guard_result;
}

RejectReason BfdSessionGuard::validateProtocolPolicy(const BfdPacket& packet,
                                                   std::string& detail) const {
    const TimerPolicy& policy = config_.timers;

    if (policy.reject_poll_final_conflict && packet.flags.poll && packet.flags.final_bit) {
        detail = "A BFD Control packet MUST NOT set both Poll and Final";
        return RejectReason::PollFinalConflict;
    }
    if (policy.enforce_nonzero_desired_tx && packet.desired_min_tx_interval == 0) {
        detail = "Desired Min TX Interval value zero is reserved";
        return RejectReason::InvalidTimer;
    }
    if (packet.desired_min_tx_interval < policy.min_desired_tx_interval_us ||
        packet.desired_min_tx_interval > policy.max_desired_tx_interval_us) {
        detail = "Desired Min TX Interval is outside the configured timer policy";
        return RejectReason::InvalidTimer;
    }
    if (packet.required_min_rx_interval < policy.min_required_rx_interval_us ||
        packet.required_min_rx_interval > policy.max_required_rx_interval_us) {
        detail = "Required Min RX Interval is outside the configured timer policy";
        return RejectReason::InvalidTimer;
    }
    if (packet.required_min_echo_rx_interval < policy.min_echo_rx_interval_us ||
        packet.required_min_echo_rx_interval > policy.max_echo_rx_interval_us) {
        detail = "Required Min Echo RX Interval is outside the configured timer policy";
        return RejectReason::InvalidTimer;
    }
    return RejectReason::None;
}

bool BfdSessionGuard::authenticate(const BfdPacket& packet,
                                 const std::vector<std::uint8_t>& key,
                                 std::string& detail,
                                 RejectReason& reason) const {
    std::vector<std::uint8_t> digest_input;
    try {
        digest_input = makeDigestInput(packet, key);
    } catch (const std::exception& error) {
        reason = RejectReason::KeyTooLong;
        detail = error.what();
        return false;
    }

    std::array<std::uint8_t, kSha1DigestSize> calculated{};
    try {
        calculated = config_.digest(digest_input.data(), digest_input.size());
    } catch (const std::exception& error) {
        reason = RejectReason::DigestCallbackError;
        detail = error.what();
        return false;
    }

    if (!constantTimeEqual(calculated, packet.authentication.digest)) {
        reason = RejectReason::DigestMismatch;
        detail = "RFC 5880 SHA-1 digest verification failed";
        return false;
    }
    return true;
}

GuardResult BfdSessionGuard::handle(const std::vector<std::uint8_t>& packet) {
    return handle(packet.data(), packet.size());
}

GuardResult BfdSessionGuard::handle(const std::uint8_t* data, std::size_t length) {
    const ParseResult parsed = parsePacket(data, length);
    if (!parsed.ok) {
        if (data != nullptr && length >= kBasicHeaderSize &&
            (data[1] & kFlagAuthenticationPresent) == 0) {
            GuardResult result = reject(parsed.packet, RejectReason::AuthBitCleared,
                                        "Authenticated BFD session rejected an A-cleared packet");
            result.parse_error = parsed.error;
            return result;
        }
        return rejectParse(parsed);
    }

    const BfdPacket& packet = parsed.packet;
    std::string detail;
    const RejectReason policy_reason = validateProtocolPolicy(packet, detail);
    if (policy_reason != RejectReason::None) {
        return reject(packet, policy_reason, detail);
    }

    if (!packet.flags.authentication_present || !packet.has_authentication) {
        return reject(packet, RejectReason::AuthBitCleared,
                      "Authenticated BFD session requires the A bit and SHA-1 authentication section");
    }
    if (!config_.digest) {
        return reject(packet, RejectReason::NoDigestCallback,
                      "No RFC 5880 digest calculator callback was supplied");
    }

    std::vector<std::uint8_t> key;
    if (!keys_.find(packet.authentication.key_id, key)) {
        return reject(packet, RejectReason::UnknownKeyId,
                      "No configured key matches Auth Key ID " +
                          std::to_string(packet.authentication.key_id));
    }
    if (key.size() > kSha1KeySlotSize) {
        return reject(packet, RejectReason::KeyTooLong,
                      "Configured key exceeds the 20-byte RFC 5880 SHA-1 key slot");
    }

    RejectReason auth_reason = RejectReason::None;
    if (!authenticate(packet, key, detail, auth_reason)) {
        return reject(packet, auth_reason, detail);
    }

    if (config_.enforce_discriminators) {
        if (packet.my_discriminator == 0) {
            return reject(packet, RejectReason::ZeroMyDiscriminator,
                          "BFD My Discriminator must be nonzero");
        }
        if (config_.local_discriminator != 0 && packet.your_discriminator != 0 &&
            packet.your_discriminator != config_.local_discriminator) {
            return reject(packet, RejectReason::YourDiscriminatorMismatch,
                          "Your Discriminator does not identify this session");
        }
        if (packet.your_discriminator == 0 &&
            !(packet.flags.multipoint_m && config_.allow_multipoint_zero_your) &&
            config_.reject_zero_your_in_up &&
            (packet.flags.state == SessionState::Up ||
             remote_state_ == SessionState::Up)) {
            return reject(packet, RejectReason::UpZeroYourDiscriminator,
                          "Your Discriminator must not be zero while the BFD session is Up");
        }
        if (config_.lock_peer_discriminator && peer_discriminator_ != 0 &&
            packet.my_discriminator != peer_discriminator_) {
            return reject(packet, RejectReason::PeerDiscriminatorChanged,
                          "Peer My Discriminator changed during the session");
        }
    }

    const std::uint32_t sequence = packet.authentication.sequence;
    const bool meticulous =
        packet.authentication.type == AuthType::MeticulousKeyedSha1;
    const bool sequence_was_known = sequence_known_;
    const std::uint32_t previous_base = receive_auth_sequence_;

    if (!sequence_known_) {
        sequence_known_ = true;
        receive_auth_sequence_ = sequence;
    } else if (!SequenceWindow::contains(sequence, receive_auth_sequence_,
                                         packet.detect_mult, meticulous)) {
        char message[192];
        std::snprintf(message, sizeof(message),
                      "Sequence %u is outside the RFC 5880 circular window [base %u, span %u, meticulous=%d]",
                      sequence, receive_auth_sequence_,
                      static_cast<std::uint32_t>(packet.detect_mult) * 3u,
                      meticulous ? 1 : 0);
        return reject(packet, RejectReason::SequenceWindowOutside, message);
    } else {
        receive_auth_sequence_ = sequence;
    }

    GuardResult result;
    result.accepted = true;
    result.reason = RejectReason::None;
    result.detail = "Packet accepted";
    result.packet = packet;
    result.key_id = packet.authentication.key_id;
    result.sequence = sequence;
    result.sequence_updated = !sequence_was_known || sequence != previous_base;
    result.should_reply_final = packet.flags.poll && !packet.flags.final_bit;
    result.previous_remote_state = remote_state_;
    result.session_state_changed = remote_state_ != packet.flags.state;

    remote_state_ = packet.flags.state;
    observed_auth_type_ = packet.authentication.type;
    latest_key_id_ = packet.authentication.key_id;
    authentication_established_ = true;
    if (peer_discriminator_ == 0) peer_discriminator_ = packet.my_discriminator;

    if (packet.flags.poll && !packet.flags.final_bit) {
        incoming_poll_pending_final_ = true;
    }
    if (packet.flags.final_bit) {
        outgoing_poll_outstanding_ = false;
    }

    ++accepted_count_;
    result.remote_state = remote_state_;
    result.snapshot = snapshot();
    return result;
}

} // namespace bfd_guard
