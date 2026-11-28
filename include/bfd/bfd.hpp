#ifndef BFD_RFC5880_HPP
#define BFD_RFC5880_HPP

/*
 * Zero-dependency C++17 implementation of the BFD control protocol
 * (RFC 5880).
 *
 * The packet codec implements the fixed 24-byte BFD Control header and the
 * optional authentication section.  Cryptographic authentication is outside
 * the scope of this file; authentication fields are validated structurally
 * and are carried verbatim.
 *
 * The session engine is event driven.  All times are integer microseconds
 * supplied by the caller, which makes it usable with a virtual clock in an
 * embedded forwarding plane as well as with a monotonic system clock.
 */

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <limits>
#include <memory>
#include <optional>
#include <stdexcept>
#include <string>
#include <unordered_map>
#include <utility>
#include <vector>

namespace bfd {

inline constexpr std::size_t kControlPacketSize = 24U;
inline constexpr std::uint32_t kOneSecond = 1'000'000U;

using TimePoint = std::int64_t;
using Microseconds = std::int64_t;

inline constexpr TimePoint kNever = std::numeric_limits<TimePoint>::max();

enum class State : std::uint8_t {
    AdminDown = 0,
    Down = 1,
    Init = 2,
    Up = 3
};

enum class Diagnostic : std::uint8_t {
    None = 0,
    ControlDetectionTimeExpired = 1,
    EchoFunctionFailed = 2,
    NeighborSignaledSessionDown = 3,
    ForwardingPlaneReset = 4,
    PathDown = 5,
    ConcatenatedPathDown = 6,
    AdministrativelyDown = 7,
    ReverseConcatenatedPathDown = 8
};

enum class AuthType : std::uint8_t {
    None = 0,
    SimplePassword = 1,
    KeyedMD5 = 2,
    MeticulousKeyedMD5 = 3,
    KeyedSHA1 = 4,
    MeticulousKeyedSHA1 = 5
};

using SessionState = State;
using DiagnosticCode = Diagnostic;
using AuthenticationType = AuthType;

enum class CodecError : std::uint8_t {
    None = 0,
    TruncatedPacket,
    TrailingBytes,
    InvalidLength,
    UnsupportedVersion,
    AuthenticationFlagMismatch,
    InvalidAuthenticationLength,
    UnsupportedAuthenticationType,
    InvalidAuthenticationDataLength,
    InvalidReservedField
};

using DecodeError = CodecError;

inline const char* to_string(State state) noexcept {
    switch (state) {
    case State::AdminDown:
        return "AdminDown";
    case State::Down:
        return "Down";
    case State::Init:
        return "Init";
    case State::Up:
        return "Up";
    }
    return "Unknown";
}

inline const char* to_string(Diagnostic diagnostic) noexcept {
    switch (diagnostic) {
    case Diagnostic::None:
        return "None";
    case Diagnostic::ControlDetectionTimeExpired:
        return "Control Detection Time Expired";
    case Diagnostic::EchoFunctionFailed:
        return "Echo Function Failed";
    case Diagnostic::NeighborSignaledSessionDown:
        return "Neighbor Signaled Session Down";
    case Diagnostic::ForwardingPlaneReset:
        return "Forwarding Plane Reset";
    case Diagnostic::PathDown:
        return "Path Down";
    case Diagnostic::ConcatenatedPathDown:
        return "Concatenated Path Down";
    case Diagnostic::AdministrativelyDown:
        return "Administratively Down";
    case Diagnostic::ReverseConcatenatedPathDown:
        return "Reverse Concatenated Path Down";
    }
    return "Unknown";
}

inline const char* to_string(AuthType auth_type) noexcept {
    switch (auth_type) {
    case AuthType::None:
        return "None";
    case AuthType::SimplePassword:
        return "Simple Password";
    case AuthType::KeyedMD5:
        return "Keyed MD5";
    case AuthType::MeticulousKeyedMD5:
        return "Meticulous Keyed MD5";
    case AuthType::KeyedSHA1:
        return "Keyed SHA-1";
    case AuthType::MeticulousKeyedSHA1:
        return "Meticulous Keyed SHA-1";
    }
    return "Unknown";
}

inline const char* to_string(CodecError error) noexcept {
    switch (error) {
    case CodecError::None:
        return "None";
    case CodecError::TruncatedPacket:
        return "Truncated packet";
    case CodecError::TrailingBytes:
        return "Trailing bytes";
    case CodecError::InvalidLength:
        return "Invalid packet length field";
    case CodecError::UnsupportedVersion:
        return "Unsupported version";
    case CodecError::AuthenticationFlagMismatch:
        return "Authentication flag/type mismatch";
    case CodecError::InvalidAuthenticationLength:
        return "Invalid authentication length";
    case CodecError::UnsupportedAuthenticationType:
        return "Unsupported authentication type";
    case CodecError::InvalidAuthenticationDataLength:
        return "Invalid authentication data length";
    case CodecError::InvalidReservedField:
        return "Invalid reserved field";
    }
    return "Unknown";
}

class CodecException : public std::runtime_error {
public:
    explicit CodecException(CodecError error)
        : std::runtime_error(to_string(error)), error_(error) {}

    CodecError error() const noexcept { return error_; }

private:
    CodecError error_;
};

struct Packet;
inline std::vector<std::uint8_t> encode(const Packet& packet);

struct Packet {
    std::uint8_t version = 1U;

    Diagnostic diagnostic = Diagnostic::None;
    State state = State::Down;

    bool poll = false;
    bool final = false;
    bool control_plane_independent = false;
    bool authentication_present = false;
    bool demand = false;
    bool multipoint = false;

    std::uint8_t detect_mult = 3U;
    std::uint8_t length = 24U;
    std::uint32_t my_discriminator = 0U;
    std::uint32_t your_discriminator = 0U;
    std::uint32_t desired_min_tx_interval = 1'000'000U;
    std::uint32_t required_min_rx_interval = 1'000'000U;
    std::uint32_t required_min_echo_rx_interval = 0U;

    AuthType auth_type = AuthType::None;
    std::uint8_t auth_key_id = 0U;
    std::uint32_t auth_sequence_number = 0U;
    std::vector<std::uint8_t> auth_data;

    bool has_authentication() const noexcept {
        return authentication_present || auth_type != AuthType::None;
    }

    std::vector<std::uint8_t> encode() const { return bfd::encode(*this); }
};

namespace detail {

inline std::uint32_t read_be32(const std::uint8_t* data) noexcept {
    return (static_cast<std::uint32_t>(data[0]) << 24U) |
           (static_cast<std::uint32_t>(data[1]) << 16U) |
           (static_cast<std::uint32_t>(data[2]) << 8U) |
           static_cast<std::uint32_t>(data[3]);
}

inline void write_be32(std::uint8_t* data, std::uint32_t value) noexcept {
    data[0] = static_cast<std::uint8_t>((value >> 24U) & 0xFFU);
    data[1] = static_cast<std::uint8_t>((value >> 16U) & 0xFFU);
    data[2] = static_cast<std::uint8_t>((value >> 8U) & 0xFFU);
    data[3] = static_cast<std::uint8_t>(value & 0xFFU);
}

inline bool is_known_auth_type(AuthType auth_type) noexcept {
    switch (auth_type) {
    case AuthType::SimplePassword:
    case AuthType::KeyedMD5:
    case AuthType::MeticulousKeyedMD5:
    case AuthType::KeyedSHA1:
    case AuthType::MeticulousKeyedSHA1:
        return true;
    case AuthType::None:
        return false;
    }
    return false;
}

inline bool auth_has_sequence(AuthType auth_type) noexcept {
    switch (auth_type) {
    case AuthType::KeyedMD5:
    case AuthType::MeticulousKeyedMD5:
    case AuthType::KeyedSHA1:
    case AuthType::MeticulousKeyedSHA1:
        return true;
    case AuthType::None:
    case AuthType::SimplePassword:
        return false;
    }
    return false;
}

inline std::size_t auth_digest_length(AuthType auth_type) noexcept {
    switch (auth_type) {
    case AuthType::KeyedMD5:
    case AuthType::MeticulousKeyedMD5:
        return 16U;
    case AuthType::KeyedSHA1:
    case AuthType::MeticulousKeyedSHA1:
        return 20U;
    case AuthType::None:
    case AuthType::SimplePassword:
        return 0U;
    }
    return 0U;
}

inline std::size_t encoded_auth_length(const Packet& packet,
                                       CodecError& error) noexcept {
    error = CodecError::None;
    if (packet.auth_type == AuthType::None) {
        if (packet.authentication_present || !packet.auth_data.empty() ||
            packet.auth_sequence_number != 0U) {
            error = CodecError::AuthenticationFlagMismatch;
        }
        return 0U;
    }

    if (!is_known_auth_type(packet.auth_type)) {
        error = CodecError::UnsupportedAuthenticationType;
        return 0U;
    }

    if (packet.auth_type == AuthType::SimplePassword) {
        if (packet.auth_sequence_number != 0U) {
            error = CodecError::InvalidAuthenticationDataLength;
            return 0U;
        }
        if (packet.auth_data.size() < 1U || packet.auth_data.size() > 16U) {
            error = CodecError::InvalidAuthenticationDataLength;
            return 0U;
        }
        return 3U + packet.auth_data.size();
    }

    const std::size_t digest_length = auth_digest_length(packet.auth_type);
    if (packet.auth_data.size() != digest_length) {
        error = CodecError::InvalidAuthenticationDataLength;
        return 0U;
    }
    return 8U + digest_length;
}

} // namespace detail

inline bool encode(const Packet& packet, std::uint8_t* output,
                   std::size_t capacity, std::size_t* written,
                   CodecError* error = nullptr) noexcept {
    if (error != nullptr) {
        *error = CodecError::None;
    }
    if (written != nullptr) {
        *written = 0U;
    }

    CodecError auth_error = CodecError::None;
    const std::size_t auth_length = detail::encoded_auth_length(packet, auth_error);
    if (auth_error != CodecError::None) {
        if (error != nullptr) {
            *error = auth_error;
        }
        return false;
    }

    const std::size_t total_length = kControlPacketSize + auth_length;
    if (output == nullptr || capacity < total_length) {
        if (error != nullptr) {
            *error = CodecError::TruncatedPacket;
        }
        return false;
    }

    output[0] = static_cast<std::uint8_t>(
        ((packet.version & 0x07U) << 5U) |
        (static_cast<std::uint8_t>(packet.diagnostic) & 0x1FU));

    const bool auth_present = packet.auth_type != AuthType::None;
    std::uint8_t flags =
        static_cast<std::uint8_t>((static_cast<std::uint8_t>(packet.state) & 0x03U)
                                  << 6U);
    if (packet.poll) {
        flags = static_cast<std::uint8_t>(flags | 0x20U);
    }
    if (packet.final) {
        flags = static_cast<std::uint8_t>(flags | 0x10U);
    }
    if (packet.control_plane_independent) {
        flags = static_cast<std::uint8_t>(flags | 0x08U);
    }
    if (auth_present) {
        flags = static_cast<std::uint8_t>(flags | 0x04U);
    }
    if (packet.demand) {
        flags = static_cast<std::uint8_t>(flags | 0x02U);
    }
    if (packet.multipoint) {
        flags = static_cast<std::uint8_t>(flags | 0x01U);
    }

    output[1] = flags;
    output[2] = packet.detect_mult;
    output[3] = static_cast<std::uint8_t>(total_length & 0xFFU);
    detail::write_be32(output + 4U, packet.my_discriminator);
    detail::write_be32(output + 8U, packet.your_discriminator);
    detail::write_be32(output + 12U, packet.desired_min_tx_interval);
    detail::write_be32(output + 16U, packet.required_min_rx_interval);
    detail::write_be32(output + 20U, packet.required_min_echo_rx_interval);

    if (auth_present) {
        output[24] = static_cast<std::uint8_t>(packet.auth_type);
        output[25] = static_cast<std::uint8_t>(auth_length & 0xFFU);
        output[26] = packet.auth_key_id;
        if (packet.auth_type == AuthType::SimplePassword) {
            std::copy(packet.auth_data.begin(), packet.auth_data.end(),
                      output + 27U);
        } else {
            output[27] = 0U;
            std::size_t offset = 28U;
            if (detail::auth_has_sequence(packet.auth_type)) {
                detail::write_be32(output + offset,
                                   packet.auth_sequence_number);
                offset += 4U;
            }
            std::copy(packet.auth_data.begin(), packet.auth_data.end(),
                      output + offset);
        }
    }

    if (written != nullptr) {
        *written = total_length;
    }
    return true;
}

inline std::vector<std::uint8_t> encode(const Packet& packet) {
    CodecError auth_error = CodecError::None;
    const std::size_t auth_length =
        detail::encoded_auth_length(packet, auth_error);
    if (auth_error != CodecError::None) {
        throw CodecException(auth_error);
    }

    std::vector<std::uint8_t> output(kControlPacketSize + auth_length);
    std::size_t written = 0U;
    CodecError error = CodecError::None;
    if (!encode(packet, output.data(), output.size(), &written, &error)) {
        throw CodecException(error);
    }
    output.resize(written);
    return output;
}

inline std::optional<std::vector<std::uint8_t>>
try_encode(const Packet& packet) noexcept {
    try {
        return encode(packet);
    } catch (const CodecException&) {
        return std::nullopt;
    } catch (...) {
        return std::nullopt;
    }
}

inline bool decode(const std::uint8_t* data, std::size_t size, Packet& packet,
                   CodecError* error = nullptr) {
    if (error != nullptr) {
        *error = CodecError::None;
    }
    if (data == nullptr || size < kControlPacketSize) {
        if (error != nullptr) {
            *error = CodecError::TruncatedPacket;
        }
        return false;
    }

    const std::uint8_t version = static_cast<std::uint8_t>((data[0] >> 5U) & 0x07U);
    if (version != 1U) {
        if (error != nullptr) {
            *error = CodecError::UnsupportedVersion;
        }
        return false;
    }

    Packet parsed{};
    parsed.version = version;
    parsed.diagnostic =
        static_cast<Diagnostic>(static_cast<std::uint8_t>(data[0] & 0x1FU));

    const std::uint8_t flags = data[1];
    parsed.state =
        static_cast<State>(static_cast<std::uint8_t>((flags >> 6U) & 0x03U));
    parsed.poll = (flags & 0x20U) != 0U;
    parsed.final = (flags & 0x10U) != 0U;
    parsed.control_plane_independent = (flags & 0x08U) != 0U;
    parsed.authentication_present = (flags & 0x04U) != 0U;
    parsed.demand = (flags & 0x02U) != 0U;
    parsed.multipoint = (flags & 0x01U) != 0U;

    parsed.detect_mult = data[2];
    parsed.length = data[3];
    if (parsed.length != size) {
        if (error != nullptr) {
            *error = CodecError::InvalidLength;
        }
        return false;
    }
    parsed.my_discriminator = detail::read_be32(data + 4U);
    parsed.your_discriminator = detail::read_be32(data + 8U);
    parsed.desired_min_tx_interval = detail::read_be32(data + 12U);
    parsed.required_min_rx_interval = detail::read_be32(data + 16U);
    parsed.required_min_echo_rx_interval = detail::read_be32(data + 20U);

    if (!parsed.authentication_present) {
        if (size != kControlPacketSize) {
            if (error != nullptr) {
                *error = CodecError::TrailingBytes;
            }
            return false;
        }
        packet = std::move(parsed);
        return true;
    }

    if (size < kControlPacketSize + 4U) {
        if (error != nullptr) {
            *error = CodecError::InvalidAuthenticationLength;
        }
        return false;
    }

    const AuthType auth_type = static_cast<AuthType>(data[24]);
    const std::size_t auth_length = static_cast<std::size_t>(data[25]);
    if (auth_type == AuthType::None || auth_length < 4U) {
        if (error != nullptr) {
            *error = CodecError::InvalidAuthenticationLength;
        }
        return false;
    }
    if (size != kControlPacketSize + auth_length) {
        if (error != nullptr) {
            *error = CodecError::InvalidAuthenticationLength;
        }
        return false;
    }
    parsed.auth_type = auth_type;
    parsed.auth_key_id = data[26];

    if (auth_type == AuthType::SimplePassword) {
        if (auth_length < 4U || auth_length > 19U) {
            if (error != nullptr) {
                *error = CodecError::InvalidAuthenticationLength;
            }
            return false;
        }
        parsed.auth_data.assign(data + 27U, data + 24U + auth_length);
    } else if (detail::is_known_auth_type(auth_type)) {
        if (data[27] != 0U) {
            if (error != nullptr) {
                *error = CodecError::InvalidReservedField;
            }
            return false;
        }
        if (auth_length != 8U + detail::auth_digest_length(auth_type)) {
            if (error != nullptr) {
                *error = CodecError::InvalidAuthenticationLength;
            }
            return false;
        }
        parsed.auth_sequence_number = detail::read_be32(data + 28U);
        parsed.auth_data.assign(data + 32U, data + 24U + auth_length);
    } else {
        if (error != nullptr) {
            *error = CodecError::UnsupportedAuthenticationType;
        }
        return false;
    }

    packet = std::move(parsed);
    return true;
}

inline bool decode(const std::uint8_t* data, std::size_t size, Packet& packet,
                   std::optional<CodecError>& error) {
    CodecError code = CodecError::None;
    const bool result = decode(data, size, packet, &code);
    error = code;
    return result;
}

inline std::optional<Packet>
decode(const std::uint8_t* data, std::size_t size,
       CodecError* error = nullptr) {
    Packet packet{};
    if (!decode(data, size, packet, error)) {
        return std::nullopt;
    }
    return packet;
}

inline std::optional<Packet>
decode(const std::vector<std::uint8_t>& data,
       CodecError* error = nullptr) {
    return decode(data.data(), data.size(), error);
}

inline std::vector<std::uint8_t> encode_packet(const Packet& packet) {
    return encode(packet);
}

inline std::optional<Packet>
decode_packet(const std::uint8_t* data, std::size_t size,
              CodecError* error = nullptr) {
    return decode(data, size, error);
}

class DeterministicJitterSource {
public:
    explicit DeterministicJitterSource(std::uint64_t seed = 0x9E3779B97F4A7C15ULL)
        : state_(seed == 0U ? 0x9E3779B97F4A7C15ULL : seed) {}

    void reseed(std::uint64_t seed) noexcept {
        state_ = seed == 0U ? 0x9E3779B97F4A7C15ULL : seed;
    }

    std::uint64_t next_u64() noexcept {
        state_ += 0x9E3779B97F4A7C15ULL;
        std::uint64_t value = state_;
        value = (value ^ (value >> 30U)) * 0xBF58476D1CE4E5B9ULL;
        value = (value ^ (value >> 27U)) * 0x94D049BB133111EBULL;
        return value ^ (value >> 31U);
    }

    double next() noexcept {
        return static_cast<double>(next_u64() >> 11U) *
               (1.0 / 9007199254740992.0);
    }

    double operator()() noexcept { return next(); }

private:
    std::uint64_t state_;
};

using JitterFunction = std::function<double()>;

struct Endpoint {
    std::string address;
    std::uint16_t port = 0U;

    bool operator==(const Endpoint& other) const noexcept {
        return port == other.port && address == other.address;
    }

    bool operator!=(const Endpoint& other) const noexcept {
        return !(*this == other);
    }
};

struct SessionConfig {
    std::uint32_t local_discriminator = 0U;
    std::uint32_t remote_discriminator = 0U;

    std::uint32_t desired_min_tx_interval = 1'000'000U;
    std::uint32_t required_min_rx_interval = 1'000'000U;
    std::uint32_t required_min_echo_rx_interval = 0U;
    std::uint8_t detect_mult = 3U;

    bool demand = false;
    bool admin_down = false;
    bool control_plane_independent = true;

    /*
     * RFC 5880 section 6.8.3 requires a non-Up session to advertise a
     * Desired Min TX Interval of at least one second.  It can be disabled
     * for tightly controlled simulations.
     */
    bool slow_start = true;

    Endpoint local_endpoint;
    Endpoint remote_endpoint;

    AuthType auth_type = AuthType::None;
    std::uint8_t auth_key_id = 0U;
    std::uint32_t auth_sequence_number = 0U;
    std::vector<std::uint8_t> auth_data;

    JitterFunction jitter;
    std::uint64_t jitter_seed = 0U;
};

struct ReceiveResult {
    bool accepted = false;
    bool state_changed = false;
    bool diagnostic_changed = false;
    bool poll_completed = false;
    bool neighbor_admin_down = false;
    State previous_state = State::Down;
    Diagnostic previous_diagnostic = Diagnostic::None;
    std::vector<Packet> responses;

    explicit operator bool() const noexcept { return accepted; }
};

namespace detail {

inline TimePoint saturating_add(TimePoint base, std::uint64_t delta) noexcept {
    if (base < 0) {
        base = 0;
    }
    const std::uint64_t room = static_cast<std::uint64_t>(
        std::numeric_limits<TimePoint>::max() - base);
    if (delta > room) {
        return std::numeric_limits<TimePoint>::max();
    }
    return base + static_cast<TimePoint>(delta);
}

inline std::uint32_t clamp_interval(std::uint32_t interval) noexcept {
    return interval == 0U ? 1U : interval;
}

} // namespace detail

class Session {
public:
    explicit Session(SessionConfig config)
        : config_(std::move(config)),
          jitter_source_(config_.jitter_seed),
          local_discriminator_(config_.local_discriminator),
          remote_discriminator_(config_.remote_discriminator),
          desired_tx_configured_(detail::clamp_interval(
              config_.desired_min_tx_interval)),
          required_rx_configured_(detail::clamp_interval(
              config_.required_min_rx_interval)),
          detect_mult_(config_.detect_mult == 0U ? 1U : config_.detect_mult),
          demand_desired_(config_.demand),
          admin_down_(config_.admin_down) {
        state_ = admin_down_ ? State::AdminDown : State::Down;
        diagnostic_ = admin_down_ ? Diagnostic::AdministrativelyDown
                                  : Diagnostic::None;
        desired_tx_operational_ = effective_configured_desired_tx();
        required_rx_operational_ = required_rx_configured_;
        remote_desired_tx_ = 1U;
        remote_required_rx_ = 1U;
        remote_detect_mult_ = 1U;
    }

    void start(TimePoint now = 0) {
        started_ = true;
        last_now_ = now;
        remote_discriminator_ = config_.remote_discriminator;
        remote_state_ = State::Down;
        remote_demand_ = false;
        have_remote_packet_ = false;
        remote_desired_tx_ = 1U;
        remote_required_rx_ = 1U;
        remote_detect_mult_ = 1U;
        poll_active_ = false;
        poll_parameters_sent_ = false;
        demand_poll_deadline_ = kNever;
        final_pending_ = false;
        pending_desired_increase_ = false;
        pending_rx_decrease_ = false;
        if (admin_down_) {
            state_ = State::AdminDown;
            diagnostic_ = Diagnostic::AdministrativelyDown;
        } else {
            state_ = State::Down;
            diagnostic_ = Diagnostic::None;
        }
        desired_tx_operational_ = effective_configured_desired_tx();
        required_rx_operational_ = required_rx_configured_;
        detection_deadline_ = kNever;
        immediate_transmit_ = true;
        schedule_next_transmit(now);
    }

    bool started() const noexcept { return started_; }
    State state() const noexcept { return state_; }
    State remote_state() const noexcept { return remote_state_; }
    Diagnostic diagnostic() const noexcept { return diagnostic_; }

    std::uint32_t local_discriminator() const noexcept {
        return local_discriminator_;
    }

    std::uint32_t remote_discriminator() const noexcept {
        return remote_discriminator_;
    }

    std::uint8_t detect_multiplier() const noexcept { return detect_mult_; }

    std::uint32_t remote_desired_min_tx_interval() const noexcept {
        return remote_desired_tx_;
    }

    std::uint32_t remote_required_min_rx_interval() const noexcept {
        return remote_required_rx_;
    }

    std::uint8_t remote_detect_multiplier() const noexcept {
        return remote_detect_mult_;
    }

    std::uint32_t configured_desired_min_tx_interval() const noexcept {
        return config_.desired_min_tx_interval;
    }

    std::uint32_t configured_required_min_rx_interval() const noexcept {
        return config_.required_min_rx_interval;
    }

    std::uint32_t operational_desired_min_tx_interval() const noexcept {
        return desired_tx_operational_;
    }

    std::uint32_t operational_required_min_rx_interval() const noexcept {
        return required_rx_operational_;
    }

    std::uint32_t advertised_desired_min_tx_interval() const noexcept {
        return effective_configured_desired_tx();
    }

    std::uint32_t advertised_required_min_rx_interval() const noexcept {
        return required_rx_configured_;
    }

    bool poll_active() const noexcept { return poll_active_; }
    bool final_pending() const noexcept { return final_pending_; }
    bool pending_desired_tx_increase() const noexcept {
        return pending_desired_increase_;
    }
    bool pending_required_rx_decrease() const noexcept {
        return pending_rx_decrease_;
    }

    bool demand_desired() const noexcept { return demand_desired_; }
    bool remote_demand() const noexcept { return remote_demand_; }
    bool demand_active() const noexcept {
        return state_ == State::Up && remote_state_ == State::Up &&
               demand_desired_ && remote_demand_;
    }

    bool admin_down() const noexcept { return admin_down_; }

    const Endpoint& local_endpoint() const noexcept { return config_.local_endpoint; }
    const Endpoint& remote_endpoint() const noexcept { return config_.remote_endpoint; }

    std::uint32_t negotiated_tx_interval() const noexcept {
        const std::uint32_t remote_min_rx = have_remote_packet_
                                                ? remote_required_rx_
                                                : 1U;
        return detail::clamp_interval(
            std::max(desired_tx_operational_, remote_min_rx));
    }

    std::uint64_t detection_time() const noexcept {
        if (demand_active()) {
            return static_cast<std::uint64_t>(detect_mult_) *
                   static_cast<std::uint64_t>(negotiated_tx_interval());
        }
        const std::uint32_t remote_desired =
            have_remote_packet_ ? remote_desired_tx_ : 1U;
        const std::uint32_t base =
            detail::clamp_interval(std::max(required_rx_operational_,
                                            remote_desired));
        return static_cast<std::uint64_t>(remote_detect_mult_) *
               static_cast<std::uint64_t>(base);
    }

    TimePoint next_transmit_time() const noexcept { return next_transmit_; }
    TimePoint detection_deadline() const noexcept { return detection_deadline_; }

    TimePoint next_deadline() const noexcept {
        if (!started_) {
            return kNever;
        }
        return std::min(next_transmit_, detection_deadline_);
    }

    static std::uint32_t jittered_interval(std::uint32_t base_interval,
                                           std::uint8_t detect_mult,
                                           double random_unit) noexcept {
        const std::uint32_t base = detail::clamp_interval(base_interval);
        double random = random_unit;
        if (!(random >= 0.0)) {
            random = 0.0;
        }
        if (random > 1.0) {
            random = 1.0;
        }

        const double minimum = 0.75;
        const double maximum = detect_mult == 1U ? 0.90 : 1.00;
        const double factor = minimum + (maximum - minimum) * random;
        const double value = static_cast<double>(base) * factor;
        std::uint32_t rounded = static_cast<std::uint32_t>(value);
        const std::uint32_t lower_bound = static_cast<std::uint32_t>(
            (static_cast<std::uint64_t>(base) * 3U + 3U) / 4U);
        if (rounded < lower_bound) {
            rounded = lower_bound;
        }
        if (rounded > base) {
            rounded = base;
        }
        return rounded == 0U ? 1U : rounded;
    }

    std::vector<Packet> tick(TimePoint now) {
        std::vector<Packet> output;
        if (!started_) {
            return output;
        }
        normalize_time(now);

        if (state_ != State::AdminDown &&
            detection_deadline_ != kNever && now >= detection_deadline_) {
            transition_to(State::Down, Diagnostic::ControlDetectionTimeExpired);
            immediate_transmit_ = true;
            schedule_next_transmit(now);
        }

        if (immediate_transmit_) {
            output.push_back(transmit(now));
        } else if (next_transmit_ != kNever && now >= next_transmit_) {
            output.push_back(transmit(now));
        }
        return output;
    }

    std::vector<Packet> poll(TimePoint now) { return tick(now); }

    std::vector<Packet> on_packet(const Packet& packet, TimePoint now) {
        return receive(packet, now).responses;
    }

    std::vector<Packet> onPacket(const Packet& packet, TimePoint now) {
        return on_packet(packet, now);
    }

    ReceiveResult handle_packet(const Packet& packet, TimePoint now) {
        return receive(packet, now);
    }

    ReceiveResult process_packet(const Packet& packet, TimePoint now) {
        return receive(packet, now);
    }

    ReceiveResult receive(const Packet& packet, TimePoint now) {
        ReceiveResult result;
        if (!started_) {
            return result;
        }
        normalize_time(now);

        result.previous_state = state_;
        result.previous_diagnostic = diagnostic_;

        if (!packet_is_acceptable(packet)) {
            return result;
        }

        result.accepted = true;
        remote_state_ = packet.state;
        remote_demand_ = packet.demand;
        remote_desired_tx_ = packet.desired_min_tx_interval;
        remote_required_rx_ = packet.required_min_rx_interval;
        remote_detect_mult_ = packet.detect_mult;
        have_remote_packet_ = true;

        if (packet.your_discriminator == 0U || remote_discriminator_ == 0U) {
            remote_discriminator_ = packet.my_discriminator;
        }

        if (poll_active_ && packet.final && poll_parameters_sent_) {
            poll_active_ = false;
            poll_parameters_sent_ = false;
            result.poll_completed = true;
            commit_pending_parameters();
        }

        if (packet.poll) {
            final_pending_ = true;
        }

        const State old_state = state_;
        const Diagnostic old_diagnostic = diagnostic_;

        if (state_ != State::AdminDown) {
            if (packet.state == State::AdminDown) {
                result.neighbor_admin_down = true;
                transition_to(State::Down,
                              Diagnostic::NeighborSignaledSessionDown);
            } else {
                switch (state_) {
                case State::Down:
                    if (packet.state == State::Down) {
                        transition_to(State::Init, Diagnostic::None);
                    } else if (packet.state == State::Init) {
                        transition_to(State::Up, Diagnostic::None);
                    } else if (packet.state == State::Up) {
                        /* A restarted peer must not pull us directly to Up. */
                    }
                    break;
                case State::Init:
                    if (packet.state == State::Down) {
                        transition_to(State::Init, Diagnostic::None);
                    } else if (packet.state == State::Init ||
                               packet.state == State::Up) {
                        transition_to(State::Up, Diagnostic::None);
                    }
                    break;
                case State::Up:
                    if (packet.state == State::Down) {
                        transition_to(
                            State::Down,
                            Diagnostic::NeighborSignaledSessionDown);
                    }
                    break;
                case State::AdminDown:
                    break;
                }
            }
        }

        result.state_changed = old_state != state_;
        result.diagnostic_changed = old_diagnostic != diagnostic_;

        refresh_detection_deadline(now);
        refresh_demand_schedule(now);
        if (result.poll_completed) {
            reschedule_after_parameter_change(now);
        }

        if (result.state_changed) {
            immediate_transmit_ = true;
        }
        if (final_pending_) {
            immediate_transmit_ = true;
        }

        if (immediate_transmit_) {
            result.responses.push_back(transmit(now));
        }
        return result;
    }

    bool set_desired_min_tx_interval(std::uint32_t interval, TimePoint now) {
        interval = detail::clamp_interval(interval);
        if (interval == desired_tx_configured_) {
            return false;
        }
        const std::uint32_t previous_operational = desired_tx_operational_;
        desired_tx_configured_ = interval;

        if (!started_ || state_ != State::Up) {
            desired_tx_operational_ = effective_configured_desired_tx();
            pending_desired_increase_ = false;
            reschedule_after_parameter_change(now);
            return true;
        }

        if (interval > previous_operational) {
            /* Slowing down requires a completed Poll sequence. */
            pending_desired_increase_ = true;
        } else {
            /* Speeding up is safe immediately. */
            desired_tx_operational_ = interval;
            pending_desired_increase_ = false;
            immediate_transmit_ = true;
        }
        begin_poll();
        reschedule_after_parameter_change(now);
        return true;
    }

    bool setDesiredMinTxInterval(std::uint32_t interval, TimePoint now) {
        return set_desired_min_tx_interval(interval, now);
    }

    bool set_required_min_rx_interval(std::uint32_t interval, TimePoint now) {
        interval = detail::clamp_interval(interval);
        if (interval == required_rx_configured_) {
            return false;
        }
        required_rx_configured_ = interval;

        if (!started_ || state_ != State::Up) {
            required_rx_operational_ = interval;
            pending_rx_decrease_ = false;
            refresh_detection_deadline(now);
            return true;
        }

        if (interval < required_rx_operational_) {
            /*
             * Shortening the detection time before the peer has switched to
             * the faster transmit rate can cause a false timeout.
             */
            pending_rx_decrease_ = true;
        } else {
            required_rx_operational_ = interval;
            pending_rx_decrease_ = false;
        }
        begin_poll();
        refresh_detection_deadline(now);
        return true;
    }

    bool setRequiredMinRxInterval(std::uint32_t interval, TimePoint now) {
        return set_required_min_rx_interval(interval, now);
    }

    bool set_detect_multiplier(std::uint8_t multiplier, TimePoint now) {
        if (multiplier == 0U || multiplier == detect_mult_) {
            return false;
        }
        detect_mult_ = multiplier;
        if (started_ && state_ == State::Up) {
            if (demand_active()) {
                begin_poll();
            } else {
                /* The new value is advertised in the next packet immediately. */
                immediate_transmit_ = true;
            }
        }
        (void)now;
        return true;
    }

    bool setDetectMultiplier(std::uint8_t multiplier, TimePoint now) {
        return set_detect_multiplier(multiplier, now);
    }

    bool set_demand_mode(bool enabled, TimePoint now) {
        if (enabled == demand_desired_) {
            return false;
        }
        demand_desired_ = enabled;
        if (started_) {
            immediate_transmit_ = true;
            refresh_detection_deadline(now);
            refresh_demand_schedule(now);
        }
        return true;
    }

    bool setDemandMode(bool enabled, TimePoint now) {
        return set_demand_mode(enabled, now);
    }

    void request_poll(TimePoint now) {
        if (!started_ || state_ != State::Up) {
            return;
        }
        poll_active_ = true;
        poll_parameters_sent_ = false;
        if (demand_active()) {
            detection_deadline_ = kNever;
            demand_poll_deadline_ = kNever;
        }
        immediate_transmit_ = true;
        (void)now;
    }

    void requestPoll(TimePoint now) { request_poll(now); }

    void set_admin_down(TimePoint now) {
        if (admin_down_) {
            return;
        }
        admin_down_ = true;
        state_ = State::AdminDown;
        diagnostic_ = Diagnostic::AdministrativelyDown;
        poll_active_ = false;
        poll_parameters_sent_ = false;
        demand_poll_deadline_ = kNever;
        final_pending_ = false;
        pending_desired_increase_ = false;
        pending_rx_decrease_ = false;
        desired_tx_operational_ = effective_configured_desired_tx();
        required_rx_operational_ = required_rx_configured_;
        detection_deadline_ = kNever;
        immediate_transmit_ = true;
        schedule_next_transmit(now);
    }

    void setAdminDown(TimePoint now) { set_admin_down(now); }

    void set_admin_down(bool enabled, TimePoint now) {
        if (enabled) {
            set_admin_down(now);
        } else {
            resume(now);
        }
    }

    void setAdminDown(bool enabled, TimePoint now) {
        set_admin_down(enabled, now);
    }

    void resume(TimePoint now) {
        if (!admin_down_) {
            return;
        }
        admin_down_ = false;
        state_ = State::Down;
        diagnostic_ = Diagnostic::None;
        poll_active_ = false;
        poll_parameters_sent_ = false;
        demand_poll_deadline_ = kNever;
        final_pending_ = false;
        pending_desired_increase_ = false;
        pending_rx_decrease_ = false;
        desired_tx_operational_ = effective_configured_desired_tx();
        required_rx_operational_ = required_rx_configured_;
        detection_deadline_ = kNever;
        immediate_transmit_ = true;
        schedule_next_transmit(now);
    }

    void clear_admin_down(TimePoint now) { resume(now); }

    bool accepts_flow(const Endpoint& source,
                      const Endpoint& destination) const noexcept {
        return source == config_.remote_endpoint &&
               destination == config_.local_endpoint;
    }

private:
    std::uint32_t effective_configured_desired_tx() const noexcept {
        if (config_.slow_start && state_ != State::Up) {
            return std::max(desired_tx_configured_, kOneSecond);
        }
        return desired_tx_configured_;
    }

    void normalize_time(TimePoint now) {
        if (now < last_now_) {
            now = last_now_;
        }
        last_now_ = now;
    }

    bool packet_is_acceptable(const Packet& packet) const noexcept {
        if (packet.version != 1U || packet.multipoint) {
            return false;
        }
        if (packet.detect_mult == 0U) {
            return false;
        }
        if (packet.your_discriminator != 0U &&
            packet.your_discriminator != local_discriminator_) {
            return false;
        }
        if (remote_discriminator_ != 0U && packet.my_discriminator != 0U &&
            packet.my_discriminator != remote_discriminator_ &&
            packet.your_discriminator != 0U) {
            return false;
        }
        if (config_.auth_type == AuthType::None) {
            return !packet.has_authentication();
        }
        if (!packet.authentication_present ||
            packet.auth_type != config_.auth_type ||
            packet.auth_key_id != config_.auth_key_id) {
            return false;
        }
        if (!config_.auth_data.empty() &&
            packet.auth_data != config_.auth_data) {
            return false;
        }
        return true;
    }

    void transition_to(State state, Diagnostic diagnostic) {
        const State old_state = state_;
        state_ = state;
        diagnostic_ = diagnostic;

        if (old_state != State::Up && state_ == State::Up) {
            desired_tx_operational_ = effective_configured_desired_tx();
            required_rx_operational_ = required_rx_configured_;
            pending_desired_increase_ = false;
            pending_rx_decrease_ = false;
        } else if (old_state == State::Up && state_ != State::Up) {
            desired_tx_operational_ = effective_configured_desired_tx();
            required_rx_operational_ = required_rx_configured_;
            pending_desired_increase_ = false;
            pending_rx_decrease_ = false;
            poll_active_ = false;
            poll_parameters_sent_ = false;
            demand_poll_deadline_ = kNever;
        }
        if (state_ != State::Init && state_ != State::Up) {
            detection_deadline_ = kNever;
            demand_poll_deadline_ = kNever;
        }
    }

    void commit_pending_parameters() {
        desired_tx_operational_ = effective_configured_desired_tx();
        required_rx_operational_ = required_rx_configured_;
        pending_desired_increase_ = false;
        pending_rx_decrease_ = false;
    }

    void begin_poll() {
        if (!started_ || state_ != State::Up) {
            return;
        }
        poll_active_ = true;
        poll_parameters_sent_ = false;
        if (demand_active()) {
            detection_deadline_ = kNever;
            demand_poll_deadline_ = kNever;
        }
        immediate_transmit_ = true;
    }

    void refresh_detection_deadline(TimePoint now) {
        if (state_ != State::Init && state_ != State::Up) {
            detection_deadline_ = kNever;
            return;
        }
        if (demand_active()) {
            if (!poll_active_) {
                detection_deadline_ = kNever;
            } else if (!poll_parameters_sent_) {
                detection_deadline_ = kNever;
            } else {
                detection_deadline_ = demand_poll_deadline_;
            }
            return;
        }
        detection_deadline_ =
            detail::saturating_add(now, detection_time());
    }

    void refresh_demand_schedule(TimePoint now) {
        if (!started_) {
            return;
        }
        if (demand_active() && !poll_active_) {
            next_transmit_ = kNever;
        } else if (next_transmit_ == kNever) {
            schedule_next_transmit(now);
        }
    }

    void reschedule_after_parameter_change(TimePoint now) {
        if (!started_) {
            return;
        }
        if (demand_active() && !poll_active_) {
            next_transmit_ = kNever;
            return;
        }
        schedule_next_transmit(now);
    }

    void schedule_next_transmit(TimePoint now) {
        if (!started_) {
            next_transmit_ = kNever;
            return;
        }
        if (state_ == State::AdminDown) {
            next_transmit_ = detail::saturating_add(now, kOneSecond);
            return;
        }
        if (demand_active() && !poll_active_) {
            next_transmit_ = kNever;
            return;
        }

        const std::uint32_t interval = Session::jittered_interval(
            negotiated_tx_interval(), detect_mult_, next_random_unit());
        next_transmit_ = detail::saturating_add(now, interval);
    }

    double next_random_unit() noexcept {
        if (config_.jitter) {
            return config_.jitter();
        }
        return jitter_source_.next();
    }

    Packet make_packet() const {
        Packet packet{};
        packet.version = 1U;
        packet.diagnostic = diagnostic_;
        packet.state = state_;
        packet.control_plane_independent =
            config_.control_plane_independent;
        packet.demand = demand_desired_;
        packet.poll = poll_active_;
        packet.final = final_pending_;
        packet.detect_mult = detect_mult_;
        packet.my_discriminator = local_discriminator_;
        packet.your_discriminator = remote_discriminator_;
        packet.desired_min_tx_interval = effective_configured_desired_tx();
        packet.required_min_rx_interval = required_rx_configured_;
        packet.required_min_echo_rx_interval =
            config_.required_min_echo_rx_interval;
        packet.auth_type = config_.auth_type;
        packet.auth_key_id = config_.auth_key_id;
        packet.auth_sequence_number = config_.auth_sequence_number;
        packet.auth_data = config_.auth_data;
        packet.authentication_present = config_.auth_type != AuthType::None;
        CodecError auth_error = CodecError::None;
        const std::size_t auth_length =
            detail::encoded_auth_length(packet, auth_error);
        packet.length = auth_error == CodecError::None
                            ? static_cast<std::uint8_t>(
                                  kControlPacketSize + auth_length)
                            : static_cast<std::uint8_t>(kControlPacketSize);
        return packet;
    }

    Packet transmit(TimePoint now) {
        Packet packet = make_packet();
        const bool starts_demand_poll =
            packet.poll && demand_active() &&
            (!poll_parameters_sent_ || demand_poll_deadline_ == kNever);
        if (packet.poll) {
            poll_parameters_sent_ = true;
        }
        if (starts_demand_poll) {
            demand_poll_deadline_ =
                detail::saturating_add(now, detection_time());
            detection_deadline_ = demand_poll_deadline_;
        }
        immediate_transmit_ = false;
        final_pending_ = false;
        schedule_next_transmit(now);
        return packet;
    }

    SessionConfig config_;
    DeterministicJitterSource jitter_source_;

    std::uint32_t local_discriminator_;
    std::uint32_t remote_discriminator_;
    std::uint32_t desired_tx_configured_;
    std::uint32_t required_rx_configured_;
    std::uint32_t desired_tx_operational_;
    std::uint32_t required_rx_operational_;
    std::uint8_t detect_mult_;
    std::uint32_t remote_desired_tx_;
    std::uint32_t remote_required_rx_;
    std::uint8_t remote_detect_mult_;

    State state_ = State::Down;
    State remote_state_ = State::Down;
    Diagnostic diagnostic_ = Diagnostic::None;

    bool started_ = false;
    bool have_remote_packet_ = false;
    bool demand_desired_ = false;
    bool remote_demand_ = false;
    bool admin_down_ = false;
    bool poll_active_ = false;
    bool poll_parameters_sent_ = false;
    bool final_pending_ = false;
    bool pending_desired_increase_ = false;
    bool pending_rx_decrease_ = false;
    bool immediate_transmit_ = false;

    TimePoint last_now_ = 0;
    TimePoint next_transmit_ = kNever;
    TimePoint detection_deadline_ = kNever;
    TimePoint demand_poll_deadline_ = kNever;
};

class Demultiplexer {
public:
    bool add(Session& session) {
        if (session.local_discriminator() == 0U) {
            return false;
        }
        const auto inserted = by_discriminator_.emplace(
            session.local_discriminator(), &session);
        if (!inserted.second) {
            return false;
        }
        flows_.push_back(&session);
        return true;
    }

    bool remove(Session& session) {
        const auto erased =
            by_discriminator_.erase(session.local_discriminator());
        if (erased == 0U) {
            return false;
        }
        flows_.erase(std::remove(flows_.begin(), flows_.end(), &session),
                     flows_.end());
        return true;
    }

    Session* lookup(const Packet& packet, const Endpoint& source,
                    const Endpoint& destination) {
        if (packet.your_discriminator != 0U) {
            const auto found =
                by_discriminator_.find(packet.your_discriminator);
            return found == by_discriminator_.end() ? nullptr : found->second;
        }

        for (Session* session : flows_) {
            if (session->accepts_flow(source, destination)) {
                return session;
            }
        }
        return nullptr;
    }

    std::size_t size() const noexcept { return by_discriminator_.size(); }

private:
    std::unordered_map<std::uint32_t, Session*> by_discriminator_;
    std::vector<Session*> flows_;
};

struct Delivery {
    Session* session = nullptr;
    ReceiveResult result;

    explicit operator bool() const noexcept {
        return session != nullptr && result.accepted;
    }
};

struct Outbound {
    Session* session = nullptr;
    Packet packet;
};

class Engine {
public:
    Session& add_session(SessionConfig config) {
        auto session = std::make_unique<Session>(std::move(config));
        if (!demultiplexer_.add(*session)) {
            throw std::invalid_argument(
                "a nonzero, unique local discriminator is required");
        }
        Session* pointer = session.get();
        sessions_.push_back(std::move(session));
        return *pointer;
    }

    bool remove_session(std::uint32_t local_discriminator) {
        for (auto iterator = sessions_.begin(); iterator != sessions_.end();
             ++iterator) {
            if ((*iterator)->local_discriminator() == local_discriminator) {
                demultiplexer_.remove(**iterator);
                sessions_.erase(iterator);
                return true;
            }
        }
        return false;
    }

    Session* find(std::uint32_t local_discriminator) {
        for (const auto& session : sessions_) {
            if (session->local_discriminator() == local_discriminator) {
                return session.get();
            }
        }
        return nullptr;
    }

    Delivery dispatch(const Packet& packet, const Endpoint& source,
                      const Endpoint& destination, TimePoint now) {
        Delivery delivery;
        delivery.session =
            demultiplexer_.lookup(packet, source, destination);
        if (delivery.session != nullptr) {
            delivery.result = delivery.session->receive(packet, now);
        }
        return delivery;
    }

    std::vector<Outbound> tick_all(TimePoint now) {
        std::vector<Outbound> output;
        for (const auto& session : sessions_) {
            std::vector<Packet> packets = session->tick(now);
            for (Packet& packet : packets) {
                output.push_back(Outbound{session.get(), std::move(packet)});
            }
        }
        return output;
    }

    std::size_t size() const noexcept { return sessions_.size(); }

private:
    std::vector<std::unique_ptr<Session>> sessions_;
    Demultiplexer demultiplexer_;
};

using BfdPacket = Packet;
using BfdSession = Session;
using BfdDemultiplexer = Demultiplexer;
using BfdEngine = Engine;
using BfdState = State;
using BfdDiagnostic = Diagnostic;

} // namespace bfd

#endif /* BFD_RFC5880_HPP */
