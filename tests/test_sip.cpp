#include "test_check.hpp"
#include "test_helpers.hpp"

#include <string>

using namespace sbc;
using namespace sbc_test;

namespace {

struct InviteSpec {
    std::string startLine = "INVITE sip:bob@core.example SIP/2.0\r\n";
    std::string via =
        "Via: SIP/2.0/TCP 203.0.113.10:5060;branch=z9hG4bK776asdhds\r\n";
    std::string maxForwards = "Max-Forwards: 70\r\n";
    std::string from = "From: \"Alice\" <sip:alice@example.com>;tag=t1\r\n";
    std::string to = "To: <sip:bob@core.example>\r\n";
    std::string callId = "Call-ID: cid-test@example\r\n";
    std::string cseq = "CSeq: 1 INVITE\r\n";
    std::string contact = "Contact: <sip:alice@example.com:5060>\r\n";
    std::string extra;
    std::string body;
    std::string contentType = "application/sdp";
    bool emitContentType = true;
};

std::string buildInvite(const InviteSpec& spec) {
    std::string message = spec.startLine + spec.via + spec.maxForwards + spec.from +
                          spec.to + spec.callId + spec.cseq + spec.contact +
                          spec.extra;
    if (spec.emitContentType && !spec.contentType.empty()) {
        message += "Content-Type: " + spec.contentType + "\r\n";
    }
    message += "Content-Length: " + std::to_string(spec.body.size()) + "\r\n\r\n";
    message += spec.body;
    return message;
}

bool hasFindingFor(const std::vector<Finding>& findings, std::string_view code,
                   std::string_view headerName) {
    for (const Finding& f : findings) {
        if (f.code == code && f.header == headerName) {
            return true;
        }
    }
    return false;
}

} // namespace

SBC_TEST(good_invite_accepted) {
    InviteSpec spec;
    spec.body = goodSdesSdp();
    const SipAuditResult result = auditSip(buildInvite(spec));
    if (!result.ok) {
        for (const Finding& f : result.findings) {
            std::printf("    unexpected finding: %s %s\n", f.code.c_str(),
                        f.message.c_str());
        }
    }
    CHECK(result.ok);
    CHECK(result.message.isRequest);
    CHECK_EQ(result.message.method, std::string("INVITE"));
    CHECK_EQ(result.message.requestUri, std::string("sip:bob@core.example"));
    CHECK_EQ(result.message.version, std::string("SIP/2.0"));
    CHECK_EQ(result.message.headers.size() > 8, true);
}

SBC_TEST(response_status_line_parsed) {
    const std::string response =
        "SIP/2.0 200 OK\r\n"
        "Via: SIP/2.0/TCP 203.0.113.10;branch=z9hG4bKresp1\r\n"
        "From: <sip:alice@example.com>;tag=t1\r\n"
        "To: <sip:bob@core.example>;tag=t2\r\n"
        "Call-ID: cid-resp@example\r\n"
        "CSeq: 1 INVITE\r\n"
        "Contact: <sip:alice@example.com:5060>\r\n"
        "Content-Length: 0\r\n\r\n";
    const SipAuditResult result = auditSip(response);
    CHECK(result.ok);
    CHECK(!result.message.isRequest);
    CHECK_EQ(result.message.statusCode, 200);
    CHECK_EQ(result.message.reasonPhrase, std::string("OK"));

    const std::string bad = "SIP/2.0 999 Weird\r\nContent-Length: 0\r\n\r\n";
    const SipAuditResult badResult = auditSip(bad);
    CHECK(hasCode(badResult.findings, "SIP_BAD_STATUS_CODE"));
    CHECK(!badResult.ok);
}

SBC_TEST(compact_header_names_normalized) {
    const std::string raw = compactInvite();
    const Frame frame = frameSipMessage(raw);
    CHECK(frame.complete);
    const SipMessage& message = frame.message;
    CHECK_EQ(normalizeHeaderName("l"), std::string("Content-Length"));
    CHECK_EQ(normalizeHeaderName("V"), std::string("Via"));
    CHECK_EQ(normalizeHeaderName("F"), std::string("From"));
    CHECK_EQ(normalizeHeaderName("t"), std::string("To"));
    CHECK_EQ(normalizeHeaderName("i"), std::string("Call-ID"));
    CHECK_EQ(normalizeHeaderName("m"), std::string("Contact"));
    CHECK(findHeader(message, "Content-Length") != nullptr);
    CHECK(findHeader(message, "Via") != nullptr);
    CHECK(findHeader(message, "From") != nullptr);
    CHECK(findHeader(message, "To") != nullptr);
    CHECK(findHeader(message, "Call-ID") != nullptr);
    CHECK(findHeader(message, "Contact") != nullptr);
    const Header* via = findHeader(message, "Via");
    CHECK(via != nullptr);
    CHECK(extractTopViaBranch(via->value).rfind("z9hG4bKcompact1", 0) == 0);

    const SipAuditResult result = auditSip(raw);
    if (!result.ok) {
        for (const Finding& f : result.findings) {
            std::printf("    compact audit finding: %s %s\n", f.code.c_str(),
                        f.message.c_str());
        }
    }
    CHECK(result.ok);
}

SBC_TEST(long_short_content_length_smuggling_rejected) {
    // Attack: long form Content-Length: 0 plus compact 'l: 41' with a
    // smuggled second request riding the TCP stream. The two canonical
    // Content-Length fields conflict and the stream must be rejected.
    const std::string stream = crlf(
        "INVITE sip:target@core.example SIP/2.0\n"
        "Via: SIP/2.0/TCP 198.51.100.9;branch=z9hG4bK-smuggle1\n"
        "Max-Forwards: 70\n"
        "From: <sip:attacker@evil.example>;tag=1\n"
        "To: <sip:target@core.example>\n"
        "Call-ID: smuggle-1@evil\n"
        "CSeq: 1 INVITE\n"
        "Content-Length: 0\n"
        "l: 41\n"
        "\n"
        "INVITE sip:admin@core.example SIP/2.0\n"
        "Via: SIP/2.0/TCP 198.51.100.9;branch=z9hG4bK-smuggle2\n"
        "Max-Forwards: 70\n"
        "From: <sip:attacker@evil.example>;tag=2\n"
        "To: <sip:admin@core.example>\n"
        "Call-ID: smuggle-2@evil\n"
        "CSeq: 1 INVITE\n"
        "Content-Length: 0\n"
        "\n");

    const SipAuditResult single = auditSip(stream);
    CHECK(!single.ok);
    CHECK(hasCode(single.findings, "SIP_CONFLICTING_CONTENT_LENGTH") ||
          hasCode(single.findings, "SIP_DUPLICATE_CONTENT_LENGTH"));

    const TcpStreamResult tcp = auditTcpStream(stream);
    CHECK(!tcp.ok);
    CHECK(hasCode(tcp.findings, "SIP_CONFLICTING_CONTENT_LENGTH") ||
          hasCode(tcp.findings, "SIP_DUPLICATE_CONTENT_LENGTH"));
    CHECK_EQ(tcp.framedCount, static_cast<std::size_t>(2));
}

SBC_TEST(duplicate_content_length_same_value_rejected) {
    InviteSpec spec;
    spec.extra = "Content-Length: 0\r\n";
    // Base builder already emits one Content-Length at the end; add a second
    // one via extra so the message carries two CL fields.
    const std::string raw = buildInvite(spec);
    const SipAuditResult result = auditSip(raw);
    CHECK(!result.ok);
    CHECK(hasCode(result.findings, "SIP_DUPLICATE_CONTENT_LENGTH") ||
          hasCode(result.findings, "SIP_CONFLICTING_CONTENT_LENGTH"));
}

SBC_TEST(folded_obsfold_via_branch_unfolded) {
    InviteSpec spec;
    spec.via =
        "Via: SIP/2.0/TCP 203.0.113.10;branch=\n"
        "\tz9hG4bKfoldedbranch001\r\n";
    // Note: buildInvite concatenates spec.via directly; the embedded LF/tab
    // fold is intentional and the line already ends with CRLF.
    const SipAuditResult result = auditSip(buildInvite(spec));
    if (!result.ok) {
        for (const Finding& f : result.findings) {
            std::printf("    fold finding: %s %s\n", f.code.c_str(),
                        f.message.c_str());
        }
    }
    CHECK(result.ok);
    const Header* via = findHeader(result.message, "Via");
    CHECK(via != nullptr);
    CHECK_EQ(extractTopViaBranch(via->value), std::string("z9hG4bKfoldedbranch001"));
}

SBC_TEST(folded_injected_header_neutralized) {
    // A folded line that textually looks like a Content-Length is part of the
    // preceding X-Evil value (obs-fold), not an independent header.
    InviteSpec spec;
    spec.extra =
        "X-Evil: hello\r\n"
        "\tContent-Length: 0\r\n";
    spec.body = "abcde";
    spec.emitContentType = false;
    const SipAuditResult result = auditSip(buildInvite(spec));
    CHECK(!hasCode(result.findings, "SIP_CONFLICTING_CONTENT_LENGTH"));
    CHECK(!hasCode(result.findings, "SIP_DUPLICATE_CONTENT_LENGTH"));
    CHECK(result.ok);
    const Header* evil = nullptr;
    for (const Header& h : result.message.headers) {
        if (h.canonical == "x-evil") {
            evil = &h;
        }
    }
    CHECK(evil != nullptr);
    CHECK(evil->value.find("Content-Length: 0") != std::string::npos);
}

SBC_TEST(folded_garbage_content_length_rejected) {
    InviteSpec spec;
    spec.extra = "Content-Length: 5\r\n \tgarbage-fold\r\n";
    spec.emitContentType = false;
    const std::string raw = buildInvite(spec);
    const SipAuditResult result = auditSip(raw);
    CHECK(!result.ok);
    CHECK(hasCode(result.findings, "SIP_CONTENT_LENGTH_INVALID"));
}

SBC_TEST(header_name_with_whitespace_or_control_rejected) {
    const std::string spaceName =
        "INVITE sip:b@core.example SIP/2.0\r\n"
        "Via: SIP/2.0/TCP 1.2.3.4;branch=z9hG4bKx\r\n"
        "Max-Forwards: 70\r\n"
        "From: <sip:a@example.com>;tag=t\r\n"
        "To: <sip:b@core.example>\r\n"
        "Call-ID: c\r\n"
        "CSeq: 1 INVITE\r\n"
        "Content-Length : 0\r\n\r\n";
    const SipAuditResult r1 = auditSip(spaceName);
    CHECK(!r1.ok);
    CHECK(hasCode(r1.findings, "SIP_HEADER_NAME_INVALID"));

    std::string controlName = spaceName;
    const std::string needle = "Content-Length : 0";
    const std::size_t pos = controlName.find(needle);
    CHECK(pos != std::string::npos);
    controlName.replace(pos, needle.size(), std::string("X-Bad\x01: 0", 8));
    const SipAuditResult r2 = auditSip(controlName);
    CHECK(!r2.ok);
    CHECK(hasCode(r2.findings, "SIP_HEADER_NAME_INVALID"));
}

SBC_TEST(via_branch_magic_enforced) {
    InviteSpec badMagic;
    badMagic.via = "Via: SIP/2.0/UDP 1.2.3.4:5060;branch=not-the-cookie\r\n";
    CHECK(hasCode(auditSip(buildInvite(badMagic)).findings,
                  "SIP_VIA_BRANCH_BAD_MAGIC"));

    InviteSpec missingBranch;
    missingBranch.via = "Via: SIP/2.0/UDP 1.2.3.4:5060;rport=5060\r\n";
    CHECK(hasCode(auditSip(buildInvite(missingBranch)).findings,
                  "SIP_VIA_BRANCH_MISSING"));

    InviteSpec good;
    good.via = "Via: SIP/2.0/TLS 203.0.113.10;branch=z9hG4bKabcDEF123\r\n";
    CHECK(auditSip(buildInvite(good)).ok);
}

SBC_TEST(max_forwards_rules) {
    InviteSpec zero;
    zero.maxForwards = "Max-Forwards: 0\r\n";
    CHECK(hasCode(auditSip(buildInvite(zero)).findings,
                  "SIP_MAX_FORWARDS_ZERO"));

    InviteSpec badNumber;
    badNumber.maxForwards = "Max-Forwards: too-many-hops\r\n";
    CHECK(hasCode(auditSip(buildInvite(badNumber)).findings,
                  "SIP_MAX_FORWARDS_INVALID"));

    InviteSpec missing;
    missing.maxForwards.clear();
    const SipAuditResult result = auditSip(buildInvite(missing));
    CHECK(!result.ok);
    CHECK(hasFindingFor(result.findings, "SIP_MISSING_HEADER", "Max-Forwards"));

    InviteSpec ok;
    ok.maxForwards = "Max-Forwards: 70\r\n";
    CHECK(auditSip(buildInvite(ok)).ok);
}

SBC_TEST(cseq_method_mismatch_rejected) {
    InviteSpec spec;
    spec.cseq = "CSeq: 2 BYE\r\n";
    const SipAuditResult result = auditSip(buildInvite(spec));
    CHECK(!result.ok);
    CHECK(hasCode(result.findings, "SIP_CSEQ_METHOD_MISMATCH"));
}

SBC_TEST(cseq_rollback_replay_blocked) {
    CSeqGuard guard;

    InviteSpec first;
    first.cseq = "CSeq: 1 INVITE\r\n";
    const SipAuditResult r1 = auditSip(buildInvite(first));
    CHECK(r1.ok);
    CHECK(guard.observe(r1.message).empty());

    InviteSpec second;
    second.cseq = "CSeq: 2 INVITE\r\n";
    const SipAuditResult r2 = auditSip(buildInvite(second));
    CHECK(r2.ok);
    CHECK(guard.observe(r2.message).empty());

    // Rollback to an older sequence number: replay/rollback attack.
    InviteSpec replay;
    replay.cseq = "CSeq: 1 INVITE\r\n";
    const SipAuditResult r3 = auditSip(buildInvite(replay));
    const std::vector<Finding> rollback = guard.observe(r3.message);
    CHECK(hasCode(rollback, "SIP_CSEQ_ROLLBACK"));

    // Equal sequence number is a retransmission / ACK share and is allowed.
    InviteSpec retransmit;
    retransmit.cseq = "CSeq: 2 INVITE\r\n";
    const SipAuditResult r4 = auditSip(buildInvite(retransmit));
    CHECK(guard.observe(r4.message).empty());

    // A different Call-ID/dialog has an independent sequence space.
    InviteSpec otherDialog;
    otherDialog.callId = "Call-ID: totally-different-dialog\r\n";
    otherDialog.cseq = "CSeq: 1 INVITE\r\n";
    const SipAuditResult r5 = auditSip(buildInvite(otherDialog));
    CHECK(guard.observe(r5.message).empty());
}

SBC_TEST(contact_and_record_route_private_targets_blocked) {
    InviteSpec rfc1918;
    rfc1918.contact = "Contact: <sip:attacker@192.168.1.10:5060>\r\n";
    CHECK(hasCode(auditSip(buildInvite(rfc1918)).findings,
                  "SIP_CONTACT_PRIVATE_TARGET"));

    InviteSpec barePrivate;
    barePrivate.contact = "Contact: sip:user@10.0.0.1:5060\r\n";
    CHECK(hasCode(auditSip(buildInvite(barePrivate)).findings,
                  "SIP_CONTACT_PRIVATE_TARGET"));

    InviteSpec loopback;
    loopback.contact = "Contact: <sip:probe@127.0.0.1:5060>\r\n";
    CHECK(hasCode(auditSip(buildInvite(loopback)).findings,
                  "SIP_CONTACT_PRIVATE_TARGET"));

    InviteSpec ipv6Ula;
    ipv6Ula.contact = "Contact: <sip:user@[fd00::1]:5060>\r\n";
    CHECK(hasCode(auditSip(buildInvite(ipv6Ula)).findings,
                  "SIP_CONTACT_PRIVATE_TARGET"));

    InviteSpec docRange2;
    docRange2.contact = "Contact: <sip:mallory@198.51.100.77:5060>\r\n";
    CHECK(hasCode(auditSip(buildInvite(docRange2)).findings,
                  "SIP_CONTACT_PRIVATE_TARGET"));

    InviteSpec linkLocal;
    linkLocal.contact = "Contact: <sip:probe@169.254.1.1:5060>\r\n";
    CHECK(hasCode(auditSip(buildInvite(linkLocal)).findings,
                  "SIP_CONTACT_PRIVATE_TARGET"));

    InviteSpec recordRoute;
    recordRoute.extra = "Record-Route: <sip:10.1.2.3;lr>\r\n";
    CHECK(hasCode(auditSip(buildInvite(recordRoute)).findings,
                  "SIP_RECORD_ROUTE_PRIVATE_TARGET"));

    InviteSpec publicContact;
    publicContact.contact = "Contact: <sip:alice@example.com:5060>\r\n";
    CHECK(auditSip(buildInvite(publicContact)).ok);
}

SBC_TEST(contact_allowlist_cross_origin_redirect_blocked) {
    SipPolicy policy;
    policy.contactHostAllowlist = {"core.example"};

    InviteSpec evil;
    evil.contact = "Contact: <sip:redirect@evil.attacker.example>\r\n";
    const SipAuditResult rejected = auditSip(buildInvite(evil), policy);
    CHECK(!rejected.ok);
    CHECK(hasCode(rejected.findings, "SIP_CONTACT_CROSS_ORIGIN"));

    InviteSpec allowed;
    allowed.contact = "Contact: <sip:proxy@core.example:5060>\r\n";
    CHECK(auditSip(buildInvite(allowed), policy).ok);

    InviteSpec subdomain;
    subdomain.contact = "Contact: <sip:edge@edge.core.example>\r\n";
    CHECK(auditSip(buildInvite(subdomain), policy).ok);
}

SBC_TEST(truncated_body_detected) {
    const std::string truncated =
        "INVITE sip:b@core.example SIP/2.0\r\n"
        "Via: SIP/2.0/TCP 1.2.3.4;branch=z9hG4bKt\r\n"
        "Max-Forwards: 70\r\n"
        "From: <sip:a@example.com>;tag=t\r\n"
        "To: <sip:b@core.example>\r\n"
        "Call-ID: c\r\n"
        "CSeq: 1 INVITE\r\n"
        "Content-Length: 10\r\n\r\n"
        "abc";
    const Frame frame = frameSipMessage(truncated);
    CHECK(frame.needMore);
    CHECK(!frame.complete);
    const SipAuditResult result = auditSip(truncated);
    CHECK(!result.ok);
    CHECK(hasCode(result.findings, "SIP_MESSAGE_TRUNCATED"));
}

SBC_TEST(bare_lf_line_endings_tolerated) {
    const std::string lfOnly =
        "INVITE sip:bob@core.example SIP/2.0\n"
        "Via: SIP/2.0/TCP 203.0.113.10;branch=z9hG4bKlf1\n"
        "Max-Forwards: 70\n"
        "From: <sip:alice@example.com>;tag=t1\n"
        "To: <sip:bob@core.example>\n"
        "Call-ID: lf-call@example\n"
        "CSeq: 1 INVITE\n"
        "Contact: <sip:alice@example.com:5060>\n"
        "Content-Length: 0\n\n";
    const SipAuditResult result = auditSip(lfOnly);
    if (!result.ok) {
        for (const Finding& f : result.findings) {
            std::printf("    lf finding: %s %s\n", f.code.c_str(),
                        f.message.c_str());
        }
    }
    CHECK(result.ok);
}

SBC_TEST(uri_host_extraction_variants) {
    const auto hosts1 = extractUriHosts(
        "\"Alice\" <sip:alice@example.com:5060>;tag=1");
    CHECK_EQ(hosts1.size(), static_cast<std::size_t>(1));
    CHECK_EQ(hosts1[0], std::string("example.com"));

    const auto hosts2 = extractUriHosts("sip:user:pass@10.20.30.40:5060");
    CHECK_EQ(hosts2.size(), static_cast<std::size_t>(1));
    CHECK_EQ(hosts2[0], std::string("10.20.30.40"));

    const auto hosts3 = extractUriHosts(
        "<sips:user@[2001:db8::1]:5061>;transport=tls");
    CHECK_EQ(hosts3.size(), static_cast<std::size_t>(1));
    CHECK_EQ(hosts3[0], std::string("2001:db8::1"));
}

SBC_TEST_MAIN()
