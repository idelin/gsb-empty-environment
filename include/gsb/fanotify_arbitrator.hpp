#ifndef GSB_FANOTIFY_ARBITRATOR_HPP
#define GSB_FANOTIFY_ARBITRATOR_HPP

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <tuple>
#include <utility>
#include <vector>

namespace gsb::fanotify {

using byte_t = std::uint8_t;
using u8 = std::uint8_t;
using u16 = std::uint16_t;
using u32 = std::uint32_t;
using u64 = std::uint64_t;
using i32 = std::int32_t;

constexpr u8 FANOTIFY_METADATA_VERSION = 3;
constexpr std::size_t FANOTIFY_METADATA_WIRE_SIZE = 24;
constexpr std::size_t FANOTIFY_INFO_HEADER_SIZE = 4;
constexpr std::size_t FANOTIFY_FID_FIXED_SIZE = 12;
constexpr std::size_t FILE_HANDLE_HEADER_SIZE = 8;

constexpr u32 FAN_NOFD = 0xffffffffu;
constexpr i32 FAN_NOFD_SIGNED = -1;

constexpr u64 FAN_ACCESS = 0x00000001ULL;
constexpr u64 FAN_MODIFY = 0x00000002ULL;
constexpr u64 FAN_OPEN = 0x00000020ULL;
constexpr u64 FAN_OPEN_EXEC = 0x00001000ULL;
constexpr u64 FAN_Q_OVERFLOW = 0x00004000ULL;
constexpr u64 FAN_OPEN_PERM = 0x00010000ULL;
constexpr u64 FAN_ACCESS_PERM = 0x00020000ULL;
constexpr u64 FAN_OPEN_EXEC_PERM = 0x00040000ULL;
constexpr u64 FAN_ONDIR = 0x40000000ULL;

constexpr u64 kPermissionEventMask =
    FAN_OPEN_PERM | FAN_ACCESS_PERM | FAN_OPEN_EXEC_PERM;

constexpr u8 FAN_EVENT_INFO_TYPE_FID = 1;
constexpr u8 FAN_EVENT_INFO_TYPE_DFID_NAME = 2;
constexpr u8 FAN_EVENT_INFO_TYPE_DFID = 3;
constexpr u8 FAN_EVENT_INFO_TYPE_PIDFD = 4;
constexpr u8 FAN_EVENT_INFO_TYPE_ERROR = 5;

constexpr u32 FAN_MARK_ADD = 0x00000001u;
constexpr u32 FAN_MARK_REMOVE = 0x00000002u;
constexpr u32 FAN_MARK_MOUNT = 0x00000010u;
constexpr u32 FAN_MARK_IGNORED_MASK = 0x00000020u;
constexpr u32 FAN_MARK_IGNORED_SURV_MODIFY = 0x00000040u;
constexpr u32 FAN_MARK_FILESYSTEM = 0x00000100u;

constexpr u32 FAN_ALLOW = 0x01u;
constexpr u32 FAN_DENY = 0x02u;
constexpr u32 FAN_AUDIT = 0x10u;
constexpr u32 kValidResponseBits = FAN_ALLOW | FAN_DENY | FAN_AUDIT;

inline u16 readLe16(const byte_t* p) {
    return static_cast<u16>(static_cast<u16>(p[0]) |
                            static_cast<u16>(p[1]) << 8);
}

inline u32 readLe32(const byte_t* p) {
    return static_cast<u32>(p[0]) | (static_cast<u32>(p[1]) << 8) |
           (static_cast<u32>(p[2]) << 16) |
           (static_cast<u32>(p[3]) << 24);
}

inline u64 readLe64(const byte_t* p) {
    u64 value = 0;
    for (int i = 0; i < 8; ++i) {
        value |= static_cast<u64>(p[i]) << (8 * i);
    }
    return value;
}

inline void writeLe16(std::vector<byte_t>& out, u16 value) {
    out.push_back(static_cast<byte_t>(value & 0xffu));
    out.push_back(static_cast<byte_t>((value >> 8) & 0xffu));
}

inline void writeLe32(std::vector<byte_t>& out, u32 value) {
    for (int i = 0; i < 4; ++i) {
        out.push_back(static_cast<byte_t>((value >> (8 * i)) & 0xffu));
    }
}

inline void writeLe64(std::vector<byte_t>& out, u64 value) {
    for (int i = 0; i < 8; ++i) {
        out.push_back(static_cast<byte_t>((value >> (8 * i)) & 0xffULL));
    }
}

inline void writeLe32(std::array<byte_t, 8>& out, std::size_t offset, u32 value) {
    for (int i = 0; i < 4; ++i) {
        out[offset + static_cast<std::size_t>(i)] =
            static_cast<byte_t>((value >> (8 * i)) & 0xffu);
    }
}

enum class ParseErrorCode {
    Ok = 0,
    TruncatedMetadata,
    BadVersion,
    MetadataLengthTooSmall,
    MetadataLengthMismatch,
    MetadataLengthExceedsEvent,
    EventLengthTooSmall,
    EventLengthExceedsBuffer,
    ExtensionHeaderTruncated,
    ExtensionLengthTooSmall,
    ExtensionLengthExceedsEvent,
    FidHeaderTruncated,
    FileHandleHeaderTruncated,
    FileHandleLengthOutOfRange,
    DfidNameNotTerminated,
    DfidNameTrailingBytes,
    ExtensionTrailingBytes,
    Unknown
};

struct ParseError {
    ParseErrorCode code = ParseErrorCode::Ok;
    std::size_t offset = 0;
    std::string message;
};

const char* parseErrorCodeName(ParseErrorCode code);

struct WireMetadata {
    u32 event_len = 0;
    u8 version = 0;
    u8 reserved = 0;
    u16 metadata_len = 0;
    u64 mask = 0;
    i32 fd = FAN_NOFD_SIGNED;
    i32 pid = 0;
};

struct FidRecord {
    u8 info_type = 0;
    u16 record_length = 0;
    i32 fsid_first = 0;
    i32 fsid_second = 0;
    u32 handle_bytes = 0;
    u32 handle_type = 0;
    std::vector<byte_t> opaque_handle;
    std::string name;
    bool has_name = false;
};

struct ExtensionRecord {
    u8 info_type = 0;
    u8 padding = 0;
    u16 length = 0;
    std::vector<byte_t> raw;
    std::optional<FidRecord> fid;
};

struct ParsedEvent {
    std::size_t raw_offset = 0;
    std::size_t total_length = 0;
    WireMetadata metadata;
    std::vector<ExtensionRecord> extensions;
    std::vector<FidRecord> fids;
};

class EventStreamParser {
public:
    EventStreamParser(const byte_t* data, std::size_t size);
    explicit EventStreamParser(const std::vector<byte_t>& buffer);

    bool next(ParsedEvent& event, ParseError& error);

    std::size_t offset() const noexcept;
    bool atEnd() const noexcept;

private:
    const byte_t* data_;
    std::size_t size_;
    std::size_t offset_ = 0;
};

struct ResponseMessage {
    u64 ticket = 0;
    i32 event_fd = FAN_NOFD_SIGNED;
    u32 response_mask = 0;
    u64 sequence = 0;

    std::array<byte_t, 8> encodeFanotifyResponse() const;
};

class IResponseSink {
public:
    virtual ~IResponseSink() = default;
    virtual void onResponse(const ResponseMessage& message) = 0;
};

class VectorResponseSink final : public IResponseSink {
public:
    void onResponse(const ResponseMessage& message) override;

    std::vector<ResponseMessage> messages;
    std::vector<std::array<byte_t, 8>> encoded;
};

class Clock {
public:
    virtual ~Clock() = default;
    virtual u64 nowMillis() const = 0;
};

class SystemClock final : public Clock {
public:
    u64 nowMillis() const override;
};

class ManualClock final : public Clock {
public:
    explicit ManualClock(u64 start_millis = 0);
    u64 nowMillis() const override;
    void set(u64 millis);
    void advance(u64 delta_millis);

private:
    u64 now_millis_;
};

struct FileKey {
    u64 namespace_id = 0;
    u64 mount_id = 0;
    u64 fsid = 0;
    u64 inode = 0;

    bool operator==(const FileKey& other) const;
    bool operator<(const FileKey& other) const;
};

struct FileIdentity {
    FileKey key;
    u64 generation = 1;
    std::string path;
};

class IdentityTable {
public:
    void registerIdentity(const FileIdentity& identity);
    void registerDescriptor(i32 event_fd, const FileIdentity& identity);
    void registerFid(const FidRecord& fid, const FileIdentity& identity);

    bool resolve(const ParsedEvent& event, FileIdentity& out);

    u64 currentGeneration(const FileIdentity& identity) const;
    void setGeneration(const FileKey& key, u64 generation);
    void bumpGeneration(const FileKey& key);
    bool matchesGeneration(const FileIdentity& identity) const;

private:
    static std::vector<byte_t> fidLookupKey(const FidRecord& fid);
    static u64 fnv1a64(const std::vector<byte_t>& bytes);
    FileIdentity synthesize(const ParsedEvent& event) const;

    mutable std::mutex mutex_;
    std::map<i32, FileIdentity> by_fd_;
    std::map<std::vector<byte_t>, FileIdentity> by_fid_;
    std::map<FileKey, FileIdentity> by_key_;
    std::map<FileKey, u64> generations_;
};

enum class MarkScope {
    Mount,
    Filesystem,
    File
};

struct IgnoreRule {
    u64 id = 0;
    MarkScope scope = MarkScope::File;
    u64 namespace_id = 0;
    u64 mount_id = 0;
    u64 fsid = 0;
    u64 inode = 0;
    u64 ignored_mask = 0;
    bool survive_modify = false;
    bool active = true;
    std::string label;
};

class IgnoreRegistry {
public:
    u64 addMountIgnore(u64 namespace_id, u64 mount_id, u64 ignored_mask,
                       bool survive_modify = false, std::string label = {});
    u64 addFilesystemIgnore(u64 namespace_id, u64 fsid, u64 ignored_mask,
                            bool survive_modify = false, std::string label = {});
    u64 addFileIgnore(u64 namespace_id, u64 mount_id, u64 fsid, u64 inode,
                      u64 ignored_mask, bool survive_modify = false,
                      std::string label = {});

    bool removeRule(u64 rule_id);
    std::vector<u64> clearNonPersistentForFile(const FileKey& key);

    u64 effectiveMask(const FileIdentity& identity) const;
    bool isIgnored(u64 event_mask, const FileIdentity& identity) const;
    std::vector<IgnoreRule> rules() const;

private:
    bool matches(const IgnoreRule& rule, const FileIdentity& identity) const;

    mutable std::mutex mutex_;
    u64 next_rule_id_ = 1;
    std::vector<IgnoreRule> rules_;
};

struct MountBinding {
    u64 namespace_id = 0;
    u64 mount_id = 0;
    u64 fsid = 0;
    std::string path;
};

enum class MountRegistrationResult {
    Added,
    AlreadyBound,
    ConflictingBinding
};

class MountNamespaceRegistry {
public:
    MountRegistrationResult registerMount(const MountBinding& binding);
    std::optional<MountBinding> find(u64 namespace_id, u64 mount_id) const;
    bool validateIdentity(const FileIdentity& identity, std::string& error) const;

private:
    mutable std::mutex mutex_;
    std::map<std::pair<u64, u64>, MountBinding> bindings_;
};

enum class SelfPidAction {
    Deny,
    Allow,
    Ignore
};

struct ArbitratorConfig {
    u32 daemon_pid = 0;
    bool enforce_self_reentry_guard = true;
    SelfPidAction self_pid_action = SelfPidAction::Deny;
    std::size_t max_pending = 256;
    u64 hard_timeout_ms = 5000;
    bool enforce_generation_check = true;
    bool fail_closed_on_identity_error = true;
};

enum class EventState {
    Pending,
    Allowed,
    Denied,
    FailedClosed,
    Ignored
};

struct EventRecord {
    u64 ticket = 0;
    FileIdentity identity;
    u32 pid = 0;
    u64 mask = 0;
    i32 kernel_fd = FAN_NOFD_SIGNED;
    u64 created_at_ms = 0;
    u64 deadline_ms = 0;
    EventState state = EventState::Pending;
    u32 verdict_mask = 0;
    std::string reason;
    u64 settled_at_ms = 0;
    u64 response_sequence = 0;
};

using PendingEvent = EventRecord;

struct EventHandle {
    u64 ticket = 0;
    i32 kernel_fd = FAN_NOFD_SIGNED;
    u64 generation = 0;
};

EventHandle eventHandle(const EventRecord& record);

struct Verdict {
    u32 mask = 0;
    std::string reason;

    static Verdict allow(std::string reason = "policy-allow", bool audit = false);
    static Verdict deny(std::string reason = "policy-deny", bool audit = false);
    static Verdict deferred();

    bool isDeferred() const;
    bool isValidTerminal() const;
};

using PolicyCallback = std::function<Verdict(const EventRecord&)>;

enum class AuditKind {
    Info,
    ParserError,
    PermissionEventReceived,
    IdentityUnresolved,
    IgnoreMatch,
    SelfReentryShortCircuit,
    QueueOverflow,
    HardTimeout,
    GenerationDrift,
    InvalidVerdict,
    HandleMismatch,
    DuplicateResponse,
    UnknownTicket,
    VerdictAccepted,
    FailClosed,
    IgnoreMaskCleared,
    NamespaceConflict
};

const char* auditKindName(AuditKind kind);

struct AuditEvent {
    u64 sequence = 0;
    u64 timestamp_ms = 0;
    u64 ticket = 0;
    AuditKind kind = AuditKind::Info;
    std::string reason;
    u32 pid = 0;
    u64 mask = 0;
    u32 response_mask = 0;
};

using AuditCallback = std::function<void(const AuditEvent&)>;

enum class SettlementStatus {
    Accepted,
    Duplicate,
    UnknownTicket,
    HandleMismatch,
    GenerationDrift,
    InvalidVerdict
};

const char* settlementStatusName(SettlementStatus status);

struct SettlementResult {
    SettlementStatus status = SettlementStatus::UnknownTicket;
    u64 ticket = 0;
    u32 emitted_mask = 0;
    bool response_sent = false;
    std::string reason;
};

struct ProcessSummary {
    std::size_t parsed_events = 0;
    std::size_t permission_events = 0;
    std::size_t pending_created = 0;
    std::size_t policy_settled = 0;
    std::size_t deferred = 0;
    std::size_t ignored = 0;
    std::size_t self_short_circuited = 0;
    std::size_t queue_overflow_closed = 0;
    std::size_t identity_fail_closed = 0;
    std::size_t fail_closed = 0;
    std::size_t timeouts_expired = 0;
    std::size_t parse_errors = 0;
    std::optional<ParseError> first_parse_error;
    std::vector<u64> tickets;
};

class Arbitrator {
public:
    Arbitrator(ArbitratorConfig config, Clock& clock, IResponseSink& response_sink,
               AuditCallback audit_callback = {});
    explicit Arbitrator(ArbitratorConfig config = {});
    ~Arbitrator();

    Arbitrator(const Arbitrator&) = delete;
    Arbitrator& operator=(const Arbitrator&) = delete;

    void setPolicy(PolicyCallback policy);

    ProcessSummary process(const byte_t* data, std::size_t size);
    ProcessSummary process(const std::vector<byte_t>& buffer);

    SettlementResult respond(u64 ticket, Verdict verdict);
    SettlementResult respond(const EventHandle& handle, Verdict verdict);
    SettlementResult respondWithDescriptor(u64 ticket, i32 descriptor_fd,
                                           u64 generation, Verdict verdict);

    std::size_t expireTimeouts();
    void notifyFileModified(const FileIdentity& identity);

    std::size_t pendingCount() const;
    std::optional<EventRecord> event(u64 ticket) const;
    std::vector<EventRecord> pendingEvents() const;
    std::vector<AuditEvent> auditLog() const;
    std::vector<ResponseMessage> responses() const;

    IdentityTable& identities();
    IgnoreRegistry& ignores();
    MountNamespaceRegistry& namespaces();
    const ArbitratorConfig& config() const;

    static bool isPermissionMask(u64 mask);
    static bool isValidVerdictMask(u32 mask);

private:
    struct OwnedClockTag {};

    void auditLocked(AuditKind kind, u64 ticket, const std::string& reason,
                     u32 pid = 0, u64 mask = 0, u32 response_mask = 0);
    u64 nowLocked() const;
    ProcessSummary processLocked(const byte_t* data, std::size_t size);
    void ingestPermissionLocked(const ParsedEvent& event, ProcessSummary& summary);
    SettlementResult settleLocked(const EventHandle* expected, u64 ticket,
                                  Verdict verdict);
    void emitResponseLocked(EventRecord& record, u32 response_mask,
                            AuditKind audit_kind, const std::string& reason);
    void failClosedLocked(EventRecord& record, const std::string& reason,
                          AuditKind audit_kind);
    std::size_t expireTimeoutsLocked(u64 now_millis);
    u64 nextTicketLocked();

    ArbitratorConfig config_;
    std::unique_ptr<Clock> owned_clock_;
    std::unique_ptr<IResponseSink> owned_sink_;
    Clock& clock_;
    IResponseSink& response_sink_;
    AuditCallback audit_callback_;

    mutable std::recursive_mutex mutex_;
    PolicyCallback policy_;
    IdentityTable identities_;
    IgnoreRegistry ignores_;
    MountNamespaceRegistry namespaces_;

    u64 next_ticket_ = 1;
    u64 audit_sequence_ = 1;
    u64 response_sequence_ = 1;
    std::map<u64, EventRecord> records_;
    std::vector<ResponseMessage> response_history_;
    std::vector<AuditEvent> audit_log_;
};

} // namespace gsb::fanotify

#endif
