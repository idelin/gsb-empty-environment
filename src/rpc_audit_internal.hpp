#pragma once

#include "gsb/rpc_audit.hpp"

#include <cstring>
#include <deque>
#include <map>
#include <unordered_map>

namespace gsb::rpc::internal {

// ---------------------------------------------------------------------------
// Bounded little/big-endian reader.  Every access is bounds checked; a read
// past the end marks the reader failed and returns zeroed values.
// ---------------------------------------------------------------------------
class WireReader {
public:
    WireReader(const std::uint8_t* data, std::size_t size, bool little_endian)
        : data_(data), size_(size), little_(little_endian) {}

    std::size_t pos() const { return pos_; }
    std::size_t remaining() const { return pos_ <= size_ ? size_ - pos_ : 0; }
    bool failed() const { return failed_; }
    bool little_endian() const { return little_; }

    bool seek(std::size_t offset) {
        if (offset > size_) { failed_ = true; return false; }
        pos_ = offset;
        return true;
    }

    bool skip(std::size_t count) {
        if (count > remaining()) { failed_ = true; pos_ = size_; return false; }
        pos_ += count;
        return true;
    }

    bool need(std::size_t count) const { return count <= remaining(); }

    std::uint8_t read_u8() {
        if (!need(1)) { failed_ = true; return 0; }
        return data_[pos_++];
    }

    std::uint16_t read_u16() {
        if (!need(2)) { failed_ = true; return 0; }
        std::uint16_t value = 0;
        if (little_) {
            value = static_cast<std::uint16_t>(data_[pos_]) |
                    static_cast<std::uint16_t>(data_[pos_ + 1] << 8);
        } else {
            value = static_cast<std::uint16_t>(data_[pos_] << 8) |
                    static_cast<std::uint16_t>(data_[pos_ + 1]);
        }
        pos_ += 2;
        return value;
    }

    std::uint32_t read_u32() {
        if (!need(4)) { failed_ = true; return 0; }
        std::uint32_t value = 0;
        if (little_) {
            for (int i = 0; i < 4; ++i) value |= static_cast<std::uint32_t>(data_[pos_ + i]) << (8 * i);
        } else {
            for (int i = 0; i < 4; ++i) value = (value << 8) | data_[pos_ + i];
        }
        pos_ += 4;
        return value;
    }

    std::uint64_t read_u64() {
        if (!need(8)) { failed_ = true; return 0; }
        std::uint64_t value = 0;
        if (little_) {
            for (int i = 0; i < 8; ++i) value |= static_cast<std::uint64_t>(data_[pos_ + i]) << (8 * i);
        } else {
            for (int i = 0; i < 8; ++i) value = (value << 8) | data_[pos_ + i];
        }
        pos_ += 8;
        return value;
    }

    bool read_bytes(std::uint8_t* out, std::size_t count) {
        if (!need(count)) { failed_ = true; return false; }
        std::memcpy(out, data_ + pos_, count);
        pos_ += count;
        return true;
    }

    const std::uint8_t* current() const { return data_ + pos_; }
    const std::uint8_t* base() const { return data_; }
    std::size_t size() const { return size_; }

private:
    const std::uint8_t* data_;
    std::size_t size_;
    std::size_t pos_ = 0;
    bool little_;
    bool failed_ = false;
};

// ---------------------------------------------------------------------------
// Alert construction
// ---------------------------------------------------------------------------
Alert make_alert(AlertCode code, std::string message,
                 std::uint64_t offset = 0, std::string type = {},
                 std::string path = {});

void add_alert(std::vector<Alert>& out, AlertCode code, std::string message,
               std::uint64_t offset = 0, std::string type = {},
               std::string path = {});

// ---------------------------------------------------------------------------
// Context-handle resolution hook used by the NDR walker
// ---------------------------------------------------------------------------
enum class HandleCheck { Ok, Nil, Unknown, CrossSession };

class IHandleResolver {
public:
    virtual ~IHandleResolver() = default;
    virtual HandleCheck check_handle(const Uuid& handle_uuid) const = 0;
};

// ---------------------------------------------------------------------------
// NDR schema walker entry point.  Walks root over [data, data+len) using the
// alignment / count width rules of syntax and appends alerts.  Returns the
// number of bytes consumed by the schema walk (excluding deferred referent
// accounting nuance: it is the final reader position after referents).
// ---------------------------------------------------------------------------
std::size_t walk_ndr(const Type* root, NdrSyntax syntax,
                     const std::uint8_t* data, std::size_t len,
                     const AuditPolicy& policy, const std::string& root_path,
                     bool little_endian,
                     const IHandleResolver* handle_resolver,
                     std::vector<Alert>& alerts);

// Dynamic alignment / static stride helpers (flavor aware).  Returns false
// for types whose on-wire size is variable (contained conformant constructs).
std::uint32_t type_alignment(const Type* type, NdrSyntax syntax,
                             std::uint32_t depth = 0);
bool static_stride(const Type* type, NdrSyntax syntax, std::uint64_t& stride,
                   std::uint32_t depth = 0);
std::string type_signature(const Type* type, std::uint32_t depth = 0);

// ---------------------------------------------------------------------------
// PDU / fragmentation session processor
// ---------------------------------------------------------------------------
struct AuthObservation {
    bool present = false;
    std::uint8_t auth_type = 0;
    std::uint8_t auth_level = 0;
    std::uint8_t auth_pad_length = 0;
    std::uint8_t auth_reserved = 0;
    std::uint32_t auth_context_id = 0;
    std::size_t trailer_offset = 0;  // offset within the fragment buffer
};

struct CompletedMessage {
    PduType ptype = PduType::Unknown;
    std::uint8_t ptype_raw = 0;
    std::uint8_t flags = 0;
    bool little_endian = true;
    std::uint32_t call_id = 0;
    std::vector<std::uint8_t> body;  // reassembled logical body (headers/auth removed)
    std::vector<AuthObservation> auths;
};

class PduSession {
public:
    explicit PduSession(const AuditPolicy& policy);

    // Consume one raw PDU fragment.  Appends layer alerts to `alerts` and
    // returns any logical messages completed by this fragment.
    std::vector<CompletedMessage> process(const std::uint8_t* data,
                                           std::size_t len,
                                           std::vector<Alert>& alerts);

    void reset();

    const std::unordered_map<std::uint16_t, RpcAuditor::ContextEntry>& contexts() const {
        return contexts_;
    }

    std::size_t fragment_count() const { return fragment_count_; }
    std::size_t completed_count() const { return completed_count_; }
    std::uint8_t peak_auth_level() const { return peak_auth_level_; }

private:
    struct Group {
        std::uint32_t call_id = 0;
        bool drep_set = false;
        std::array<std::uint8_t, 4> drep{};
        std::uint8_t ptype_raw = 0;
        bool has_first = false;
        bool closed = false;
        bool budget_failed = false;
        std::vector<std::uint8_t> body;
        bool auth_level_known = false;
        std::uint8_t auth_level = 0;
        std::vector<AuthObservation> auths;
    };

    void observe_auth(const AuthObservation& auth, Group& group,
                      std::uint32_t call_id, std::uint8_t ptype_raw,
                      std::uint64_t offset, std::vector<Alert>& alerts);
    void apply_context_pdu(const CompletedMessage& message,
                           std::vector<Alert>& alerts);

    const AuditPolicy& policy_;
    // Note: PduSession is constructed with a reference to the auditor-owned
    // policy so live policy mutations are visible to the reassembler.
    std::unordered_map<std::uint32_t, Group> groups_;
    std::unordered_map<std::uint16_t, RpcAuditor::ContextEntry> contexts_;
    bool has_open_call_ = false;
    std::uint32_t open_call_id_ = 0;
    std::uint8_t peak_auth_level_ = 0;
    std::size_t fragment_count_ = 0;
    std::size_t completed_count_ = 0;
};

}  // namespace gsb::rpc::internal
