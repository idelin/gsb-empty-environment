#include "test_check.hpp"
#include "test_helpers.hpp"

#include <string>

using namespace sbc;
using namespace sbc_test;

namespace {

std::string sdpWithMedia(const std::string& mediaLine,
                         const std::string& mediaAttributes = "",
                         const std::string& connectionLine =
                             "c=IN IP4 203.0.113.10\n") {
    std::string sdp =
        "v=0\n"
        "o=tester 1 1 IN IP4 203.0.113.10\n"
        "s=test\n"
        + connectionLine +
        "t=0 0\n"
        + mediaLine + "\n";
    if (!mediaAttributes.empty()) {
        sdp += mediaAttributes;
    }
    return sdp;
}

const char* kStrongCrypto =
    "a=crypto:1 AES_CM_128_HMAC_SHA1_80 inline:"
    "dvlI69rZ3fQ8kQ2xY7nM4pR6tVw9bC1eH3jK5mN8qA=\n";

} // namespace

SBC_TEST(good_sdes_srtp_accepted) {
    const std::vector<Finding> findings = auditSdpBytes(goodSdesSdp());
    if (hasError(findings)) {
        for (const Finding& f : findings) {
            std::printf("    unexpected SDP finding: %s %s\n", f.code.c_str(),
                        f.message.c_str());
        }
    }
    CHECK(!hasError(findings));
    CHECK(!hasCode(findings, "SDP_PLAINTEXT_RTP_DOWNGRADE"));
}

SBC_TEST(good_dtls_sha256_setup_accepted) {
    const std::vector<Finding> findings = auditSdpBytes(goodDtlsSdp());
    if (hasError(findings)) {
        for (const Finding& f : findings) {
            std::printf("    unexpected DTLS finding: %s %s\n", f.code.c_str(),
                        f.message.c_str());
        }
    }
    CHECK(!hasError(findings));
    const SdpDocument doc = parseSdp(goodDtlsSdp());
    CHECK_EQ(doc.media.size(), static_cast<std::size_t>(2));
    CHECK_EQ(doc.media[0].setupValues.size(), static_cast<std::size_t>(1));
    CHECK_EQ(doc.media[0].fingerprints.size(), static_cast<std::size_t>(1));
    CHECK(doc.media[0].fingerprints[0].sha256WellFormed);
}

SBC_TEST(plaintext_rtp_avp_downgrade_rejected) {
    // The headline downgrade: MITM rewrites the secure profile to plain RTP.
    const std::string downgraded = sdpWithMedia(
        "m=audio 5004 RTP/AVP 0 111",
        "a=rtpmap:111 opus/48000/2\n");
    const std::vector<Finding> findings = auditSdpBytes(downgraded);
    CHECK(hasError(findings));
    CHECK(hasCode(findings, "SDP_PLAINTEXT_RTP_DOWNGRADE"));

    // AVPF and prefixed plaintext profiles are also rejected.
    CHECK(hasCode(auditSdpBytes(sdpWithMedia("m=video 5006 RTP/AVPF 96")),
                  "SDP_PLAINTEXT_RTP_DOWNGRADE"));
    CHECK(hasCode(auditSdpBytes(sdpWithMedia("m=audio 5004 UDP/RTP/AVP 0")),
                  "SDP_PLAINTEXT_RTP_DOWNGRADE"));

    // isPlaintextRtpProfile must not confuse RTP/SAVP with RTP/AVP.
    CHECK(isPlaintextRtpProfile("RTP/AVP"));
    CHECK(isPlaintextRtpProfile("UDP/RTP/AVPF"));
    CHECK(!isPlaintextRtpProfile("RTP/SAVP"));
    CHECK(!isPlaintextRtpProfile("UDP/TLS/RTP/SAVPF"));
}

SBC_TEST(unencrypted_srtp_parameter_bypass_rejected) {
    // Attacker keeps a strong crypto suite line but adds the session parameter
    // that disables SRTP encryption.
    const std::string bypass = sdpWithMedia(
        "m=audio 5004 RTP/SAVP 111",
        std::string(kStrongCrypto) + "a=crypto:2 AES_CM_128_HMAC_SHA1_80 "
                                     "inline:dvlI69rZ3fQ8kQ2xY7nM4pR6tVw9bC1eH3jK5mN8qA= "
                                     "UNENCRYPTED_SRTP\n");
    const std::vector<Finding> findings = auditSdpBytes(bypass);
    CHECK(hasError(findings));
    CHECK(hasCode(findings, "SDP_CRYPTO_UNENCRYPTED_SRTP"));

    const std::string bypassRtp = sdpWithMedia(
        "m=audio 5004 RTP/SAVP 111",
        std::string(kStrongCrypto) +
            "a=crypto:2 AES_CM_256_HMAC_SHA1_80 inline:"
            "AAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAA= UNENCRYPTED_RTP\n");
    CHECK(hasCode(auditSdpBytes(bypassRtp), "SDP_CRYPTO_UNENCRYPTED_SRTP"));

    // Without the rogue parameter the same strong suite is accepted.
    CHECK(!hasError(auditSdpBytes(sdpWithMedia("m=audio 5004 RTP/SAVP 111",
                                               kStrongCrypto))));
}

SBC_TEST(weak_and_unlisted_crypto_suites_rejected) {
    const std::string weak32 = sdpWithMedia(
        "m=audio 5004 RTP/SAVP 111",
        "a=crypto:1 AES_CM_128_HMAC_SHA1_32 inline:"
        "dvlI69rZ3fQ8kQ2xY7nM4pR6tVw9bC1eH3jK5mN\n");
    CHECK(hasCode(auditSdpBytes(weak32), "SDP_CRYPTO_WEAK_SUITE"));

    const std::string unknown = sdpWithMedia(
        "m=audio 5004 RTP/SAVP 111",
        "a=crypto:1 DES_CBC_HMAC_SHA1_80 inline:"
        "dvlI69rZ3fQ8kQ2xY7nM4pR6tVw9bC1eH3jK5mN8qA=\n");
    const std::vector<Finding> f = auditSdpBytes(unknown);
    CHECK(hasCode(f, "SDP_CRYPTO_SUITE_NOT_ALLOWED") ||
          hasCode(f, "SDP_CRYPTO_WEAK_SUITE"));
}

SBC_TEST(duplicate_c_line_media_hijack_rejected) {
    const std::string dupC =
        "v=0\n"
        "o=t 1 1 IN IP4 203.0.113.10\n"
        "s=x\n"
        "c=IN IP4 203.0.113.10\n"
        "t=0 0\n"
        "m=audio 5004 RTP/SAVP 111\n"
        "c=IN IP4 203.0.113.10\n"
        "a=crypto:1 AES_CM_128_HMAC_SHA1_80 inline:"
        "dvlI69rZ3fQ8kQ2xY7nM4pR6tVw9bC1eH3jK5mN8qA=\n"
        "c=IN IP4 192.168.1.66\n";
    const std::vector<Finding> findings = auditSdpBytes(dupC);
    CHECK(hasCode(findings, "SDP_DUPLICATE_C_LINE"));
    CHECK(hasError(findings));

    const std::string dupSessionC =
        "v=0\n"
        "o=t 1 1 IN IP4 203.0.113.10\n"
        "s=x\n"
        "c=IN IP4 203.0.113.10\n"
        "c=IN IP4 10.0.0.99\n"
        "t=0 0\n"
        "m=audio 5004 RTP/SAVP 111\n"
        "a=crypto:1 AES_CM_128_HMAC_SHA1_80 inline:"
        "dvlI69rZ3fQ8kQ2xY7nM4pR6tVw9bC1eH3jK5mN8qA=\n";
    CHECK(hasCode(auditSdpBytes(dupSessionC), "SDP_DUPLICATE_C_LINE"));
}

SBC_TEST(duplicate_m_line_injection_rejected) {
    // Legit secure audio section followed by an injected second audio section
    // pointing at the attacker's port/address.
    const std::string dupM =
        "v=0\n"
        "o=t 1 1 IN IP4 203.0.113.10\n"
        "s=x\n"
        "c=IN IP4 203.0.113.10\n"
        "t=0 0\n"
        "m=audio 5004 RTP/SAVP 111\n"
        "a=crypto:1 AES_CM_128_HMAC_SHA1_80 inline:"
        "dvlI69rZ3fQ8kQ2xY7nM4pR6tVw9bC1eH3jK5mN8qA=\n"
        "m=audio 6000 RTP/AVP 0\n"
        "c=IN IP4 198.51.100.77\n";
    const std::vector<Finding> findings = auditSdpBytes(dupM);
    CHECK(hasCode(findings, "SDP_DUPLICATE_M_LINE"));
    CHECK(hasCode(findings, "SDP_PLAINTEXT_RTP_DOWNGRADE"));
    CHECK(hasError(findings));
}

SBC_TEST(dtls_fingerprint_and_setup_validation) {
    // sha-1 fingerprint is rejected by the sha-256 policy.
    const std::string sha1 = sdpWithMedia(
        "m=audio 5006 UDP/TLS/RTP/SAVPF 111",
        "a=setup:actpass\n"
        "a=fingerprint:sha-1 "
        "11:22:33:44:55:66:77:88:99:AA:BB:CC:DD:EE:FF:00:11:22:33:44\n");
    CHECK(hasCode(auditSdpBytes(sha1), "SDP_FINGERPRINT_WEAK_ALGORITHM"));

    // Truncated sha-256 digest is malformed.
    const std::string shortFp = sdpWithMedia(
        "m=audio 5006 UDP/TLS/RTP/SAVPF 111",
        "a=setup:active\n"
        "a=fingerprint:sha-256 11:22:33\n");
    CHECK(hasCode(auditSdpBytes(shortFp), "SDP_FINGERPRINT_MALFORMED"));

    // Illegal setup value.
    const std::string badSetup = sdpWithMedia(
        "m=audio 5006 UDP/TLS/RTP/SAVPF 111",
        "a=setup:maybe\n"
        "a=fingerprint:sha-256 "
        "11:22:33:44:55:66:77:88:99:AA:BB:CC:DD:EE:FF:00:"
        "11:22:33:44:55:66:77:88:99:AA:BB:CC:DD:EE:FF:00\n");
    CHECK(hasCode(auditSdpBytes(badSetup), "SDP_SETUP_INVALID"));

    // TLS profile without fingerprint/setup.
    const std::string missingDtls =
        sdpWithMedia("m=audio 5006 UDP/TLS/RTP/SAVPF 111");
    const std::vector<Finding> f = auditSdpBytes(missingDtls);
    CHECK(hasCode(f, "SDP_DTLS_FINGERPRINT_MISSING"));
    CHECK(hasCode(f, "SDP_DTLS_SETUP_MISSING"));
}

SBC_TEST(savp_requires_crypto) {
    const std::string noCrypto = sdpWithMedia("m=audio 5004 RTP/SAVP 111");
    CHECK(hasCode(auditSdpBytes(noCrypto), "SDP_SDES_CRYPTO_REQUIRED"));
}

SBC_TEST(sdp_deep_inspected_inside_sip_body) {
    const std::string attackSdp = sdpWithMedia(
        "m=audio 5004 RTP/AVP 0\n",
        "");
    const std::string sip = inviteWithSdp(attackSdp);
    const SipAuditResult result = auditSip(sip);
    CHECK(!result.ok);
    CHECK(hasCode(result.findings, "SDP_PLAINTEXT_RTP_DOWNGRADE"));

    const std::string secureSip = inviteWithSdp(goodDtlsSdp());
    const SipAuditResult okResult = auditSip(secureSip);
    if (!okResult.ok) {
        for (const Finding& f : okResult.findings) {
            std::printf("    integrated finding: %s %s\n", f.code.c_str(),
                        f.message.c_str());
        }
    }
    CHECK(okResult.ok);
}

SBC_TEST(malformed_sdp_lines_rejected) {
    const std::string garbage =
        "this is not sdp\n"
        "v=0\n"
        "o=t 1 1 IN IP4 1.2.3.4\n"
        "s=x\n"
        "c=IN IP4 1.2.3.4\n"
        "t=0 0\n"
        "m=audio 5004 RTP/SAVP 111\n"
        + std::string(kStrongCrypto);
    CHECK(hasCode(auditSdpBytes(garbage), "SDP_MALFORMED_LINE"));

    CHECK(hasCode(auditSdpBytes(""), "SDP_VERSION_MISSING"));
}

SBC_TEST_MAIN()
