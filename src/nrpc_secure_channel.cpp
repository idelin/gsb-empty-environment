#include "nrpc/secure_channel.hpp"

#include <algorithm>
#include <cstring>
#include <utility>

namespace nrpc {

const char* status_message(Status status) {
    switch (status) {
        case Status::Ok:
            return "ok";
        case Status::InvalidArgument:
            return "invalid argument";
        case Status::WeakChallenge:
            return "challenge is zero or has insufficient entropy";
        case Status::UnsupportedNegotiation:
            return "required AES-SHA2, strong-key, or Secure RPC flag is absent";
        case Status::CryptoCallbackMissing:
            return "required cryptographic callback is not installed";
        case Status::CryptoCallbackFailed:
            return "cryptographic callback reported failure";
        case Status::CredentialMismatch:
            return "Netlogon credential comparison failed";
        case Status::TimestampOutsideWindow:
            return "authenticator timestamp is outside the accepted clock window";
        case Status::TimestampReplayed:
            return "authenticator timestamp is not strictly newer than the accepted value";
        case Status::ChannelNotFound:
            return "secure channel was not established for the supplied key";
        case Status::InternalError:
            return "internal verification error";
    }
    return "unknown status";
}

std::uint16_t read_le16(const std::uint8_t* data) {
    return static_cast<std::uint16_t>(data[0]) |
           static_cast<std::uint16_t>(static_cast<std::uint16_t>(data[1]) << 8);
}

std::uint32_t read_le32(const std::uint8_t* data) {
    return static_cast<std::uint32_t>(data[0]) |
           (static_cast<std::uint32_t>(data[1]) << 8) |
           (static_cast<std::uint32_t>(data[2]) << 16) |
           (static_cast<std::uint32_t>(data[3]) << 24);
}

std::uint64_t read_le64(const std::uint8_t* data) {
    std::uint64_t value = 0;
    for (std::size_t index = 0; index < 8; ++index) {
        value |= static_cast<std::uint64_t>(data[index]) << (8 * index);
    }
    return value;
}

void write_le16(std::uint8_t* data, std::uint16_t value) {
    data[0] = static_cast<std::uint8_t>(value & 0xFFu);
    data[1] = static_cast<std::uint8_t>((value >> 8) & 0xFFu);
}

void write_le32(std::uint8_t* data, std::uint32_t value) {
    data[0] = static_cast<std::uint8_t>(value & 0xFFu);
    data[1] = static_cast<std::uint8_t>((value >> 8) & 0xFFu);
    data[2] = static_cast<std::uint8_t>((value >> 16) & 0xFFu);
    data[3] = static_cast<std::uint8_t>((value >> 24) & 0xFFu);
}

void write_le64(std::uint8_t* data, std::uint64_t value) {
    for (std::size_t index = 0; index < 8; ++index) {
        data[index] = static_cast<std::uint8_t>((value >> (8 * index)) & 0xFFu);
    }
}

Challenge decode_challenge(const std::uint8_t data[kChallengeSize]) {
    Challenge challenge{};
    std::copy(data, data + kChallengeSize, challenge.begin());
    return challenge;
}

void encode_challenge(const Challenge& challenge, std::uint8_t data[kChallengeSize]) {
    std::copy(challenge.begin(), challenge.end(), data);
}

std::uint32_t decode_negotiate_flags(const std::uint8_t data[kTimestampSize]) {
    return read_le32(data);
}

void encode_negotiate_flags(std::uint32_t flags, std::uint8_t data[kTimestampSize]) {
    write_le32(data, flags);
}

Authenticator decode_authenticator(const AuthenticatorWire& wire) {
    Authenticator authenticator;
    std::copy(wire.begin(), wire.begin() + kCredentialSize, authenticator.credential.begin());
    authenticator.timestamp = read_le32(wire.data() + kCredentialSize);
    return authenticator;
}

AuthenticatorWire encode_authenticator(const Authenticator& authenticator) {
    AuthenticatorWire wire{};
    std::copy(authenticator.credential.begin(), authenticator.credential.end(), wire.begin());
    write_le32(wire.data() + kCredentialSize, authenticator.timestamp);
    return wire;
}

Credential add_timestamp_to_credential(const Credential& credential,
                                       std::uint32_t timestamp) noexcept {
    const std::uint64_t seed = read_le64(credential.data()) +
                               static_cast<std::uint64_t>(timestamp);
    Credential result{};
    write_le64(result.data(), seed);
    return result;
}

Status derive_aes_sha256_session_key(const CryptoCallbacks& crypto,
                                     const SessionKey& machine_nt_hash,
                                     const Challenge& client_challenge,
                                     const Challenge& server_challenge,
                                     SessionKey& session_key) {
    if (!crypto.hmac_sha256) {
        return Status::CryptoCallbackMissing;
    }

    std::array<std::uint8_t, kChallengeSize * 2> message{};
    std::copy(client_challenge.begin(), client_challenge.end(), message.begin());
    std::copy(server_challenge.begin(), server_challenge.end(), message.begin() + 8);

    std::array<std::uint8_t, 32> digest{};
    const bool callback_ok = crypto.hmac_sha256(
        machine_nt_hash.data(), machine_nt_hash.size(),
        message.data(), message.size(), digest.data());
    if (!callback_ok) {
        return Status::CryptoCallbackFailed;
    }

    std::copy(digest.begin(), digest.begin() + kSessionKeySize, session_key.begin());
    return Status::Ok;
}

Status compute_netlogon_credential(const CryptoCallbacks& crypto,
                                   const SessionKey& session_key,
                                   const Credential& input,
                                   Credential& output) {
    if (!crypto.aes128_cfb8_encrypt) {
        return Status::CryptoCallbackMissing;
    }

    const std::array<std::uint8_t, kSessionKeySize> zero_iv{};
    const bool callback_ok = crypto.aes128_cfb8_encrypt(
        session_key, zero_iv, input.data(), input.size(), output.data());
    return callback_ok ? Status::Ok : Status::CryptoCallbackFailed;
}

Status validate_challenge(const Challenge& challenge, const ChallengePolicy& policy) {
    if (policy.minimum_distinct_bytes > challenge.size() ||
        policy.minimum_first_five_distinct > 5) {
        return Status::InvalidArgument;
    }

    if (policy.reject_all_zero) {
        bool all_zero = true;
        for (std::uint8_t byte : challenge) {
            if (byte != 0) {
                all_zero = false;
                break;
            }
        }
        if (all_zero) {
            return Status::WeakChallenge;
        }
    }

    std::array<std::size_t, 256> byte_counts{};
    std::size_t distinct_bytes = 0;
    for (std::uint8_t byte : challenge) {
        if (byte_counts[byte] == 0) {
            ++distinct_bytes;
        }
        ++byte_counts[byte];
    }
    if (distinct_bytes < policy.minimum_distinct_bytes) {
        return Status::WeakChallenge;
    }

    std::array<bool, 256> seen_in_first_five{};
    std::size_t distinct_first_five = 0;
    for (std::size_t index = 0; index < 5; ++index) {
        const std::uint8_t byte = challenge[index];
        if (!seen_in_first_five[byte]) {
            seen_in_first_five[byte] = true;
            ++distinct_first_five;
        }
    }
    if (distinct_first_five < policy.minimum_first_five_distinct) {
        return Status::WeakChallenge;
    }

    return Status::Ok;
}

Status validate_negotiate_flags(std::uint32_t flags, const NegotiationPolicy& policy) {
    if ((flags & policy.required_flags) != policy.required_flags) {
        return Status::UnsupportedNegotiation;
    }
    if (policy.reject_weak_algorithm_fallback &&
        (flags & negotiate_flags::kAesSha2) == 0) {
        return Status::UnsupportedNegotiation;
    }
    return Status::Ok;
}

SecureChannelAuthority::SecureChannelAuthority(CryptoCallbacks crypto,
                                               SecurityPolicy policy)
    : crypto_(std::move(crypto)), policy_(std::move(policy)) {}

HandshakeOutcome SecureChannelAuthority::complete_handshake(
    const HandshakeRequest& request) {
    HandshakeOutcome outcome;

    if (request.channel.computer_name.empty()) {
        outcome.status = Status::InvalidArgument;
        return outcome;
    }

    outcome.status = validate_challenge(request.client_challenge, policy_.challenge);
    if (outcome.status != Status::Ok) {
        return outcome;
    }
    outcome.status = validate_challenge(request.server_challenge, policy_.challenge);
    if (outcome.status != Status::Ok) {
        return outcome;
    }

    outcome.status = validate_negotiate_flags(request.negotiate_flags, policy_.negotiation);
    if (outcome.status != Status::Ok) {
        return outcome;
    }

    outcome.status = derive_aes_sha256_session_key(
        crypto_, request.machine_nt_hash, request.client_challenge,
        request.server_challenge, outcome.session_key);
    if (outcome.status != Status::Ok) {
        return outcome;
    }

    Credential expected_client_credential{};
    outcome.status = compute_netlogon_credential(
        crypto_, outcome.session_key, request.client_challenge,
        expected_client_credential);
    if (outcome.status != Status::Ok) {
        return outcome;
    }

    if (!constant_time_equal(expected_client_credential, request.client_credential)) {
        outcome.status = Status::CredentialMismatch;
        return outcome;
    }

    Credential server_credential{};
    outcome.status = compute_netlogon_credential(
        crypto_, outcome.session_key, request.server_challenge, server_credential);
    if (outcome.status != Status::Ok) {
        return outcome;
    }

    auto state = std::make_shared<ChannelState>();
    state->session_key = outcome.session_key;
    state->client_stored_credential = request.client_credential;
    state->server_stored_credential = server_credential;

    {
        std::lock_guard<std::mutex> registry_lock(registry_mutex_);
        channels_[request.channel] = state;
    }

    outcome.status = Status::Ok;
    outcome.server_credential = server_credential;
    outcome.negotiated_flags = request.negotiate_flags;
    return outcome;
}

namespace {

bool within_clock_window(std::uint32_t timestamp,
                         std::uint32_t now_seconds,
                         std::uint32_t skew_seconds) {
    const std::uint32_t forward_distance = timestamp - now_seconds;
    const std::uint32_t backward_distance = now_seconds - timestamp;
    return std::min(forward_distance, backward_distance) <= skew_seconds;
}

bool is_forward_timestamp(std::uint32_t timestamp,
                         std::uint32_t previous_timestamp,
                         bool allow_wraparound) {
    const std::uint32_t modular_advance = timestamp - previous_timestamp;
    if (modular_advance == 0) {
        return false;
    }
    if (!allow_wraparound) {
        return timestamp > previous_timestamp;
    }
    return modular_advance <= 0x7FFFFFFFu;
}

}  // namespace

AuthenticatorOutcome SecureChannelAuthority::verify_authenticator(
    const ChannelKey& key,
    const Authenticator& authenticator,
    std::uint32_t now_seconds) {
    AuthenticatorOutcome outcome;

    std::shared_ptr<ChannelState> state;
    {
        std::lock_guard<std::mutex> registry_lock(registry_mutex_);
        const auto found = channels_.find(key);
        if (found == channels_.end()) {
            outcome.status = Status::ChannelNotFound;
            return outcome;
        }
        state = found->second;
    }

    std::lock_guard<std::mutex> channel_lock(state->mutex);

    if (!within_clock_window(authenticator.timestamp, now_seconds,
                             policy_.timestamp.clock_skew_seconds)) {
        outcome.status = Status::TimestampOutsideWindow;
        return outcome;
    }

    if (policy_.timestamp.enforce_strict_monotonic && state->has_timestamp) {
        const bool monotonic = is_forward_timestamp(
            authenticator.timestamp, state->last_timestamp,
            policy_.timestamp.accept_wraparound_advance);
        if (!monotonic) {
            outcome.status = Status::TimestampReplayed;
            return outcome;
        }
    }

    const Credential client_seed =
        add_timestamp_to_credential(state->client_stored_credential,
                                    authenticator.timestamp);
    Credential expected_credential{};
    outcome.status = compute_netlogon_credential(
        crypto_, state->session_key, client_seed, expected_credential);
    if (outcome.status != Status::Ok) {
        return outcome;
    }

    if (!constant_time_equal(expected_credential, authenticator.credential)) {
        outcome.status = Status::CredentialMismatch;
        return outcome;
    }

    const Credential server_seed =
        add_timestamp_to_credential(state->server_stored_credential,
                                    authenticator.timestamp);
    Credential return_credential{};
    outcome.status = compute_netlogon_credential(
        crypto_, state->session_key, server_seed, return_credential);
    if (outcome.status != Status::Ok) {
        return outcome;
    }

    state->client_stored_credential = authenticator.credential;
    state->last_timestamp = authenticator.timestamp;
    state->has_timestamp = true;
    state->accepted_authenticators += 1;

    outcome.status = Status::Ok;
    outcome.server_authenticator.credential = return_credential;
    outcome.server_authenticator.timestamp = authenticator.timestamp;
    outcome.accepted_sequence = state->accepted_authenticators;
    return outcome;
}

bool SecureChannelAuthority::contains_channel(const ChannelKey& key) const {
    std::lock_guard<std::mutex> registry_lock(registry_mutex_);
    return channels_.find(key) != channels_.end();
}

bool SecureChannelAuthority::channel_snapshot(const ChannelKey& key,
                                              ChannelSnapshot& snapshot) const {
    std::shared_ptr<ChannelState> state;
    {
        std::lock_guard<std::mutex> registry_lock(registry_mutex_);
        const auto found = channels_.find(key);
        if (found == channels_.end()) {
            return false;
        }
        state = found->second;
    }

    std::lock_guard<std::mutex> channel_lock(state->mutex);
    snapshot.key = key;
    snapshot.session_key = state->session_key;
    snapshot.client_stored_credential = state->client_stored_credential;
    snapshot.server_stored_credential = state->server_stored_credential;
    snapshot.last_timestamp = state->last_timestamp;
    snapshot.has_timestamp = state->has_timestamp;
    snapshot.accepted_authenticators = state->accepted_authenticators;
    return true;
}

std::size_t SecureChannelAuthority::channel_count() const {
    std::lock_guard<std::mutex> registry_lock(registry_mutex_);
    return channels_.size();
}

bool SecureChannelAuthority::erase_channel(const ChannelKey& key) {
    std::lock_guard<std::mutex> registry_lock(registry_mutex_);
    return channels_.erase(key) != 0;
}

}  // namespace nrpc
