#pragma once

#include "sbc/common.hpp"
#include "sbc/sdp.hpp"

#include <map>
#include <string>
#include <vector>

namespace sbc {

// One parsed SIP header field. `name` is the wire name (original casing),
// `canonical` is the normalized RFC 3261 name (compact forms expanded,
// case-folded to the canonical spelling), `value` has obs-fold unfolded and
// surrounding OWS removed.
struct Header {
    std::string name;
    std::string canonical;
    std::string value;
    std::size_t offset = 0;
};

struct SipMessage {
    bool isRequest = true;
    bool startLineValid = false;

    std::string startLine;

    // Request line components (isRequest == true).
    std::string method;
    std::string requestUri;
    std::string version;

    // Status line components (isRequest == false).
    int statusCode = 0;
    std::string reasonPhrase;

    std::vector<Header> headers;
    std::string body;

    // Byte offset of the first body byte (right after the empty header line).
    std::size_t headerEnd = 0;

    // Lexical/structural findings produced while framing/parsing.
    std::vector<Finding> findings;
};

struct Frame {
    SipMessage message;
    bool complete = false;   // Full message (headers + Content-Length body) available
    bool needMore = false;   // Caller should feed more bytes (incremental stream)
    std::size_t consumed = 0; // Bytes consumed from the input buffer when complete
    unsigned long long contentLength = 0;
    bool contentLengthPresent = false;
};

// Frame exactly one SIP message from the start of `data`. Handles CRLF and
// bare-LF line endings and unfolds obs-fold. Never throws on malformed input.
Frame frameSipMessage(std::string_view data);

struct SipPolicy {
    bool enforceVersion = true;
    bool enforceRequestUriScheme = true;
    bool requireCoreHeaders = true;       // Via/From/To/Call-ID/CSeq/Max-Forwards
    bool enforceViaBranchMagic = true;    // topmost Via branch starts with z9hG4bK
    bool enforceMaxForwards = true;       // present, numeric, >= 1
    bool enforceCSeqMethod = true;        // CSeq method equals request method
    bool blockPrivateContact = true;
    bool blockPrivateRecordRoute = true;
    // When non-empty, every Contact/Record-Route host must equal an entry or
    // be a sub-domain of one (case-insensitive). This enforces the
    // anti-cross-origin-redirect / call-hijacking allowlist.
    std::vector<std::string> contactHostAllowlist;

    SdpPolicy sdp;
};

// Run all transaction/security invariants over a parsed message. Combines
// structural parse findings with policy findings.
std::vector<Finding> auditSipMessage(const SipMessage& message,
                                     const SipPolicy& policy = {});

struct SipAuditResult {
    SipMessage message;
    std::vector<Finding> findings;
    bool ok = false;
};

// One-shot parse + audit of a complete raw SIP message byte buffer (including
// an application/sdp body, which is deep-inspected).
SipAuditResult auditSip(std::string_view bytes, const SipPolicy& policy = {});

// Stateful CSeq monotonicity guard keyed by Dialog (Call-ID + From-tag).
// Replays/rollbacks (new CSeq number smaller than the last observed one) are
// reported as SIP_CSEQ_ROLLBACK. Equal numbers are accepted as retransmissions
// or the ACK sharing the INVITE sequence number.
class CSeqGuard {
public:
    CSeqGuard() = default;
    explicit CSeqGuard(const SipPolicy& policy) : policy_(policy) {}

    std::vector<Finding> observe(const SipMessage& message);
    void reset();

private:
    struct DialogState {
        bool seen = false;
        long long lastCSeq = 0;
    };

    SipPolicy policy_;
    std::map<std::string, DialogState> dialogs_;
};

struct TcpStreamResult {
    bool ok = true;
    std::vector<Finding> findings;
    std::vector<SipMessage> messages;
    std::size_t framedCount = 0;
};

// Audit a raw TCP byte stream that may contain one or more pipelined SIP
// messages. Framing is driven strictly by the normalized Content-Length;
// duplicate/conflicting lengths and boundary desynchronisation are rejected.
// A CSeqGuard is applied across the stream for dialog replay detection.
TcpStreamResult auditTcpStream(std::string_view stream,
                               const SipPolicy& policy = {});

// ---- helpers exposed for tests and embedding ----

// Expand compact SIP header names (RFC 3261 §20.46) and case-normalize.
std::string normalizeHeaderName(std::string_view name);

// Parse "123 INVITE" CSeq value.
bool parseCSeqValue(std::string_view value, long long& number, std::string& method);

// Extract every sip:/sips: host literal found in a Contact/Record-Route value.
std::vector<std::string> extractUriHosts(std::string_view headerValue);

// Extract the topmost Via branch parameter value (empty if absent/malformed).
std::string extractTopViaBranch(std::string_view viaValue);

// Find the first header with the given canonical name. Returns nullptr.
const Header* findHeader(const SipMessage& message, std::string_view canonical);

} // namespace sbc
