#pragma once

#include "sbc/sbc.hpp"

#include <string>
#include <string_view>

namespace sbc_test {

// Convert LF line endings in a raw literal to CRLF, giving wire-accurate
// SIP bytes while keeping test sources readable.
inline std::string crlf(std::string_view raw) {
    std::string out;
    out.reserve(raw.size() * 2);
    for (std::size_t i = 0; i < raw.size(); ++i) {
        const char c = raw[i];
        if (c == '\n' && (i == 0 || raw[i - 1] != '\r')) {
            out.push_back('\r');
        }
        out.push_back(c);
    }
    return out;
}

inline bool hasCode(const std::vector<sbc::Finding>& findings,
                    std::string_view code) {
    return sbc::findCode(findings, code) != nullptr;
}

inline bool rejected(const sbc::SipAuditResult& result) {
    return !result.ok && sbc::hasError(result.findings);
}

// A valid SDES-SRTP SDP answer/offer body (AES_CM_128_HMAC_SHA1_80).
inline std::string goodSdesSdp() {
    return
        "v=0\n"
        "o=alice 2890844526 2890844526 IN IP4 203.0.113.10\n"
        "s=secure call\n"
        "c=IN IP4 203.0.113.10\n"
        "t=0 0\n"
        "m=audio 5004 RTP/SAVP 111 0\n"
        "a=rtpmap:111 opus/48000/2\n"
        "a=crypto:1 AES_CM_128_HMAC_SHA1_80 inline:"
        "dvlI69rZ3fQ8kQ2xY7nM4pR6tVw9bC1eH3jK5mN8qA=\n";
}

// A valid DTLS-SRTP SDP with sha-256 fingerprint and setup.
inline std::string goodDtlsSdp() {
    return
        "v=0\n"
        "o=bob 2890844527 2890844527 IN IP4 203.0.113.11\n"
        "s=secure dtls call\n"
        "c=IN IP4 203.0.113.11\n"
        "t=0 0\n"
        "m=audio 5006 UDP/TLS/RTP/SAVPF 111\n"
        "a=rtpmap:111 opus/48000/2\n"
        "a=setup:actpass\n"
        "a=fingerprint:sha-256 "
        "11:22:33:44:55:66:77:88:99:AA:BB:CC:DD:EE:FF:00:"
        "11:22:33:44:55:66:77:88:99:AA:BB:CC:DD:EE:FF:00\n"
        "m=video 5008 UDP/TLS/RTP/SAVPF 96\n"
        "a=rtpmap:96 VP8/90000\n"
        "a=setup:actpass\n"
        "a=fingerprint:sha-256 "
        "00:11:22:33:44:55:66:77:88:99:AA:BB:CC:DD:EE:FF:"
        "00:11:22:33:44:55:66:77:88:99:AA:BB:CC:DD:EE:FF\n";
}

// Build a well-formed INVITE with the given SDP body (or no body).
inline std::string inviteWithSdp(const std::string& sdpBody,
                                  const std::string& contactUri =
                                      "sip:alice@example.com:5060") {
    std::string msg;
    msg += "INVITE sip:bob@core.example SIP/2.0\n";
    msg += "Via: SIP/2.0/TCP 203.0.113.10:5060;branch=z9hG4bK776asdhds\n";
    msg += "Max-Forwards: 70\n";
    msg += "From: \"Alice\" <sip:alice@example.com>;tag=1928300774\n";
    msg += "To: <sip:bob@core.example>\n";
    msg += "Call-ID: call-12345@203.0.113.10\n";
    msg += "CSeq: 1 INVITE\n";
    msg += "Contact: <" + contactUri + ">;+sip.instance=\"<urn:uuid:abc>\"\n";
    if (!sdpBody.empty()) {
        const std::string sdpWire = crlf(sdpBody);
        msg += "Content-Type: application/sdp\n";
        msg += "Content-Length: " + std::to_string(sdpWire.size()) + "\n";
        msg += "\n";
        msg += sdpWire;
    } else {
        msg += "Content-Length: 0\n";
        msg += "\n";
    }
    return crlf(msg);
}

// Minimal valid INVITE without SDP but with compact header forms.
inline std::string compactInvite() {
    return crlf(
        "INVITE sip:bob@core.example SIP/2.0\n"
        "v: SIP/2.0/TCP 203.0.113.10;branch=z9hG4bKcompact1\n"
        "Max-Forwards: 70\n"
        "f: <sip:alice@example.com>;tag=tag-compact\n"
        "t: <sip:bob@core.example>\n"
        "i: compact-call@example\n"
        "CSeq: 3 INVITE\n"
        "m: <sip:alice@example.com:5060>\n"
        "l: 0\n"
        "\n");
}

} // namespace sbc_test
