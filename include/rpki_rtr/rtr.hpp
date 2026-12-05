#ifndef RPKI_RTR_RTR_HPP
#define RPKI_RTR_RTR_HPP

#include <array>
#include <cstdint>
#include <optional>
#include <set>
#include <stdexcept>
#include <string>
#include <vector>

namespace rpki_rtr {

constexpr uint8_t kProtocolVersion0 = 0;
constexpr uint8_t kProtocolVersion1 = 1;
constexpr uint8_t kProtocolVersion2 = 2;
constexpr size_t kSkiLength = 20;
constexpr uint32_t kDefaultMaxFrameBytes = 1U * 1024U * 1024U;

enum class ProtocolVersion : uint8_t {
    V0 = 0,
    V1 = 1,
    V2 = 2,
};

enum class PduType : uint8_t {
    SerialNotify = 0,
    SerialQuery = 1,
    ResetQuery = 2,
    CacheResponse = 3,
    Ipv4Prefix = 4,
    Ipv6Prefix = 6,
    EndOfData = 7,
    CacheReset = 8,
    RouterKey = 9,
    ErrorReport = 10,
    Aspa = 11,
};

enum class DiagnosticCode : uint16_t {
    CorruptData = 0,
    InvalidRequest = 4,
    UnsupportedProtocolVersion = 5,
    DuplicateAnnouncement = 6,
    WithdrawalUnknownRecord = 7,
    UnexpectedProtocolVersion = 8,
    UnsupportedPduType = 20,
    SerialRollback = 21,
    RemoteProtocolError = 22,
    SessionStateError = 23,
};

enum class WireErrorCode : uint16_t {
    CorruptData = 0,
    InternalError = 1,
    NoDataAvailable = 2,
    InvalidRequest = 3,
    UnsupportedProtocolVersion = 4,
    UnsupportedPduType = 5,
    WithdrawalOfUnknownRecord = 6,
    DuplicateAnnouncement = 7,
    UnexpectedProtocolVersion = 8,
};

struct ProtocolError {
    DiagnosticCode code = DiagnosticCode::CorruptData;
    WireErrorCode wire_code = WireErrorCode::CorruptData;
    std::string message;
    size_t offset = 0;
    std::optional<PduType> pdu_type;
};

WireErrorCode wire_code_for(DiagnosticCode code);
DiagnosticCode diagnostic_code_for_wire(WireErrorCode code);
const char* diagnostic_name(DiagnosticCode code);

class RtrProtocolException : public std::runtime_error {
public:
    explicit RtrProtocolException(ProtocolError error)
        : std::runtime_error(error.message), error_(std::move(error)) {}

    const ProtocolError& protocol_error() const noexcept { return error_; }

private:
    ProtocolError error_;
};

struct Pdu {
    uint8_t protocol_version = kProtocolVersion1;
    PduType type = PduType::SerialNotify;
    uint16_t session_id = 0;
    uint32_t length = 0;

    uint8_t flags = 0;
    uint8_t prefix_length = 0;
    uint8_t max_length = 0;
    uint32_t asn = 0;
    std::array<uint8_t, 16> address{};

    uint32_t serial = 0;
    uint32_t refresh_interval = 0;
    uint32_t retry_interval = 0;
    uint32_t expire_interval = 0;

    std::array<uint8_t, kSkiLength> ski{};
    std::vector<uint8_t> subject_public_key_info;

    uint32_t customer_asn = 0;
    std::vector<uint32_t> provider_asns;

    uint16_t error_code = 0;
    std::vector<uint8_t> encapsulated_pdu;
    std::string error_text;
};

struct PrefixRecord {
    uint8_t address_family = 4;
    std::array<uint8_t, 16> address{};
    uint8_t prefix_length = 0;
    uint8_t max_length = 0;
    uint32_t asn = 0;

    bool operator<(const PrefixRecord& other) const {
        if (address_family != other.address_family) return address_family < other.address_family;
        if (prefix_length != other.prefix_length) return prefix_length < other.prefix_length;
        if (max_length != other.max_length) return max_length < other.max_length;
        if (asn != other.asn) return asn < other.asn;
        return address < other.address;
    }

    bool operator==(const PrefixRecord& other) const {
        return address_family == other.address_family && address == other.address &&
               prefix_length == other.prefix_length && max_length == other.max_length && asn == other.asn;
    }
};

struct RouterKeyRecord {
    uint32_t asn = 0;
    std::array<uint8_t, kSkiLength> ski{};
    std::vector<uint8_t> subject_public_key_info;

    bool operator<(const RouterKeyRecord& other) const {
        if (asn != other.asn) return asn < other.asn;
        if (ski != other.ski) return ski < other.ski;
        return subject_public_key_info < other.subject_public_key_info;
    }

    bool operator==(const RouterKeyRecord& other) const {
        return asn == other.asn && ski == other.ski &&
               subject_public_key_info == other.subject_public_key_info;
    }
};

struct AspaRecord {
    uint32_t customer_asn = 0;
    std::vector<uint32_t> provider_asns;
};

struct AspaKeyLess {
    bool operator()(const AspaRecord& left, const AspaRecord& right) const {
        return left.customer_asn < right.customer_asn;
    }
};

struct RouteTable {
    std::set<PrefixRecord> prefixes;
    std::set<RouterKeyRecord> router_keys;
    std::set<AspaRecord, AspaKeyLess> aspas;

    bool empty() const {
        return prefixes.empty() && router_keys.empty() && aspas.empty();
    }

    void clear() {
        prefixes.clear();
        router_keys.clear();
        aspas.clear();
    }
};

struct Timers {
    uint32_t refresh_interval = 3600;
    uint32_t retry_interval = 600;
    uint32_t expire_interval = 7200;
};

inline constexpr uint32_t kRefreshMinimum = 1;
inline constexpr uint32_t kRefreshMaximum = 86400;
inline constexpr uint32_t kRetryMinimum = 1;
inline constexpr uint32_t kRetryMaximum = 7200;
inline constexpr uint32_t kExpireMinimum = 600;
inline constexpr uint32_t kExpireMaximum = 172800;

inline bool valid_timers(const Timers& timers) {
    return timers.refresh_interval >= kRefreshMinimum &&
           timers.refresh_interval <= kRefreshMaximum &&
           timers.retry_interval >= kRetryMinimum &&
           timers.retry_interval <= kRetryMaximum &&
           timers.expire_interval >= kExpireMinimum &&
           timers.expire_interval <= kExpireMaximum;
}

inline uint32_t serial_add(uint32_t serial, uint32_t increment) {
    return serial + increment;
}

inline bool serial_is_ahead(uint32_t current_serial, uint32_t candidate_serial) {
    const uint32_t delta = candidate_serial - current_serial;
    return delta != 0 && delta < 0x80000000U;
}

inline bool serial_is_at_or_after(uint32_t current_serial, uint32_t candidate_serial) {
    return current_serial == candidate_serial || serial_is_ahead(current_serial, candidate_serial);
}

bool is_valid_utf8(const std::string& text);

struct CodecOptions {
    uint32_t max_frame_bytes = kDefaultMaxFrameBytes;
};

struct ParseResult {
    bool ok = false;
    Pdu pdu;
    ProtocolError error;
};

ParseResult parse_pdu(const uint8_t* data, size_t size, const CodecOptions& options = {});
ParseResult parse_pdu(const std::vector<uint8_t>& data, const CodecOptions& options = {});
std::optional<ProtocolError> validate_pdu(const Pdu& pdu);

struct EncodeResult {
    bool ok = false;
    std::vector<uint8_t> bytes;
    ProtocolError error;
};

EncodeResult encode_pdu_result(const Pdu& pdu);
std::vector<uint8_t> encode_pdu(const Pdu& pdu);

struct DecodeOutcome {
    enum class Status { NeedMore, Frame, Error };
    Status status = Status::NeedMore;
    Pdu pdu;
    ProtocolError error;
};

class StreamDecoder {
public:
    explicit StreamDecoder(uint32_t max_frame_bytes = kDefaultMaxFrameBytes);

    void push(const uint8_t* data, size_t size);
    void push(const std::vector<uint8_t>& data);
    DecodeOutcome poll();
    void reset();

    size_t buffered_bytes() const noexcept;
    bool failed() const noexcept;

private:
    std::vector<uint8_t> buffer_;
    uint32_t max_frame_bytes_;
    bool failed_ = false;
};

struct SessionOptions {
    ProtocolVersion preferred_version = ProtocolVersion::V2;
    uint32_t max_frame_bytes = kDefaultMaxFrameBytes;
};

enum class SessionState {
    Idle,
    AwaitingCacheResponse,
    ReceivingBatch,
    Failed,
};

struct HandleResult {
    bool ok = true;
    bool batch_committed = false;
    bool reset_requested = false;
    bool notification = false;
    size_t staged_operations = 0;
    std::optional<ProtocolError> error;
};

class SessionMachine {
public:
    explicit SessionMachine(const SessionOptions& options = {});

    std::vector<uint8_t> begin_full_sync(ProtocolVersion version = ProtocolVersion::V2);
    std::vector<uint8_t> begin_serial_query();
    HandleResult handle_pdu(const Pdu& pdu);
    HandleResult push_bytes(const uint8_t* data, size_t size);
    HandleResult push_bytes(const std::vector<uint8_t>& data);

    std::vector<uint8_t> drain_outbound();
    const std::vector<std::vector<uint8_t>>& outbound_messages() const noexcept;

    const RouteTable& active_table() const noexcept { return active_table_; }
    SessionState state() const noexcept { return state_; }
    bool version_negotiated() const noexcept { return version_negotiated_; }
    std::optional<ProtocolVersion> negotiated_version() const;
    bool session_bound() const noexcept { return session_bound_; }
    uint16_t session_id() const noexcept { return session_id_; }
    bool has_serial() const noexcept { return has_serial_; }
    uint32_t serial() const noexcept { return serial_; }
    uint32_t notified_serial() const noexcept { return notified_serial_; }
    size_t staged_operation_count() const noexcept { return staged_operations_.size(); }

    void set_now(uint64_t now_seconds);
    void tick();
    uint64_t now() const noexcept { return now_seconds_; }
    bool stale() const noexcept { return stale_; }
    const Timers& timers() const noexcept { return timers_; }
    uint64_t expires_at() const noexcept { return expires_at_; }

    void discard_batch();
    void reset();

private:
    SessionOptions options_;
    StreamDecoder decoder_;
    std::vector<std::vector<uint8_t>> outbound_;

    RouteTable active_table_;
    std::optional<RouteTable> staging_table_;
    std::vector<Pdu> staged_operations_;

    SessionState state_ = SessionState::Idle;
    uint8_t offered_version_ = static_cast<uint8_t>(ProtocolVersion::V2);
    bool version_negotiated_ = false;
    ProtocolVersion negotiated_version_ = ProtocolVersion::V2;
    bool session_bound_ = false;
    uint16_t session_id_ = 0;

    bool has_serial_ = false;
    uint32_t serial_ = 0;
    uint32_t notified_serial_ = 0;

    bool pending_full_sync_ = true;
    bool batch_is_full_sync_ = true;

    uint64_t now_seconds_ = 0;
    Timers timers_;
    uint64_t expires_at_ = 0;
    uint64_t next_refresh_at_ = 0;
    bool stale_ = false;

    void queue_outbound(std::vector<uint8_t> message);
    void queue_forced_reset();
    ProtocolError make_error(DiagnosticCode code, WireErrorCode wire, std::string message,
                             size_t offset = 0, std::optional<PduType> type = std::nullopt) const;
    HandleResult fail(ProtocolError error);
    HandleResult handle_serial_notify(const Pdu& pdu);
    HandleResult handle_cache_response(const Pdu& pdu);
    HandleResult handle_record(const Pdu& pdu);
    HandleResult handle_end_of_data(const Pdu& pdu);
    HandleResult handle_cache_reset(const Pdu& pdu);
    HandleResult handle_error_report(const Pdu& pdu);
    void begin_batch(bool full_sync);
    void rollback_batch();
    void commit_batch(const Pdu& end_pdu, size_t operation_count);
    bool check_negotiated_version(const Pdu& pdu, ProtocolError& error) const;
    bool check_batch_binding(const Pdu& pdu, ProtocolError& error) const;
};

} // namespace rpki_rtr

#endif
