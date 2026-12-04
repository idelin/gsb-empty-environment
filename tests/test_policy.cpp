#include <cstdlib>
#include <string>

#include "gs2/gs2_policy.hpp"

#include "test_framework.hpp"

using namespace gs2;

namespace {

std::string wrapTlv(unsigned tag, const std::string& content) {
    std::string tlv;
    tlv.push_back(static_cast<char>(tag));
    tlv.push_back(static_cast<char>(content.size()));
    tlv += content;
    return tlv;
}

std::string gssTokenFor(const Oid& oid, const std::string& inner = "gss") {
    std::string body =
        wrapTlv(0x06, std::string(oid.content().begin(), oid.content().end()));
    body += wrapTlv(0xA0, inner);
    return wrapTlv(0x60, body);
}

Gs2ServerConfig baseConfig() {
    Gs2ServerConfig config;
    config.saslMechanism = "SCRAM-SHA-256-PLUS";
    config.serverSupportsChannelBinding = true;
    config.channelBindingName = "tls-server-end-point";
    config.channelBindingData = std::string("\x01\x02\x03\x04", 4);
    return config;
}

std::string firstMessage(const std::string& header, const Oid& oid) {
    return header + gssTokenFor(oid);
}

const Oid& scram256Oid() {
    static const Oid oid = [] {
        Oid value;
        Gs2Error error = Oid::fromDotted("1.3.6.1.5.5.18", value);
        if (error != Gs2Error::Ok) {
            std::abort();
        }
        return value;
    }();
    return oid;
}

const Oid& scram1Oid() {
    static const Oid oid = [] {
        Oid value;
        Gs2Error error = Oid::fromDotted("1.3.6.1.5.5.14", value);
        if (error != Gs2Error::Ok) {
            std::abort();
        }
        return value;
    }();
    return oid;
}

}  // namespace

GS2_TEST(policy_accepts_matching_channel_binding) {
    Gs2ServerConfig config = baseConfig();
    Gs2Verification result;
    const std::string message =
        firstMessage("p=tls-server-end-point,,", scram256Oid());

    CHECK_EQ(verifyInitialMessage(config, message, result), Gs2Error::Ok);
    const std::string expected =
        std::string("p=tls-server-end-point,,") + config.channelBindingData;
    CHECK_EQ(result.channelBindingInput, expected);
    CHECK_EQ(result.header.cbFlag, CbFlag::Required);
}

GS2_TEST(policy_channel_binding_input_uses_raw_header) {
    Gs2ServerConfig config = baseConfig();
    Gs2Verification result;
    const std::string message =
        firstMessage("F,p=tls-server-end-point,a=alice,", scram256Oid());
    config.authorize = [](std::string_view authzid, std::string_view) {
        return authzid == "alice";
    };

    CHECK_EQ(verifyInitialMessage(config, message, result), Gs2Error::Ok);
    CHECK(result.channelBindingInput.rfind(
              "F,p=tls-server-end-point,a=alice,", 0) == 0);
    CHECK_EQ(result.header.authzid, std::string("alice"));
}

GS2_TEST(policy_blocks_y_downgrade_attack) {
    Gs2ServerConfig config = baseConfig();
    Gs2Verification result;
    const std::string message = firstMessage("y,,", scram256Oid());

    CHECK_EQ(verifyInitialMessage(config, message, result),
             Gs2Error::DowngradeAttempt);
}

GS2_TEST(policy_y_flag_allowed_when_server_lacks_cb) {
    Gs2ServerConfig config = baseConfig();
    config.serverSupportsChannelBinding = false;
    config.channelBindingData.clear();
    config.channelBindingName.clear();
    Gs2Verification result;
    const std::string message = firstMessage("y,,", scram256Oid());

    CHECK_EQ(verifyInitialMessage(config, message, result), Gs2Error::Ok);
    CHECK_EQ(result.channelBindingInput, std::string("y,,"));
}

GS2_TEST(policy_blocks_cb_name_mismatch) {
    Gs2ServerConfig config = baseConfig();
    Gs2Verification result;
    const std::string message =
        firstMessage("p=tls-unique,,", scram256Oid());

    CHECK_EQ(verifyInitialMessage(config, message, result),
             Gs2Error::ChannelBindingMismatch);
}

GS2_TEST(policy_blocks_p_flag_when_cb_unsupported) {
    Gs2ServerConfig config = baseConfig();
    config.serverSupportsChannelBinding = false;
    Gs2Verification result;
    const std::string message =
        firstMessage("p=tls-server-end-point,,", scram256Oid());

    CHECK_EQ(verifyInitialMessage(config, message, result),
             Gs2Error::ChannelBindingUnsupported);
}

GS2_TEST(policy_require_cb_blocks_none_flag) {
    Gs2ServerConfig config = baseConfig();
    config.requireChannelBinding = true;
    Gs2Verification result;
    const std::string message = firstMessage("n,,", scram256Oid());

    CHECK_EQ(verifyInitialMessage(config, message, result),
             Gs2Error::ChannelBindingRequired);
}

GS2_TEST(policy_rejects_mechanism_oid_mismatch) {
    Gs2ServerConfig config = baseConfig();
    Gs2Verification result;
    const std::string message = firstMessage("p=tls-server-end-point,,",
                                             scram1Oid());

    CHECK_EQ(verifyInitialMessage(config, message, result),
             Gs2Error::MechanismMismatch);
}

GS2_TEST(policy_rejects_malformed_header_escape) {
    Gs2ServerConfig config = baseConfig();
    Gs2Verification result;
    const std::string message =
        firstMessage("p=tls-server-end-point,a=admin=root,", scram256Oid());

    CHECK_EQ(verifyInitialMessage(config, message, result),
             Gs2Error::BareEqualsInAuthzid);
}

GS2_TEST(policy_rejects_injection_with_bare_comma) {
    // The bare comma terminates the gs2-header, so the injected "admin"
    // fragment becomes part of the GSS-API token region and fails DER
    // validation instead of being interpreted as an authorization identity.
    Gs2ServerConfig config = baseConfig();
    Gs2Verification result;
    const std::string message =
        "p=tls-server-end-point,a=root,admin" + gssTokenFor(scram256Oid());

    CHECK(verifyInitialMessage(config, message, result) != Gs2Error::Ok);
}

GS2_TEST(policy_rejects_injection_with_illegal_hex) {
    Gs2ServerConfig config = baseConfig();
    Gs2Verification result;
    const std::string message =
        firstMessage("p=tls-server-end-point,a=root=00,", scram256Oid());

    CHECK_EQ(verifyInitialMessage(config, message, result),
             Gs2Error::InvalidAuthzidEscape);
}

GS2_TEST(policy_fails_closed_without_authorizer) {
    Gs2ServerConfig config = baseConfig();
    Gs2Verification result;
    const std::string message =
        firstMessage("p=tls-server-end-point,a=root,", scram256Oid());

    CHECK_EQ(verifyInitialMessage(config, message, result),
             Gs2Error::AuthorizationRejected);
}

GS2_TEST(policy_authorizer_can_reject_privilege_escalation) {
    Gs2ServerConfig config = baseConfig();
    config.authorize = [](std::string_view authzid, std::string_view) {
        return authzid == "alice";  // "root" is not delegated
    };
    Gs2Verification result;
    const std::string message =
        firstMessage("p=tls-server-end-point,a=root,", scram256Oid());

    CHECK_EQ(verifyInitialMessage(config, message, result),
             Gs2Error::AuthorizationRejected);
}

GS2_TEST(policy_authorizer_accepts_delegated_identity) {
    Gs2ServerConfig config = baseConfig();
    config.authorize = [](std::string_view authzid, std::string_view) {
        return authzid == "alice";
    };
    Gs2Verification result;
    const std::string message =
        firstMessage("p=tls-server-end-point,a=alice,", scram256Oid());

    CHECK_EQ(verifyInitialMessage(config, message, result), Gs2Error::Ok);
}

GS2_TEST(policy_rejects_truncated_message_without_token) {
    Gs2ServerConfig config = baseConfig();
    Gs2Verification result;
    CHECK_EQ(verifyInitialMessage(config, "p=tls-server-end-point,,", result),
             Gs2Error::Truncated);
}

GS2_TEST(policy_rejects_malformed_der_token) {
    Gs2ServerConfig config = baseConfig();
    Gs2Verification result;
    const std::string message =
        std::string("p=tls-server-end-point,,") +
        std::string("\x60\x03\x06\x01", 4);

    CHECK_EQ(verifyInitialMessage(config, message, result),
             Gs2Error::Truncated);
}

GS2_TEST(policy_unknown_negotiated_mechanism) {
    Gs2ServerConfig config = baseConfig();
    config.saslMechanism = "MY-MECH";
    Gs2Verification result;
    const std::string message =
        firstMessage("p=tls-server-end-point,,", scram256Oid());

    CHECK_EQ(verifyInitialMessage(config, message, result),
             Gs2Error::UnknownMechanism);
}
