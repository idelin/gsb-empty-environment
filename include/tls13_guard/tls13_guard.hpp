#ifndef TLS13_GUARD_TLS13_GUARD_HPP
#define TLS13_GUARD_TLS13_GUARD_HPP

#include <cstddef>
#include <cstdint>
#include <deque>
#include <map>
#include <mutex>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace tls13_guard {

using Byte = std::uint8_t;
using Bytes = std::vector<Byte>;

struct ByteSpan {
    const Byte* data = nullptr;
    std::size_t size = 0;

    ByteSpan() = default;
    ByteSpan(const Byte* pointer, std::size_t length) : data(pointer), size(length) {}
    ByteSpan(const Bytes& bytes) : data(bytes.data()), size(bytes.size()) {}

    const Byte* begin() const { return data; }
    const Byte* end() const { return data + size; }
    Byte operator[](std::size_t index) const { return data[index]; }
};

enum class ErrorCode : std::uint16_t {
    Ok = 0,
    TruncatedRecordHeader,
    TruncatedRecordPayload,
    RecordLengthTooLarge,
    UnknownContentType,
    InvalidLegacyVersion,
    InvalidChangeCipherSpec,
    ChangeCipherSpecFlood,
    TruncatedHandshakeHeader,
    HandshakeMessageTooLarge,
    CrossPhaseHandshakeFragment,
    DuplicateExtension,
    ExtensionLengthOutOfBounds,
    MalformedExtensions,
    MalformedClientHello,
    MalformedServerHello,
    MissingSupportedVersions,
    UnsupportedTlsVersion,
    DowngradeSentinel,
    PskNotLastExtension,
    MissingPskKeyExchangeModes,
    MalformedPskExtension,
    EarlyDataWithoutPsk,
    UnknownTicket,
    TicketAgeOutOfWindow,
    ReplayDetected,
    NonIdempotentEarlyData,
    IllegalHandshakeOrder,
    PlaintextAfterCipherSpec,
    InvalidRequestMethod,
    GuardFailed
};

struct Status {
    ErrorCode code = ErrorCode::Ok;
    std::string message;

    bool ok() const noexcept { return code == ErrorCode::Ok; }

    static Status success();
    static Status failure(ErrorCode code, std::string message);
};

enum class ContentType : Byte {
    ChangeCipherSpec = 0x14,
    Alert = 0x15,
    Handshake = 0x16,
    ApplicationData = 0x17
};

enum class Direction : std::uint8_t {
    ClientToServer = 0,
    ServerToClient = 1
};

enum class ProtectionPhase : Byte {
    Plaintext = 0,
    Protected = 1
};

enum class HandshakeType : Byte {
    ClientHello = 1,
    ServerHello = 2,
    NewSessionTicket = 4,
    EncryptedExtensions = 8,
    Certificate = 11,
    CertificateRequest = 13,
    ServerHelloDone = 14,
    CertificateVerify = 15,
    Finished = 20,
    KeyUpdate = 24
};

enum class SessionStage : std::uint8_t {
    New = 0,
    ClientHelloSeen,
    HelloRetryRequestSeen,
    ServerHelloSeen,
    ServerProtectedFlight,
    ClientProtectedFlight,
    Completed,
    Failed
};

struct RecordHeader {
    Byte content_type = 0;
    std::uint16_t legacy_record_version = 0;
    std::uint16_t length = 0;
};

struct Record {
    RecordHeader header;
    Bytes payload;
};

struct HandshakeHeader {
    Byte type = 0;
    std::uint32_t length = 0;
};

struct HandshakeMessage {
    Byte type = 0;
    std::uint32_t length = 0;
    Bytes body;
};

struct Extension {
    std::uint16_t type = 0;
    Bytes data;
};

struct PskIdentity {
    Bytes ticket_id;
    std::uint32_t obfuscated_ticket_age = 0;
};

struct PskBinder {
    Bytes binder;
};

struct ClientHelloInfo {
    std::uint16_t legacy_version = 0;
    Bytes random;
    Bytes session_id;
    std::vector<std::uint16_t> cipher_suites;
    std::vector<Byte> compression_methods;
    std::vector<Extension> extensions;

    bool supported_versions_present = false;
    std::vector<std::uint16_t> supported_versions;

    bool early_data_present = false;

    bool psk_present = false;
    bool psk_extension_index_valid = false;
    std::size_t psk_extension_index = 0;

    bool psk_modes_present = false;
    std::vector<Byte> psk_key_exchange_modes;

    std::vector<PskIdentity> psk_identities;
    std::vector<PskBinder> psk_binders;
};

struct ServerHelloInfo {
    std::uint16_t legacy_version = 0;
    Bytes random;
    Bytes session_id;
    std::uint16_t cipher_suite = 0;
    Byte compression_method = 0;
    std::vector<Extension> extensions;

    bool supported_versions_present = false;
    std::uint16_t selected_version = 0;
    bool downgrade_sentinel = false;
    bool hello_retry_request = false;
};

struct AgePolicy {
    std::uint64_t clock_skew_ms = 10'000;
    std::uint64_t ticket_lifetime_ms = 7ULL * 24ULL * 60ULL * 60ULL * 1000ULL;
};

struct ReplayPolicy {
    std::uint64_t window_ms = 60'000;
    std::size_t max_entries = 100'000;
};

struct EarlyDataPolicy {
    std::vector<std::string> blocked_methods = {"POST", "DELETE"};
};

struct GuardPolicy {
    std::uint16_t max_record_length = 16'384;
    std::uint32_t max_handshake_message_length = 0x00FF'FFFFU;
    std::uint32_t max_change_cipher_spec_per_direction = 1;
    bool enforce_legacy_record_version = true;

    bool require_tls13_client_supported_version = true;
    bool require_tls13_server_selected_version = true;
    bool reject_downgrade_sentinel = true;
    bool enforce_psk_last_extension = true;
    bool require_psk_key_exchange_modes = true;

    AgePolicy age;
    ReplayPolicy replay;
    EarlyDataPolicy early_data;
};

struct TicketInfo {
    Bytes ticket_id;
    std::uint32_t age_add = 0;
    std::uint64_t issued_at_ms = 0;
    std::uint64_t lifetime_ms = 7ULL * 24ULL * 60ULL * 60ULL * 1000ULL;
};

class TicketRegistry {
public:
    void upsert(TicketInfo ticket);
    bool find(const Bytes& ticket_id, TicketInfo& result) const;
    void clear();
    std::size_t size() const;

private:
    mutable std::mutex mutex_;
    std::map<Bytes, TicketInfo> tickets_;
};

class ReplayWindow {
public:
    explicit ReplayWindow(ReplayPolicy policy = ReplayPolicy{});

    // Returns true when the key was already present inside the sliding window.
    bool check_and_remember(const Bytes& ticket_id, const Bytes& binder, std::uint64_t now_ms);
    void prune(std::uint64_t now_ms);
    void clear();
    std::size_t size() const;

private:
    using ReplayKey = std::pair<Bytes, Bytes>;

    ReplayPolicy policy_;
    mutable std::mutex mutex_;
    std::map<ReplayKey, std::uint64_t> seen_;
    std::deque<std::pair<ReplayKey, std::uint64_t>> order_;
};

struct TicketAgeAssessment {
    std::uint32_t obfuscated_age_ms = 0;
    std::uint32_t deobfuscated_age_ms = 0;
    std::int64_t server_age_ms = 0;
    std::int64_t age_delta_ms = 0;
    bool within_window = false;
};

struct GuardReport {
    std::size_t records_processed = 0;
    std::size_t handshake_messages_processed = 0;
    std::uint32_t client_hello_count = 0;
    std::uint32_t client_change_cipher_spec_count = 0;
    std::uint32_t server_change_cipher_spec_count = 0;

    bool client_hello_seen = false;
    bool server_hello_seen = false;
    bool hello_retry_request_seen = false;
    bool downgrade_sentinel_detected = false;

    bool early_data_offered = false;
    bool early_data_gate_passed = false;
    bool early_data_record_seen = false;

    bool server_protected_flight_seen = false;
    bool client_protected_record_seen = false;
    bool handshake_completed = false;
    bool failed = false;

    SessionStage stage = SessionStage::New;
    ErrorCode last_error = ErrorCode::Ok;
    std::string last_message;
};

class RecordFramer {
public:
    explicit RecordFramer(std::uint16_t max_length = 16'384);

    Status feed(ByteSpan chunk, std::vector<Record>& records);
    void reset();
    std::size_t pending_size() const;

private:
    Bytes pending_;
    std::uint16_t max_length_;
};

class HandshakeReassembler {
public:
    explicit HandshakeReassembler(std::uint32_t max_message_length = 0x00FF'FFFFU);

    Status append(ByteSpan chunk, ProtectionPhase phase, std::vector<HandshakeMessage>& messages);
    void reset();
    std::size_t pending_size() const;
    ProtectionPhase phase() const;

private:
    Bytes buffer_;
    std::uint32_t max_message_length_;
    ProtectionPhase phase_ = ProtectionPhase::Plaintext;
    bool phase_initialized_ = false;
};

Status parse_record_header(ByteSpan input, RecordHeader& header);
Status parse_handshake_header(ByteSpan input, HandshakeHeader& header);
Status parse_extensions(ByteSpan extensions_data, std::vector<Extension>& extensions);
Status parse_client_hello_body(ByteSpan body, ClientHelloInfo& info);
Status parse_client_hello(const HandshakeMessage& message, ClientHelloInfo& info);
Status parse_server_hello_body(ByteSpan body, ServerHelloInfo& info);
Status parse_server_hello(const HandshakeMessage& message, ServerHelloInfo& info);

bool is_downgrade_sentinel(const Bytes& random);
bool is_hello_retry_request_random(const Bytes& random);
Status validate_ticket_age(const TicketInfo& ticket,
                           std::uint32_t obfuscated_ticket_age,
                           std::uint64_t now_ms,
                           const AgePolicy& policy,
                           TicketAgeAssessment& assessment);
Status evaluate_request_method(std::string_view method,
                               bool in_early_data,
                               const EarlyDataPolicy& policy);

class Tls13Guard {
public:
    explicit Tls13Guard(GuardPolicy policy = GuardPolicy{});
    Tls13Guard(GuardPolicy policy, TicketRegistry& tickets, ReplayWindow& replay_window);

    Status feed_client_to_server(ByteSpan data, std::uint64_t now_ms);
    Status feed_server_to_client(ByteSpan data, std::uint64_t now_ms);

    Status check_request(std::string_view method, bool in_early_data) const;
    Status check_early_data_request(std::string_view method) const;
    Status mark_handshake_completed();
    void reset();

    const GuardReport& report() const noexcept { return report_; }
    TicketRegistry& tickets() noexcept { return tickets_ ? *tickets_ : owned_tickets_; }
    ReplayWindow& replay_window() noexcept { return replay_ ? *replay_ : owned_replay_; }
    const GuardPolicy& policy() const noexcept { return policy_; }

private:
    struct DirectionState {
        ProtectionPhase protection_phase = ProtectionPhase::Plaintext;
        std::uint32_t change_cipher_spec_count = 0;
    };

    Status process_chunk(Direction direction, ByteSpan data, std::uint64_t now_ms);
    Status process_record(Direction direction, const Record& record, std::uint64_t now_ms);
    Status process_change_cipher_spec(Direction direction, const Record& record);
    Status process_handshake_record(Direction direction, const Record& record, std::uint64_t now_ms);
    Status process_protected_record(Direction direction, const Record& record);
    Status process_handshake_message(Direction direction,
                                     const HandshakeMessage& message,
                                     std::uint64_t now_ms);
    Status assess_client_hello(const ClientHelloInfo& client_hello, std::uint64_t now_ms);
    Status assess_server_hello(const ServerHelloInfo& server_hello);
    Status fail(ErrorCode code, std::string message);

    DirectionState& direction_state(Direction direction) noexcept {
        return direction == Direction::ClientToServer ? client_state_ : server_state_;
    }
    const DirectionState& direction_state(Direction direction) const noexcept {
        return direction == Direction::ClientToServer ? client_state_ : server_state_;
    }

    GuardPolicy policy_;
    TicketRegistry owned_tickets_;
    ReplayWindow owned_replay_;
    TicketRegistry* tickets_ = nullptr;
    ReplayWindow* replay_ = nullptr;

    RecordFramer client_framer_;
    RecordFramer server_framer_;
    HandshakeReassembler client_handshake_;
    HandshakeReassembler server_handshake_;

    DirectionState client_state_;
    DirectionState server_state_;
    GuardReport report_;
    bool failed_ = false;
};

}  // namespace tls13_guard

#endif
