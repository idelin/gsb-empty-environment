#pragma once

#include <cstddef>
#include <cstdint>
#include <deque>
#include <functional>
#include <string>
#include <vector>

namespace arinc823 {

using Bytes = std::vector<std::uint8_t>;
using ClockFn = std::function<std::int64_t()>;

constexpr std::uint8_t kProtocolVersion = 1;
constexpr std::size_t kIdFieldSize = 16;
constexpr std::uint32_t kMaxMsgCount24 = 0x00FFFFFFu;
constexpr std::uint32_t kDefaultRekeyAtCount = kMaxMsgCount24 - 255u;
constexpr std::size_t kTagSize = 32;
constexpr std::size_t kRandomSize = 32;
constexpr std::uint8_t kRekeyRequestFlag = 0x02;
constexpr std::uint8_t kRekeyResponseFlag = 0x01;

enum class MsgType : std::uint8_t {
    Init = 1,
    Resp = 2,
    Data = 3,
    Rekey = 4,
    Err = 5,
};

enum class ProtectMode : std::uint8_t {
    None = 0,
    MacOnly = 1,
    EncryptMac = 2,
};

enum class Direction : std::uint8_t {
    GroundToAir = 1,
    AirToGround = 2,
};

enum class Role : std::uint8_t {
    Aircraft = 0,
    Ground = 1,
};

enum class ErrorCode {
    Ok,
    InvalidArgument,
    InvalidFrame,
    UnsupportedVersion,
    UnknownMessageType,
    IdMismatch,
    PolicyMismatch,
    DirectionMismatch,
    TimestampSkew,
    CounterInvalid,
    ReplayDetected,
    AuthenticationFailed,
    SignatureInvalid,
    SignatureCallbackMissing,
    PolicyDowngrade,
    RateLimited,
    HandshakeState,
    RekeyState,
    RekeyRequired,
    KeyExhausted,
    CallbackFailed,
    FrameTooLarge,
    PeerError,
};

const char* error_code_name(ErrorCode code);

Bytes sha256(const Bytes& message);
Bytes hmac_sha256(const Bytes& key, const Bytes& message);
Bytes hkdf_sha256(const Bytes& input_key_material, const Bytes& salt,
                  const Bytes& info, std::size_t output_length);
bool constant_time_equal(const Bytes& left, const Bytes& right);
Bytes random_bytes(std::size_t length);
void secure_erase(Bytes& secret);
std::int64_t system_now_ms();

struct EntityIds {
    std::string aircraft_id;
    std::string ground_id;
    std::string policy_id;

    bool valid() const {
        return !aircraft_id.empty() && aircraft_id.size() < kIdFieldSize &&
               !ground_id.empty() && ground_id.size() < kIdFieldSize &&
               !policy_id.empty() && policy_id.size() < kIdFieldSize;
    }
};

struct AmsConfig {
    std::uint8_t protocol_version = kProtocolVersion;
    std::int64_t clock_skew_ms = 5000;
    std::uint32_t replay_window = 32;
    std::uint32_t rekey_at_count = kDefaultRekeyAtCount;
    std::size_t max_frame_bytes = 1u << 20;
    std::uint32_t failure_window_ms = 1000;
    std::uint32_t max_failures_per_window = 12;
    Bytes provisioned_secret;
};

struct PolicyRule {
    std::string ground_id;
    std::string policy_id;
    std::string category;
    ProtectMode required_mode = ProtectMode::EncryptMac;
};

class PolicyTable {
public:
    PolicyTable();
    explicit PolicyTable(ProtectMode default_mode);

    void add_rule(const std::string& ground_id, const std::string& policy_id,
                  const std::string& category, ProtectMode required_mode);

    ProtectMode required_mode(const std::string& ground_id,
                              const std::string& policy_id,
                              const std::string& category) const;
    bool accepts(ProtectMode mode, const std::string& ground_id,
                 const std::string& policy_id, const std::string& category) const;

private:
    std::vector<PolicyRule> rules_;
    ProtectMode default_mode_;
};

using SignatureSignFn =
    std::function<Bytes(const std::string& signer_id, const Bytes& transcript)>;
using SignatureVerifyFn = std::function<bool(
    const std::string& signer_id, const Bytes& transcript, const Bytes& signature)>;

struct SignatureCallbacks {
    SignatureSignFn sign;
    SignatureVerifyFn verify;
};

struct AmsHeader {
    std::uint8_t version = kProtocolVersion;
    MsgType type = MsgType::Data;
    ProtectMode mode = ProtectMode::EncryptMac;
    std::uint8_t flags = 0;
    std::uint64_t timestamp_ms = 0;
    std::uint32_t msg_count = 0;
    Direction direction = Direction::GroundToAir;
    std::uint8_t epoch = 0;
    EntityIds ids;
};

struct AmsFrame {
    AmsHeader header;
    Bytes payload;
    Bytes tag;

    Bytes encode() const;
    static bool decode(const Bytes& wire, AmsFrame& output, ErrorCode& error);
};

struct AmsOpenedData {
    std::string category;
    Bytes plaintext;
    ProtectMode mode = ProtectMode::None;
    std::uint32_t msg_count = 0;
    std::uint8_t epoch = 0;
};

struct AmsStatus {
    bool ok = false;
    ErrorCode code = ErrorCode::Ok;
    std::string message;

    static AmsStatus success() {
        AmsStatus status;
        status.ok = true;
        status.code = ErrorCode::Ok;
        return status;
    }

    static AmsStatus failure(ErrorCode code, std::string message) {
        AmsStatus status;
        status.code = code;
        status.message = std::move(message);
        return status;
    }
};

template <typename T>
struct AmsResult : AmsStatus {
    T value{};
};

template <typename T>
AmsResult<T> ams_ok(T value) {
    AmsResult<T> result;
    result.ok = true;
    result.code = ErrorCode::Ok;
    result.value = std::move(value);
    return result;
}

template <typename T>
AmsResult<T> ams_error(ErrorCode code, std::string message) {
    AmsResult<T> result;
    result.code = code;
    result.message = std::move(message);
    return result;
}

class ReplayWindow {
public:
    explicit ReplayWindow(std::uint32_t window_size = 32);

    bool accept(std::uint32_t count);
    void reset();
    std::uint32_t high_water() const { return high_water_; }

private:
    std::uint32_t window_size_;
    std::uint32_t high_water_ = 0;
    std::uint64_t bits_ = 0;
};

struct DirectionKeys {
    Bytes mac_key;
    Bytes encryption_key;
    std::uint8_t epoch = 0;
};

struct SessionKeys {
    Bytes root;
    DirectionKeys ground_to_air;
    DirectionKeys air_to_ground;
};

Bytes derive_handshake_mac_key(const AmsConfig& config, const EntityIds& ids,
                               const Bytes& initiator_random,
                               const Bytes& responder_random);

SessionKeys derive_session_keys(const AmsConfig& config, const EntityIds& ids,
                                const Bytes& initiator_random,
                                const Bytes& responder_random);

SessionKeys derive_rekey_keys(const SessionKeys& previous,
                              const Bytes& initiator_random,
                              const Bytes& responder_random,
                              const EntityIds& ids, std::uint8_t new_epoch);

class AmsDirectionChannel {
public:
    AmsDirectionChannel(Direction direction, EntityIds ids, DirectionKeys keys,
                         AmsConfig config, PolicyTable policy, ClockFn clock);

    AmsResult<Bytes> seal_data(const std::string& category,
                               const Bytes& plaintext, ProtectMode mode);
    AmsResult<AmsOpenedData> open_data(const AmsFrame& frame);

    AmsResult<Bytes> seal_rekey_request(const Bytes& random);
    AmsResult<Bytes> seal_rekey_response_binding(const Bytes& random,
                                                  const Bytes& binding_random);
    AmsResult<Bytes> verify_rekey_request(const AmsFrame& frame);
    AmsResult<Bytes> verify_rekey_response(const AmsFrame& frame,
                                           const Bytes& binding_random);
    AmsResult<Bytes> open_error(const AmsFrame& frame);

    void replace_keys(DirectionKeys keys);
    bool rekey_required() const;
    std::uint32_t next_send_count() const { return next_send_count_; }
    std::uint32_t last_sent_count() const;
    std::uint32_t recv_high_water() const { return replay_window_.high_water(); }
    Direction direction() const { return direction_; }
    std::uint8_t epoch() const { return keys_.epoch; }

private:
    Direction direction_;
    EntityIds ids_;
    DirectionKeys keys_;
    AmsConfig config_;
    PolicyTable policy_;
    ClockFn clock_;
    ReplayWindow replay_window_;
    std::uint32_t next_send_count_ = 1;
};

struct AmsIncoming {
    AmsStatus status;
    Bytes response;
    AmsOpenedData data;
    bool peer_error = false;
    std::string peer_error_text;
};

struct RekeyPendingState {
    bool active = false;
    bool initiator = false;
    Direction direction = Direction::GroundToAir;
    Bytes initiator_random;
    std::uint8_t epoch = 0;
};

class AmsEndpoint {
public:
    AmsEndpoint(AmsConfig config, Role role, EntityIds ids, PolicyTable policy,
                SignatureCallbacks signatures, ClockFn clock = {});

    AmsResult<Bytes> start_handshake();
    AmsIncoming process(const Bytes& wire);
    AmsResult<Bytes> send_data(const std::string& category,
                               const Bytes& plaintext,
                               ProtectMode mode = ProtectMode::EncryptMac);
    AmsResult<Bytes> start_rekey(Direction direction);

    bool established() const { return established_; }
    std::uint8_t epoch() const { return epoch_; }
    std::uint32_t last_send_count(Direction direction) const;
    AmsDirectionChannel& channel(Direction direction);
    const AmsDirectionChannel& channel(Direction direction) const;

private:
    AmsStatus validate_config() const;
    Direction expected_incoming_direction() const;
    Direction local_outgoing_direction() const;
    const std::string& local_signer_id() const;
    ErrorCode check_identities(const EntityIds& ids) const;
    bool timestamp_valid(std::uint64_t timestamp_ms) const;
    void install_session_keys(SessionKeys keys, std::uint8_t epoch);

    AmsIncoming handle_initialization(const AmsFrame& frame);
    AmsStatus handle_response(const AmsFrame& frame);
    AmsIncoming handle_rekey(const AmsFrame& frame);
    AmsIncoming handle_error(const AmsFrame& frame);

    AmsConfig config_;
    Role role_;
    EntityIds ids_;
    PolicyTable policy_;
    SignatureCallbacks signatures_;
    ClockFn clock_;

    bool established_ = false;
    std::uint8_t epoch_ = 0;
    SessionKeys session_keys_;
    std::unique_ptr<AmsDirectionChannel> ground_to_air_;
    std::unique_ptr<AmsDirectionChannel> air_to_ground_;

    bool handshake_active_ = false;
    bool handshake_is_initiator_ = false;
    Direction handshake_init_direction_ = Direction::AirToGround;
    Bytes handshake_init_header_;
    Bytes handshake_init_random_;
    RekeyPendingState rekey_pending_;
    std::deque<std::int64_t> failure_times_;
};

} // namespace arinc823
