#include <string>
#include <vector>

#include "gs2/gss_token.hpp"
#include "gs2/mechanism_registry.hpp"

#include "test_framework.hpp"

using namespace gs2;

namespace {

std::string binary(std::initializer_list<unsigned> values) {
    std::string result;
    for (unsigned value : values) {
        result.push_back(static_cast<char>(value));
    }
    return result;
}

std::string wrapTlv(unsigned tag, const std::string& content) {
    std::string tlv;
    tlv.push_back(static_cast<char>(tag));
    if (content.size() < 0x80) {
        tlv.push_back(static_cast<char>(content.size()));
    } else {
        tlv.push_back(static_cast<char>(0x81));
        tlv.push_back(static_cast<char>(content.size()));
    }
    tlv += content;
    return tlv;
}

// [APPLICATION 0] { OID, [0] inner }
std::string buildToken(const Oid& oid, const std::string& inner,
                       const std::string& extra = "") {
    std::string body;
    std::string oidContent(oid.content().begin(), oid.content().end());
    body += wrapTlv(0x06, oidContent);
    body += wrapTlv(0xA0, inner);
    body += extra;
    return wrapTlv(0x60, body);
}

}  // namespace

GS2_TEST(token_parses_scram_sha256_initial_context) {
    MechanismRegistry registry = MechanismRegistry::createDefault();
    const Oid* expected = nullptr;
    CHECK_EQ(registry.lookup("SCRAM-SHA-256", expected), Gs2Error::Ok);

    const std::string token = buildToken(*expected, std::string("inner-data"));
    InitialContextToken parsed;
    CHECK_EQ(parseInitialContextToken(token, parsed), Gs2Error::Ok);
    CHECK(parsed.mechanism == *expected);
    CHECK_EQ(std::string(parsed.innerToken), std::string("inner-data"));
}

GS2_TEST(token_plus_variant_shares_oid) {
    MechanismRegistry registry = MechanismRegistry::createDefault();
    const Oid* plusOid = nullptr;
    const Oid* baseOid = nullptr;
    CHECK_EQ(registry.lookup("SCRAM-SHA-1-PLUS", plusOid), Gs2Error::Ok);
    CHECK_EQ(registry.lookup("SCRAM-SHA-1", baseOid), Gs2Error::Ok);
    CHECK(*plusOid == *baseOid);
}

GS2_TEST(token_rejects_wrong_outer_tag) {
    MechanismRegistry registry = MechanismRegistry::createDefault();
    const Oid* expected = nullptr;
    CHECK_EQ(registry.lookup("GS2-KRB5", expected), Gs2Error::Ok);

    std::string body =
        wrapTlv(0x06, std::string(expected->content().begin(),
                                  expected->content().end()));
    body += wrapTlv(0xA0, std::string("x"));
    const std::string token = wrapTlv(0x30, body);  // plain SEQUENCE

    InitialContextToken parsed;
    CHECK_EQ(parseInitialContextToken(token, parsed), Gs2Error::InvalidDer);
}

GS2_TEST(token_rejects_trailing_bytes) {
    MechanismRegistry registry = MechanismRegistry::createDefault();
    const Oid* expected = nullptr;
    CHECK_EQ(registry.lookup("SCRAM-SHA-256", expected), Gs2Error::Ok);

    std::string token = buildToken(*expected, std::string("inner"));
    token.push_back('\0');
    InitialContextToken parsed;
    CHECK_EQ(parseInitialContextToken(token, parsed), Gs2Error::InvalidDer);
}

GS2_TEST(token_rejects_missing_inner_token) {
    MechanismRegistry registry = MechanismRegistry::createDefault();
    const Oid* expected = nullptr;
    CHECK_EQ(registry.lookup("SCRAM-SHA-256", expected), Gs2Error::Ok);

    const std::string body = wrapTlv(
        0x06, std::string(expected->content().begin(), expected->content().end()));
    const std::string token = wrapTlv(0x60, body);
    InitialContextToken parsed;
    CHECK_EQ(parseInitialContextToken(token, parsed), Gs2Error::Truncated);
}

GS2_TEST(token_rejects_wrong_inner_tag) {
    MechanismRegistry registry = MechanismRegistry::createDefault();
    const Oid* expected = nullptr;
    CHECK_EQ(registry.lookup("SCRAM-SHA-256", expected), Gs2Error::Ok);

    std::string body =
        wrapTlv(0x06, std::string(expected->content().begin(),
                                  expected->content().end()));
    body += wrapTlv(0x81, std::string("inner"));  // [1] instead of [0]
    const std::string token = wrapTlv(0x60, body);
    InitialContextToken parsed;
    CHECK_EQ(parseInitialContextToken(token, parsed), Gs2Error::InvalidDer);
}

GS2_TEST(token_rejects_truncated_length) {
    InitialContextToken parsed;
    CHECK_EQ(parseInitialContextToken(binary({0x60, 0x10, 0x06, 0x01}),
                                      parsed),
             Gs2Error::Truncated);
}

GS2_TEST(token_rejects_indefinite_length) {
    InitialContextToken parsed;
    // 0x60 0x80 is indefinite length, forbidden by DER.
    CHECK_EQ(parseInitialContextToken(binary({0x60, 0x80, 0x00, 0x00}),
                                      parsed),
             Gs2Error::InvalidDer);
}

GS2_TEST(token_rejects_nonminimal_length) {
    InitialContextToken parsed;
    // Long-form length 0x81 0x05 encoding the value 5 is non-minimal.
    CHECK_EQ(parseInitialContextToken(
                 binary({0x60, 0x81, 0x05, 0x06, 0x01, 0x2B, 0xA0}),
                 parsed),
             Gs2Error::InvalidDer);
}

GS2_TEST(token_accepts_long_form_length) {
    MechanismRegistry registry = MechanismRegistry::createDefault();
    const Oid* expected = nullptr;
    CHECK_EQ(registry.lookup("SCRAM-SHA-256", expected), Gs2Error::Ok);

    const std::string inner(200, 'i');
    const std::string token = buildToken(*expected, inner);
    InitialContextToken parsed;
    CHECK_EQ(parseInitialContextToken(token, parsed), Gs2Error::Ok);
    CHECK_EQ(parsed.innerToken.size(), 200u);
}

GS2_TEST(registry_rejects_unknown_mechanism) {
    MechanismRegistry registry = MechanismRegistry::createDefault();
    const Oid* oid = nullptr;
    CHECK_EQ(registry.lookup("NO-SUCH-MECH", oid),
             Gs2Error::UnknownMechanism);
}

GS2_TEST(registry_rejects_bad_registration_oid) {
    MechanismRegistry registry;
    CHECK_EQ(registry.registerMechanism("X", "not-an-oid"),
             Gs2Error::InvalidOid);
}
