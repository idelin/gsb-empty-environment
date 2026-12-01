#include "test_check.hpp"
#include "test_helpers.hpp"

#include <string>

using namespace sbc;
using namespace sbc_test;

namespace {

std::string simpleMessage(const std::string& callId, int cseq,
                          const std::string& branch,
                          const std::string& contact = "sip:alice@example.com:5060") {
    return
        "INVITE sip:bob@core.example SIP/2.0\r\n"
        "Via: SIP/2.0/TCP 203.0.113.10:5060;branch=" + branch + "\r\n"
        "Max-Forwards: 70\r\n"
        "From: <sip:alice@example.com>;tag=stream-tag\r\n"
        "To: <sip:bob@core.example>\r\n"
        "Call-ID: " + callId + "\r\n"
        "CSeq: " + std::to_string(cseq) + " INVITE\r\n"
        "Contact: <" + contact + ">\r\n"
        "Content-Length: 0\r\n\r\n";
}

} // namespace

SBC_TEST(two_pipelined_messages_framed_and_accepted) {
    const std::string stream =
        simpleMessage("pipe-call-1", 1, "z9hG4bKpipe1") +
        simpleMessage("pipe-call-2", 1, "z9hG4bKpipe2");
    const TcpStreamResult result = auditTcpStream(stream);
    if (!result.ok) {
        for (const Finding& f : result.findings) {
            std::printf("    pipeline finding: %s %s\n", f.code.c_str(),
                        f.message.c_str());
        }
    }
    CHECK(result.ok);
    CHECK_EQ(result.framedCount, static_cast<std::size_t>(2));
    CHECK_EQ(result.messages[0].method, std::string("INVITE"));
    CHECK(findHeader(result.messages[1], "Call-ID") != nullptr);
}

SBC_TEST(duplicate_cl_smuggle_stream_rejected) {
    const std::string stream = crlf(
        "INVITE sip:target@core.example SIP/2.0\n"
        "Via: SIP/2.0/TCP 198.51.100.9;branch=z9hG4bKstream-smug1\n"
        "Max-Forwards: 70\n"
        "From: <sip:attacker@evil.example>;tag=1\n"
        "To: <sip:target@core.example>\n"
        "Call-ID: stream-smug-1\n"
        "CSeq: 1 INVITE\n"
        "Content-Length: 0\n"
        "l: 99\n"
        "\n"
        "INVITE sip:admin@core.example SIP/2.0\n"
        "Via: SIP/2.0/TCP 198.51.100.9;branch=z9hG4bKstream-smug2\n"
        "Max-Forwards: 70\n"
        "From: <sip:attacker@evil.example>;tag=2\n"
        "To: <sip:admin@core.example>\n"
        "Call-ID: stream-smug-2\n"
        "CSeq: 1 INVITE\n"
        "Content-Length: 0\n"
        "\n");
    const TcpStreamResult result = auditTcpStream(stream);
    CHECK(!result.ok);
    CHECK(hasCode(result.findings, "SIP_CONFLICTING_CONTENT_LENGTH") ||
          hasCode(result.findings, "SIP_DUPLICATE_CONTENT_LENGTH"));
}

SBC_TEST(content_length_boundary_desync_rejected) {
    // First message declares a body long enough to swallow part of the next
    // request line; strict CL framing lands the next frame mid-token and the
    // re-synchronised start line is invalid -> boundary mismatch rejection.
    const std::string second = simpleMessage("desync-2", 1, "z9hG4bKdesync2");
    const std::string firstHeaders =
        "INVITE sip:target@core.example SIP/2.0\r\n"
        "Via: SIP/2.0/TCP 198.51.100.9;branch=z9hG4bKdesync1\r\n"
        "Max-Forwards: 70\r\n"
        "From: <sip:attacker@evil.example>;tag=d1\r\n"
        "To: <sip:target@core.example>\r\n"
        "Call-ID: desync-1\r\n"
        "CSeq: 1 INVITE\r\n";
    const std::size_t swallowedPrefix = 20;
    const std::string stream =
        firstHeaders + "Content-Length: " +
        std::to_string(5 + swallowedPrefix) + "\r\n\r\n" + "HELLO" + second;

    const TcpStreamResult result = auditTcpStream(stream);
    CHECK(!result.ok);
    CHECK(hasCode(result.findings, "SIP_STREAM_BOUNDARY_MISMATCH") ||
          hasCode(result.findings, "SIP_BAD_START_LINE"));
}

SBC_TEST(cseq_rollback_inside_tcp_stream_detected) {
    const std::string stream =
        simpleMessage("stream-dialog", 2, "z9hG4bKseq1") +
        simpleMessage("stream-dialog", 3, "z9hG4bKseq2") +
        simpleMessage("stream-dialog", 1, "z9hG4bKseq3");
    const TcpStreamResult result = auditTcpStream(stream);
    CHECK(!result.ok);
    CHECK(hasCode(result.findings, "SIP_CSEQ_ROLLBACK"));
    CHECK_EQ(result.framedCount, static_cast<std::size_t>(3));
}

SBC_TEST(plaintext_sdp_in_stream_rejected) {
    const std::string sdp =
        "v=0\r\n"
        "o=t 1 1 IN IP4 203.0.113.10\r\n"
        "s=x\r\n"
        "c=IN IP4 203.0.113.10\r\n"
        "t=0 0\r\n"
        "m=audio 5004 RTP/AVP 0\r\n\r\n";
    const std::string message =
        "INVITE sip:b@core.example SIP/2.0\r\n"
        "Via: SIP/2.0/TCP 1.2.3.4;branch=z9hG4bKsdpstream\r\n"
        "Max-Forwards: 70\r\n"
        "From: <sip:a@example.com>;tag=t\r\n"
        "To: <sip:b@core.example>\r\n"
        "Call-ID: sdp-stream\r\n"
        "CSeq: 1 INVITE\r\n"
        "Contact: <sip:a@example.com>\r\n"
        "Content-Type: application/sdp\r\n"
        "Content-Length: " + std::to_string(sdp.size()) + "\r\n\r\n" + sdp;
    const TcpStreamResult result = auditTcpStream(message);
    CHECK(!result.ok);
    CHECK(hasCode(result.findings, "SDP_PLAINTEXT_RTP_DOWNGRADE"));
}

SBC_TEST(empty_stream_accepted) {
    const TcpStreamResult result = auditTcpStream("");
    CHECK(result.ok);
    CHECK_EQ(result.framedCount, static_cast<std::size_t>(0));
}

SBC_TEST_MAIN()
