#include "gsb/fanotify_arbitrator.hpp"

#include <chrono>
#include <cstdio>
#include <limits>
#include <sstream>
#include <utility>

namespace gsb::fanotify {

namespace {

ParseError makeError(ParseErrorCode code, std::size_t offset, std::string message) {
    return ParseError{code, offset, std::move(message)};
}

std::string hexU32(u32 value) {
    char buffer[16];
    std::snprintf(buffer, sizeof(buffer), "0x%08x", static_cast<unsigned>(value));
    return buffer;
}

bool parseFidExtension(const byte_t* record, std::size_t record_size, u8 info_type,
                       FidRecord& fid, ParseError& error) {
    fid.info_type = info_type;
    fid.record_length = static_cast<u16>(record_size);

    if (record_size < FANOTIFY_FID_FIXED_SIZE + FILE_HANDLE_HEADER_SIZE) {
        error = makeError(ParseErrorCode::FidHeaderTruncated, 0,
                          "FID record is shorter than fsid plus file_handle header");
        return false;
    }

    fid.fsid_first = static_cast<i32>(readLe32(record + 4));
    fid.fsid_second = static_cast<i32>(readLe32(record + 8));
    fid.handle_bytes = readLe32(record + FANOTIFY_FID_FIXED_SIZE);
    fid.handle_type = readLe32(record + FANOTIFY_FID_FIXED_SIZE + 4);

    const std::size_t handle_offset =
        FANOTIFY_FID_FIXED_SIZE + FILE_HANDLE_HEADER_SIZE;
    const u64 required_size =
        static_cast<u64>(handle_offset) + static_cast<u64>(fid.handle_bytes);
    if (required_size > record_size) {
        error = makeError(ParseErrorCode::FileHandleLengthOutOfRange, 0,
                          "declared file_handle bytes exceed FID record boundary");
        return false;
    }

    fid.opaque_handle.assign(record + handle_offset,
                             record + static_cast<std::size_t>(required_size));
    const std::size_t name_offset = static_cast<std::size_t>(required_size);

    if (info_type == FAN_EVENT_INFO_TYPE_DFID_NAME) {
        if (name_offset >= record_size) {
            error = makeError(ParseErrorCode::DfidNameNotTerminated, 0,
                              "DFID_NAME record has no directory entry name");
            return false;
        }

        std::size_t nul_offset = name_offset;
        while (nul_offset < record_size && record[nul_offset] != 0) {
            ++nul_offset;
        }
        if (nul_offset == record_size) {
            error = makeError(ParseErrorCode::DfidNameNotTerminated, 0,
                              "DFID_NAME is not NUL terminated inside record");
            return false;
        }

        fid.name.assign(reinterpret_cast<const char*>(record + name_offset),
                        nul_offset - name_offset);
        fid.has_name = true;
        if (nul_offset + 1U != record_size) {
            error = makeError(ParseErrorCode::DfidNameTrailingBytes, 0,
                              "DFID_NAME has bytes after its NUL terminator");
            return false;
        }
    } else if (name_offset != record_size) {
        error = makeError(ParseErrorCode::ExtensionTrailingBytes, 0,
                          "FID/DFID record contains trailing bytes after file_handle");
        return false;
    }

    return true;
}

} // namespace

const char* parseErrorCodeName(ParseErrorCode code) {
    switch (code) {
    case ParseErrorCode::Ok: return "Ok";
    case ParseErrorCode::TruncatedMetadata: return "TruncatedMetadata";
    case ParseErrorCode::BadVersion: return "BadVersion";
    case ParseErrorCode::MetadataLengthTooSmall: return "MetadataLengthTooSmall";
    case ParseErrorCode::MetadataLengthMismatch: return "MetadataLengthMismatch";
    case ParseErrorCode::MetadataLengthExceedsEvent:
        return "MetadataLengthExceedsEvent";
    case ParseErrorCode::EventLengthTooSmall: return "EventLengthTooSmall";
    case ParseErrorCode::EventLengthExceedsBuffer:
        return "EventLengthExceedsBuffer";
    case ParseErrorCode::ExtensionHeaderTruncated:
        return "ExtensionHeaderTruncated";
    case ParseErrorCode::ExtensionLengthTooSmall: return "ExtensionLengthTooSmall";
    case ParseErrorCode::ExtensionLengthExceedsEvent:
        return "ExtensionLengthExceedsEvent";
    case ParseErrorCode::FidHeaderTruncated: return "FidHeaderTruncated";
    case ParseErrorCode::FileHandleHeaderTruncated:
        return "FileHandleHeaderTruncated";
    case ParseErrorCode::FileHandleLengthOutOfRange:
        return "FileHandleLengthOutOfRange";
    case ParseErrorCode::DfidNameNotTerminated: return "DfidNameNotTerminated";
    case ParseErrorCode::DfidNameTrailingBytes: return "DfidNameTrailingBytes";
    case ParseErrorCode::ExtensionTrailingBytes: return "ExtensionTrailingBytes";
    case ParseErrorCode::Unknown: return "Unknown";
    }
    return "Unknown";
}

EventStreamParser::EventStreamParser(const byte_t* data, std::size_t size)
    : data_(data), size_(size) {}

EventStreamParser::EventStreamParser(const std::vector<byte_t>& buffer)
    : data_(buffer.data()), size_(buffer.size()) {}

bool EventStreamParser::next(ParsedEvent& event, ParseError& error) {
    error = ParseError{};

    if (offset_ >= size_) {
        return false;
    }

    const std::size_t start = offset_;
    if (size_ - start < FANOTIFY_METADATA_WIRE_SIZE) {
        error = makeError(ParseErrorCode::TruncatedMetadata, start,
                          "buffer ends before fanotify_event_metadata");
        return false;
    }

    const byte_t* metadata = data_ + start;
    const u32 event_len = readLe32(metadata);
    const u8 version = metadata[4];
    const u16 metadata_len = readLe16(metadata + 6);

    WireMetadata wire;
    wire.event_len = event_len;
    wire.version = version;
    wire.reserved = metadata[5];
    wire.metadata_len = metadata_len;
    wire.mask = readLe64(metadata + 8);
    wire.fd = static_cast<i32>(readLe32(metadata + 16));
    wire.pid = static_cast<i32>(readLe32(metadata + 20));

    if (version != FANOTIFY_METADATA_VERSION) {
        error = makeError(ParseErrorCode::BadVersion, start,
                          "unsupported fanotify metadata version " +
                              std::to_string(static_cast<unsigned>(version)));
        return false;
    }
    if (metadata_len < FANOTIFY_METADATA_WIRE_SIZE) {
        error = makeError(ParseErrorCode::MetadataLengthTooSmall, start + 6,
                          "metadata_len is smaller than fixed metadata size");
        return false;
    }
    if (event_len < FANOTIFY_METADATA_WIRE_SIZE) {
        error = makeError(ParseErrorCode::EventLengthTooSmall, start,
                          "event_len is smaller than fixed metadata size");
        return false;
    }
    if (static_cast<u64>(event_len) > static_cast<u64>(size_ - start)) {
        error = makeError(ParseErrorCode::EventLengthExceedsBuffer, start,
                          "event_len claims more bytes than remain in buffer");
        return false;
    }
    if (metadata_len > event_len) {
        error = makeError(ParseErrorCode::MetadataLengthExceedsEvent, start + 6,
                          "metadata_len exceeds event_len");
        return false;
    }
    if (metadata_len != FANOTIFY_METADATA_WIRE_SIZE) {
        error = makeError(ParseErrorCode::MetadataLengthMismatch, start + 6,
                          "version 3 metadata_len must be 24 bytes");
        return false;
    }

    ParsedEvent parsed;
    parsed.raw_offset = start;
    parsed.total_length = event_len;
    parsed.metadata = wire;

    const std::size_t extension_start = start + metadata_len;
    const std::size_t extension_end = start + event_len;
    std::size_t position = extension_start;

    while (position < extension_end) {
        const std::size_t remaining_event = extension_end - position;
        if (remaining_event < FANOTIFY_INFO_HEADER_SIZE) {
            error = makeError(ParseErrorCode::ExtensionHeaderTruncated, position,
                              "fewer than four bytes remain for info header");
            return false;
        }

        const byte_t* header = data_ + position;
        const u8 info_type = header[0];
        const u8 padding = header[1];
        const u16 record_len = readLe16(header + 2);

        if (record_len < FANOTIFY_INFO_HEADER_SIZE) {
            error = makeError(ParseErrorCode::ExtensionLengthTooSmall, position + 2,
                              "info record length is smaller than its header");
            return false;
        }
        if (static_cast<std::size_t>(record_len) > remaining_event) {
            error = makeError(ParseErrorCode::ExtensionLengthExceedsEvent,
                              position + 2,
                              "info record length crosses event boundary");
            return false;
        }

        ExtensionRecord record;
        record.info_type = info_type;
        record.padding = padding;
        record.length = record_len;
        record.raw.assign(data_ + position, data_ + position + record_len);

        if (info_type == FAN_EVENT_INFO_TYPE_FID ||
            info_type == FAN_EVENT_INFO_TYPE_DFID ||
            info_type == FAN_EVENT_INFO_TYPE_DFID_NAME) {
            FidRecord fid;
            ParseError fid_error;
            if (!parseFidExtension(data_ + position, record_len, info_type, fid,
                                   fid_error)) {
                fid_error.offset += position;
                error = std::move(fid_error);
                return false;
            }
            record.fid = fid;
            parsed.fids.push_back(std::move(fid));
        }

        parsed.extensions.push_back(std::move(record));
        position += record_len;
    }

    if (position != extension_end) {
        error = makeError(ParseErrorCode::ExtensionLengthExceedsEvent, position,
                          "extension walk did not consume exactly the event");
        return false;
    }

    event = std::move(parsed);
    offset_ = extension_end;
    return true;
}

std::size_t EventStreamParser::offset() const noexcept {
    return offset_;
}

bool EventStreamParser::atEnd() const noexcept {
    return offset_ >= size_;
}

std::array<byte_t, 8> ResponseMessage::encodeFanotifyResponse() const {
    std::array<byte_t, 8> encoded{};
    writeLe32(encoded, 0, static_cast<u32>(event_fd));
    writeLe32(encoded, 4, response_mask);
    return encoded;
}

void VectorResponseSink::onResponse(const ResponseMessage& message) {
    messages.push_back(message);
    encoded.push_back(message.encodeFanotifyResponse());
}

u64 SystemClock::nowMillis() const {
    const auto now = std::chrono::steady_clock::now().time_since_epoch();
    return static_cast<u64>(
        std::chrono::duration_cast<std::chrono::milliseconds>(now).count());
}

ManualClock::ManualClock(u64 start_millis) : now_millis_(start_millis) {}

u64 ManualClock::nowMillis() const {
    return now_millis_;
}

void ManualClock::set(u64 millis) {
    now_millis_ = millis;
}

void ManualClock::advance(u64 delta_millis) {
    now_millis_ += delta_millis;
}

bool FileKey::operator==(const FileKey& other) const {
    return std::tie(namespace_id, mount_id, fsid, inode) ==
           std::tie(other.namespace_id, other.mount_id, other.fsid, other.inode);
}

bool FileKey::operator<(const FileKey& other) const {
    return std::tie(namespace_id, mount_id, fsid, inode) <
           std::tie(other.namespace_id, other.mount_id, other.fsid, other.inode);
}

void IdentityTable::registerIdentity(const FileIdentity& identity) {
    std::lock_guard<std::mutex> lock(mutex_);
    by_key_[identity.key] = identity;
    generations_[identity.key] = identity.generation;
}

void IdentityTable::registerDescriptor(i32 event_fd, const FileIdentity& identity) {
    std::lock_guard<std::mutex> lock(mutex_);
    by_fd_[event_fd] = identity;
    by_key_[identity.key] = identity;
    generations_[identity.key] = identity.generation;
}

std::vector<byte_t> IdentityTable::fidLookupKey(const FidRecord& fid) {
    std::vector<byte_t> key;
    key.reserve(9 + fid.opaque_handle.size());
    key.push_back(fid.info_type);
    writeLe32(key, static_cast<u32>(fid.fsid_first));
    writeLe32(key, static_cast<u32>(fid.fsid_second));
    writeLe32(key, fid.handle_bytes);
    key.insert(key.end(), fid.opaque_handle.begin(), fid.opaque_handle.end());
    return key;
}

void IdentityTable::registerFid(const FidRecord& fid, const FileIdentity& identity) {
    const std::vector<byte_t> key = fidLookupKey(fid);
    std::lock_guard<std::mutex> lock(mutex_);
    by_fid_[key] = identity;
    by_key_[identity.key] = identity;
    generations_[identity.key] = identity.generation;
}

u64 IdentityTable::fnv1a64(const std::vector<byte_t>& bytes) {
    u64 hash = 1469598103934665603ULL;
    for (byte_t value : bytes) {
        hash ^= static_cast<u64>(value);
        hash *= 1099511628211ULL;
    }
    return hash;
}

FileIdentity IdentityTable::synthesize(const ParsedEvent& event) const {
    FileIdentity identity;
    identity.generation = 1;

    if (!event.fids.empty()) {
        const FidRecord& fid = event.fids.front();
        identity.key.fsid =
            (static_cast<u64>(static_cast<u32>(fid.fsid_first)) << 32) |
            static_cast<u32>(fid.fsid_second);
        identity.key.inode = fnv1a64(fid.opaque_handle);
        if (identity.key.inode == 0) {
            identity.key.inode = fnv1a64(fidLookupKey(fid));
        }
        identity.path = fid.name;
        return identity;
    }

    if (event.metadata.fd != FAN_NOFD_SIGNED) {
        identity.key.mount_id = static_cast<u64>(static_cast<u32>(event.metadata.fd));
        identity.key.inode = identity.key.mount_id;
    }
    return identity;
}

bool IdentityTable::resolve(const ParsedEvent& event, FileIdentity& out) {
    std::lock_guard<std::mutex> lock(mutex_);

    for (const FidRecord& fid : event.fids) {
        const std::vector<byte_t> key = fidLookupKey(fid);
        auto found = by_fid_.find(key);
        if (found != by_fid_.end()) {
            out = found->second;
            if (generations_.find(out.key) == generations_.end()) {
                generations_[out.key] = out.generation;
            }
            return true;
        }
    }

    if (event.metadata.fd != FAN_NOFD_SIGNED) {
        auto found = by_fd_.find(event.metadata.fd);
        if (found != by_fd_.end()) {
            out = found->second;
            if (generations_.find(out.key) == generations_.end()) {
                generations_[out.key] = out.generation;
            }
            return true;
        }
    }

    FileIdentity synthesized = synthesize(event);
    const bool has_identity =
        !event.fids.empty() || event.metadata.fd != FAN_NOFD_SIGNED;
    if (!has_identity) {
        return false;
    }

    out = synthesized;
    by_key_[out.key] = out;
    if (generations_.find(out.key) == generations_.end()) {
        generations_[out.key] = out.generation;
    }
    return true;
}

u64 IdentityTable::currentGeneration(const FileIdentity& identity) const {
    std::lock_guard<std::mutex> lock(mutex_);
    auto found = generations_.find(identity.key);
    return found == generations_.end() ? identity.generation : found->second;
}

void IdentityTable::setGeneration(const FileKey& key, u64 generation) {
    std::lock_guard<std::mutex> lock(mutex_);
    generations_[key] = generation;
}

void IdentityTable::bumpGeneration(const FileKey& key) {
    std::lock_guard<std::mutex> lock(mutex_);
    auto found = generations_.find(key);
    const u64 next = found == generations_.end() ? 1 : found->second + 1;
    generations_[key] = next;
}

bool IdentityTable::matchesGeneration(const FileIdentity& identity) const {
    std::lock_guard<std::mutex> lock(mutex_);
    auto found = generations_.find(identity.key);
    return found == generations_.end() || found->second == identity.generation;
}

u64 IgnoreRegistry::addMountIgnore(u64 namespace_id, u64 mount_id, u64 ignored_mask,
                                  bool survive_modify, std::string label) {
    std::lock_guard<std::mutex> lock(mutex_);
    IgnoreRule rule;
    rule.id = next_rule_id_++;
    rule.scope = MarkScope::Mount;
    rule.namespace_id = namespace_id;
    rule.mount_id = mount_id;
    rule.ignored_mask = ignored_mask;
    rule.survive_modify = survive_modify;
    rule.label = std::move(label);
    rules_.push_back(std::move(rule));
    return rules_.back().id;
}

u64 IgnoreRegistry::addFilesystemIgnore(u64 namespace_id, u64 fsid, u64 ignored_mask,
                                        bool survive_modify, std::string label) {
    std::lock_guard<std::mutex> lock(mutex_);
    IgnoreRule rule;
    rule.id = next_rule_id_++;
    rule.scope = MarkScope::Filesystem;
    rule.namespace_id = namespace_id;
    rule.fsid = fsid;
    rule.ignored_mask = ignored_mask;
    rule.survive_modify = survive_modify;
    rule.label = std::move(label);
    rules_.push_back(std::move(rule));
    return rules_.back().id;
}

u64 IgnoreRegistry::addFileIgnore(u64 namespace_id, u64 mount_id, u64 fsid, u64 inode,
                                  u64 ignored_mask, bool survive_modify,
                                  std::string label) {
    std::lock_guard<std::mutex> lock(mutex_);
    IgnoreRule rule;
    rule.id = next_rule_id_++;
    rule.scope = MarkScope::File;
    rule.namespace_id = namespace_id;
    rule.mount_id = mount_id;
    rule.fsid = fsid;
    rule.inode = inode;
    rule.ignored_mask = ignored_mask;
    rule.survive_modify = survive_modify;
    rule.label = std::move(label);
    rules_.push_back(std::move(rule));
    return rules_.back().id;
}

bool IgnoreRegistry::removeRule(u64 rule_id) {
    std::lock_guard<std::mutex> lock(mutex_);
    auto it = std::find_if(rules_.begin(), rules_.end(),
                           [rule_id](const IgnoreRule& rule) { return rule.id == rule_id; });
    if (it == rules_.end()) {
        return false;
    }
    rules_.erase(it);
    return true;
}

std::vector<u64> IgnoreRegistry::clearNonPersistentForFile(const FileKey& key) {
    std::vector<u64> cleared;
    std::lock_guard<std::mutex> lock(mutex_);
    for (IgnoreRule& rule : rules_) {
        if (!rule.active || rule.scope != MarkScope::File || rule.survive_modify) {
            continue;
        }
        if (rule.namespace_id == key.namespace_id && rule.mount_id == key.mount_id &&
            rule.fsid == key.fsid && rule.inode == key.inode) {
            rule.active = false;
            cleared.push_back(rule.id);
        }
    }
    return cleared;
}

bool IgnoreRegistry::matches(const IgnoreRule& rule, const FileIdentity& identity) const {
    if (!rule.active || rule.namespace_id != identity.key.namespace_id) {
        return false;
    }
    switch (rule.scope) {
    case MarkScope::Mount:
        return rule.mount_id == identity.key.mount_id;
    case MarkScope::Filesystem:
        return rule.fsid == identity.key.fsid;
    case MarkScope::File:
        return rule.mount_id == identity.key.mount_id &&
               rule.fsid == identity.key.fsid && rule.inode == identity.key.inode;
    }
    return false;
}

u64 IgnoreRegistry::effectiveMask(const FileIdentity& identity) const {
    std::lock_guard<std::mutex> lock(mutex_);
    u64 mask = 0;
    for (const IgnoreRule& rule : rules_) {
        if (matches(rule, identity)) {
            mask |= rule.ignored_mask;
        }
    }
    return mask;
}

bool IgnoreRegistry::isIgnored(u64 event_mask, const FileIdentity& identity) const {
    return (event_mask & effectiveMask(identity)) != 0;
}

std::vector<IgnoreRule> IgnoreRegistry::rules() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return rules_;
}

MountRegistrationResult MountNamespaceRegistry::registerMount(const MountBinding& binding) {
    std::lock_guard<std::mutex> lock(mutex_);
    const std::pair<u64, u64> key{binding.namespace_id, binding.mount_id};
    auto found = bindings_.find(key);
    if (found == bindings_.end()) {
        bindings_[key] = binding;
        return MountRegistrationResult::Added;
    }
    if (found->second.fsid == binding.fsid && found->second.path == binding.path) {
        return MountRegistrationResult::AlreadyBound;
    }
    return MountRegistrationResult::ConflictingBinding;
}

std::optional<MountBinding> MountNamespaceRegistry::find(u64 namespace_id,
                                                        u64 mount_id) const {
    std::lock_guard<std::mutex> lock(mutex_);
    auto found = bindings_.find(std::make_pair(namespace_id, mount_id));
    if (found == bindings_.end()) {
        return std::nullopt;
    }
    return found->second;
}

bool MountNamespaceRegistry::validateIdentity(const FileIdentity& identity,
                                             std::string& error) const {
    std::lock_guard<std::mutex> lock(mutex_);
    auto found = bindings_.find(
        std::make_pair(identity.key.namespace_id, identity.key.mount_id));
    if (found == bindings_.end()) {
        return true;
    }
    const MountBinding& binding = found->second;
    if (binding.fsid != 0 && identity.key.fsid != 0 &&
        binding.fsid != identity.key.fsid) {
        error = "mount namespace binding fsid mismatch for namespace=" +
                std::to_string(identity.key.namespace_id) + " mount=" +
                std::to_string(identity.key.mount_id);
        return false;
    }
    return true;
}

EventHandle eventHandle(const EventRecord& record) {
    return EventHandle{record.ticket, record.kernel_fd, record.identity.generation};
}

Verdict Verdict::allow(std::string reason, bool audit) {
    return Verdict{static_cast<u32>(FAN_ALLOW | (audit ? FAN_AUDIT : 0u)),
                  std::move(reason)};
}

Verdict Verdict::deny(std::string reason, bool audit) {
    return Verdict{static_cast<u32>(FAN_DENY | (audit ? FAN_AUDIT : 0u)),
                  std::move(reason)};
}

Verdict Verdict::deferred() {
    return Verdict{0, "deferred-for-asynchronous-arbitration"};
}

bool Verdict::isDeferred() const {
    return mask == 0;
}

bool Verdict::isValidTerminal() const {
    if (mask == 0 || (mask & ~kValidResponseBits) != 0) {
        return false;
    }
    const u32 base = mask & (FAN_ALLOW | FAN_DENY);
    return base == FAN_ALLOW || base == FAN_DENY;
}

const char* auditKindName(AuditKind kind) {
    switch (kind) {
    case AuditKind::Info: return "Info";
    case AuditKind::ParserError: return "ParserError";
    case AuditKind::PermissionEventReceived: return "PermissionEventReceived";
    case AuditKind::IdentityUnresolved: return "IdentityUnresolved";
    case AuditKind::IgnoreMatch: return "IgnoreMatch";
    case AuditKind::SelfReentryShortCircuit: return "SelfReentryShortCircuit";
    case AuditKind::QueueOverflow: return "QueueOverflow";
    case AuditKind::HardTimeout: return "HardTimeout";
    case AuditKind::GenerationDrift: return "GenerationDrift";
    case AuditKind::InvalidVerdict: return "InvalidVerdict";
    case AuditKind::HandleMismatch: return "HandleMismatch";
    case AuditKind::DuplicateResponse: return "DuplicateResponse";
    case AuditKind::UnknownTicket: return "UnknownTicket";
    case AuditKind::VerdictAccepted: return "VerdictAccepted";
    case AuditKind::FailClosed: return "FailClosed";
    case AuditKind::IgnoreMaskCleared: return "IgnoreMaskCleared";
    case AuditKind::NamespaceConflict: return "NamespaceConflict";
    }
    return "Unknown";
}

const char* settlementStatusName(SettlementStatus status) {
    switch (status) {
    case SettlementStatus::Accepted: return "Accepted";
    case SettlementStatus::Duplicate: return "Duplicate";
    case SettlementStatus::UnknownTicket: return "UnknownTicket";
    case SettlementStatus::HandleMismatch: return "HandleMismatch";
    case SettlementStatus::GenerationDrift: return "GenerationDrift";
    case SettlementStatus::InvalidVerdict: return "InvalidVerdict";
    }
    return "Unknown";
}

Arbitrator::Arbitrator(ArbitratorConfig config, Clock& clock,
                       IResponseSink& response_sink, AuditCallback audit_callback)
    : config_(std::move(config)),
      clock_(clock),
      response_sink_(response_sink),
      audit_callback_(std::move(audit_callback)) {}

Arbitrator::Arbitrator(ArbitratorConfig config)
    : config_(std::move(config)),
      owned_clock_(std::make_unique<SystemClock>()),
      owned_sink_(std::make_unique<VectorResponseSink>()),
      clock_(*owned_clock_),
      response_sink_(*owned_sink_) {}

Arbitrator::~Arbitrator() = default;

void Arbitrator::setPolicy(PolicyCallback policy) {
    std::lock_guard<std::recursive_mutex> lock(mutex_);
    policy_ = std::move(policy);
}

u64 Arbitrator::nowLocked() const {
    return clock_.nowMillis();
}

u64 Arbitrator::nextTicketLocked() {
    return next_ticket_++;
}

void Arbitrator::auditLocked(AuditKind kind, u64 ticket, const std::string& reason,
                            u32 pid, u64 mask, u32 response_mask) {
    AuditEvent event;
    event.sequence = audit_sequence_++;
    event.timestamp_ms = nowLocked();
    event.ticket = ticket;
    event.kind = kind;
    event.reason = reason;
    event.pid = pid;
    event.mask = mask;
    event.response_mask = response_mask;
    audit_log_.push_back(event);
    if (audit_callback_) {
        audit_callback_(event);
    }
}

void Arbitrator::emitResponseLocked(EventRecord& record, u32 response_mask,
                                    AuditKind audit_kind, const std::string& reason) {
    record.verdict_mask = response_mask;
    record.settled_at_ms = nowLocked();
    record.response_sequence = response_sequence_++;

    ResponseMessage message;
    message.ticket = record.ticket;
    message.event_fd = record.kernel_fd;
    message.response_mask = response_mask;
    message.sequence = record.response_sequence;

    response_history_.push_back(message);
    response_sink_.onResponse(message);
    auditLocked(audit_kind, record.ticket, reason, record.pid, record.mask,
                response_mask);
}

void Arbitrator::failClosedLocked(EventRecord& record, const std::string& reason,
                                  AuditKind audit_kind) {
    record.reason = reason;
    record.state = EventState::FailedClosed;
    emitResponseLocked(record, FAN_DENY, audit_kind, reason);
}

bool Arbitrator::isPermissionMask(u64 mask) {
    return (mask & kPermissionEventMask) != 0;
}

bool Arbitrator::isValidVerdictMask(u32 mask) {
    return Verdict{mask, {}}.isValidTerminal();
}

ProcessSummary Arbitrator::process(const std::vector<byte_t>& buffer) {
    return process(buffer.data(), buffer.size());
}

ProcessSummary Arbitrator::process(const byte_t* data, std::size_t size) {
    std::lock_guard<std::recursive_mutex> lock(mutex_);
    return processLocked(data, size);
}

ProcessSummary Arbitrator::processLocked(const byte_t* data, std::size_t size) {
    ProcessSummary summary;
    const std::size_t expired = expireTimeoutsLocked(nowLocked());
    summary.timeouts_expired = expired;
    summary.fail_closed += expired;

    EventStreamParser parser(data, size);
    ParsedEvent event;
    ParseError error;

    while (parser.next(event, error)) {
        ++summary.parsed_events;
        if (isPermissionMask(event.metadata.mask)) {
            ingestPermissionLocked(event, summary);
        }
    }

    if (error.code != ParseErrorCode::Ok) {
        ++summary.parse_errors;
        summary.first_parse_error = error;
        auditLocked(AuditKind::ParserError, 0,
                    std::string(parseErrorCodeName(error.code)) + ": " + error.message,
                    0, 0, 0);
    }

    return summary;
}

void Arbitrator::ingestPermissionLocked(const ParsedEvent& event,
                                        ProcessSummary& summary) {
    ++summary.permission_events;
    const WireMetadata& wire = event.metadata;
    const u32 pid = wire.pid >= 0 ? static_cast<u32>(wire.pid) : 0;
    const u64 now = nowLocked();
    const u64 deadline = config_.hard_timeout_ms == 0
                             ? std::numeric_limits<u64>::max()
                             : now + config_.hard_timeout_ms;
    const u64 ticket = nextTicketLocked();
    summary.tickets.push_back(ticket);

    EventRecord record;
    record.ticket = ticket;
    record.pid = pid;
    record.mask = wire.mask;
    record.kernel_fd = wire.fd;
    record.created_at_ms = now;
    record.deadline_ms = deadline;

    FileIdentity identity;
    if (!identities_.resolve(event, identity)) {
        record.reason = "identity-resolution-failed";
        record.state = EventState::FailedClosed;
        records_[ticket] = record;
        ++summary.identity_fail_closed;
        ++summary.fail_closed;
        failClosedLocked(records_.at(ticket),
                          "cannot bind mount/inode identity for permission event",
                          AuditKind::IdentityUnresolved);
        return;
    }
    record.identity = identity;

    std::string namespace_error;
    if (!namespaces_.validateIdentity(identity, namespace_error)) {
        record.reason = namespace_error;
        record.state = EventState::FailedClosed;
        records_[ticket] = record;
        ++summary.fail_closed;
        failClosedLocked(records_.at(ticket), namespace_error,
                         AuditKind::NamespaceConflict);
        return;
    }

    if (config_.enforce_self_reentry_guard && config_.daemon_pid != 0 &&
        pid == config_.daemon_pid) {
        record.reason = "daemon-self-pid-reentrancy-short-circuit";
        records_[ticket] = record;
        ++summary.self_short_circuited;
        auditLocked(AuditKind::PermissionEventReceived, ticket,
                    "permission event originated from daemon pid", pid, wire.mask);

        if (config_.self_pid_action == SelfPidAction::Allow) {
            records_.at(ticket).state = EventState::Allowed;
            emitResponseLocked(records_.at(ticket), FAN_ALLOW,
                               AuditKind::SelfReentryShortCircuit,
                               "self-pid event allowed by reentrancy policy");
        } else if (config_.self_pid_action == SelfPidAction::Deny) {
            failClosedLocked(records_.at(ticket),
                             "daemon-self-pid " + std::to_string(pid) +
                                 " short-circuited with fail-closed deny",
                             AuditKind::SelfReentryShortCircuit);
        } else {
            records_.at(ticket).state = EventState::Ignored;
            auditLocked(AuditKind::SelfReentryShortCircuit, ticket,
                        "self-pid event ignored by configuration", pid, wire.mask);
        }
        return;
    }

    if (ignores_.isIgnored(wire.mask, identity)) {
        record.state = EventState::Ignored;
        record.reason = "ignored_mask-match";
        records_[ticket] = record;
        ++summary.ignored;
        auditLocked(AuditKind::IgnoreMatch, ticket,
                    "event mask intersects active mount/filesystem/file ignored_mask",
                    pid, wire.mask);
        return;
    }

    if (pendingCount() >= config_.max_pending) {
        record.reason = "pending-queue-watermark-exceeded";
        record.state = EventState::FailedClosed;
        records_[ticket] = record;
        ++summary.queue_overflow_closed;
        ++summary.fail_closed;
        const std::string reason =
            "pending queue at safe watermark " + std::to_string(config_.max_pending) +
            "; new permission ticket " + std::to_string(ticket) +
            " failed closed";
        failClosedLocked(records_.at(ticket), reason, AuditKind::QueueOverflow);
        return;
    }

    record.state = EventState::Pending;
    records_[ticket] = record;
    ++summary.pending_created;
    auditLocked(AuditKind::PermissionEventReceived, ticket,
                "permission request queued", pid, wire.mask);

    Verdict decision;
    if (policy_) {
        decision = policy_(records_.at(ticket));
    } else {
        decision = Verdict::deny("no-policy-callback-configured-fail-closed");
    }

    if (decision.isDeferred()) {
        ++summary.deferred;
        return;
    }

    const SettlementResult result = settleLocked(nullptr, ticket, std::move(decision));
    if (result.status == SettlementStatus::Accepted) {
        ++summary.policy_settled;
    } else if (result.response_sent) {
        ++summary.fail_closed;
    }
}

SettlementResult Arbitrator::settleLocked(const EventHandle* expected, u64 ticket,
                                         Verdict verdict) {
    SettlementResult result;
    result.ticket = ticket;

    auto found = records_.find(ticket);
    if (found == records_.end()) {
        result.status = SettlementStatus::UnknownTicket;
        result.reason = "unknown monotonic ticket";
        auditLocked(AuditKind::UnknownTicket, ticket, result.reason);
        return result;
    }

    EventRecord& record = found->second;
    if (record.state != EventState::Pending) {
        result.status = SettlementStatus::Duplicate;
        result.emitted_mask = record.verdict_mask;
        result.reason = "ticket is no longer pending; state=" +
                        std::to_string(static_cast<int>(record.state));
        auditLocked(AuditKind::DuplicateResponse, ticket, result.reason, record.pid,
                    record.mask, record.verdict_mask);
        return result;
    }

    if (expected != nullptr &&
        (expected->kernel_fd != record.kernel_fd ||
         expected->generation != record.identity.generation)) {
        result.status = SettlementStatus::HandleMismatch;
        result.reason = "response descriptor or generation does not match bound event";
        auditLocked(AuditKind::HandleMismatch, ticket, result.reason, record.pid,
                    record.mask);
        return result;
    }

    if (!verdict.isValidTerminal()) {
        const std::string reason =
            "illegal verdict mask " + hexU32(verdict.mask) +
            "; only FAN_ALLOW/FAN_DENY with optional FAN_AUDIT is accepted";
        failClosedLocked(record, reason, AuditKind::InvalidVerdict);
        result.status = SettlementStatus::InvalidVerdict;
        result.emitted_mask = FAN_DENY;
        result.response_sent = true;
        result.reason = reason;
        return result;
    }

    if (config_.enforce_generation_check &&
        !identities_.matchesGeneration(record.identity)) {
        const u64 current = identities_.currentGeneration(record.identity);
        const std::string reason =
            "inode generation drift for ticket " + std::to_string(ticket) +
            " bound=" + std::to_string(record.identity.generation) +
            " current=" + std::to_string(current);
        failClosedLocked(record, reason, AuditKind::GenerationDrift);
        result.status = SettlementStatus::GenerationDrift;
        result.emitted_mask = FAN_DENY;
        result.response_sent = true;
        result.reason = reason;
        return result;
    }

    record.reason = verdict.reason;
    record.verdict_mask = verdict.mask;
    record.settled_at_ms = nowLocked();
    record.state = (verdict.mask & FAN_DENY) ? EventState::Denied
                                             : EventState::Allowed;
    emitResponseLocked(record, verdict.mask, AuditKind::VerdictAccepted,
                       verdict.reason);

    result.status = SettlementStatus::Accepted;
    result.emitted_mask = verdict.mask;
    result.response_sent = true;
    result.reason = verdict.reason;
    return result;
}

SettlementResult Arbitrator::respond(u64 ticket, Verdict verdict) {
    std::lock_guard<std::recursive_mutex> lock(mutex_);
    return settleLocked(nullptr, ticket, std::move(verdict));
}

SettlementResult Arbitrator::respond(const EventHandle& handle, Verdict verdict) {
    std::lock_guard<std::recursive_mutex> lock(mutex_);
    return settleLocked(&handle, handle.ticket, std::move(verdict));
}

SettlementResult Arbitrator::respondWithDescriptor(u64 ticket, i32 descriptor_fd,
                                                   u64 generation, Verdict verdict) {
    std::lock_guard<std::recursive_mutex> lock(mutex_);
    const EventHandle handle{ticket, descriptor_fd, generation};
    return settleLocked(&handle, ticket, std::move(verdict));
}

std::size_t Arbitrator::expireTimeouts() {
    std::lock_guard<std::recursive_mutex> lock(mutex_);
    return expireTimeoutsLocked(nowLocked());
}

std::size_t Arbitrator::expireTimeoutsLocked(u64 now_millis) {
    std::size_t expired = 0;
    for (auto& entry : records_) {
        EventRecord& record = entry.second;
        if (record.state != EventState::Pending || now_millis < record.deadline_ms) {
            continue;
        }
        const std::string reason =
            "hard timeout exceeded: age_ms=" +
            std::to_string(now_millis - record.created_at_ms) + " limit_ms=" +
            std::to_string(config_.hard_timeout_ms);
        failClosedLocked(record, reason, AuditKind::HardTimeout);
        ++expired;
    }
    return expired;
}

void Arbitrator::notifyFileModified(const FileIdentity& identity) {
    std::lock_guard<std::recursive_mutex> lock(mutex_);
    const std::vector<u64> cleared = ignores_.clearNonPersistentForFile(identity.key);
    for (u64 rule_id : cleared) {
        auditLocked(AuditKind::IgnoreMaskCleared, 0,
                    "non-persistent ignore rule " + std::to_string(rule_id) +
                        " cleared after file modification",
                    0, 0, 0);
    }
}

std::size_t Arbitrator::pendingCount() const {
    std::lock_guard<std::recursive_mutex> lock(mutex_);
    const auto count = std::count_if(records_.begin(), records_.end(),
                         [](const auto& entry) {
                             return entry.second.state == EventState::Pending;
                         });
    return static_cast<std::size_t>(count);
}

std::optional<EventRecord> Arbitrator::event(u64 ticket) const {
    std::lock_guard<std::recursive_mutex> lock(mutex_);
    auto found = records_.find(ticket);
    if (found == records_.end()) {
        return std::nullopt;
    }
    return found->second;
}

std::vector<EventRecord> Arbitrator::pendingEvents() const {
    std::lock_guard<std::recursive_mutex> lock(mutex_);
    std::vector<EventRecord> result;
    for (const auto& entry : records_) {
        if (entry.second.state == EventState::Pending) {
            result.push_back(entry.second);
        }
    }
    return result;
}

std::vector<AuditEvent> Arbitrator::auditLog() const {
    std::lock_guard<std::recursive_mutex> lock(mutex_);
    return audit_log_;
}

std::vector<ResponseMessage> Arbitrator::responses() const {
    std::lock_guard<std::recursive_mutex> lock(mutex_);
    return response_history_;
}

IdentityTable& Arbitrator::identities() {
    return identities_;
}

IgnoreRegistry& Arbitrator::ignores() {
    return ignores_;
}

MountNamespaceRegistry& Arbitrator::namespaces() {
    return namespaces_;
}

const ArbitratorConfig& Arbitrator::config() const {
    return config_;
}

} // namespace gsb::fanotify
