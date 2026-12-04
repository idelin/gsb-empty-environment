#include <string>
#include <string_view>

#include "gs2/gs2_header.hpp"

#include "test_framework.hpp"

using namespace gs2;

namespace {

Gs2Error parse(std::string_view message, Gs2Header& header) {
    return parseGs2Header(message, header);
}

}  // namespace

GS2_TEST(header_none_binding) {
    Gs2Header header;
    CHECK_EQ(parse("n,,payload", header), Gs2Error::Ok);
    CHECK_EQ(header.cbFlag, CbFlag::None);
    CHECK(!header.frameFlag);
    CHECK(!header.hasAuthzid);
    CHECK_EQ(header.headerLength, 3u);
}

GS2_TEST(header_supports_binding) {
    Gs2Header header;
    CHECK_EQ(parse("y,,rest", header), Gs2Error::Ok);
    CHECK_EQ(header.cbFlag, CbFlag::Supports);
    CHECK_EQ(header.headerLength, 3u);
}

GS2_TEST(header_required_binding_with_name) {
    Gs2Header header;
    CHECK_EQ(parse("p=tls-server-end-point,,gss", header), Gs2Error::Ok);
    CHECK_EQ(header.cbFlag, CbFlag::Required);
    CHECK_EQ(header.cbName, std::string("tls-server-end-point"));
    CHECK_EQ(header.headerLength, 24u);
}

GS2_TEST(header_authzid_round_trip) {
    Gs2Header header;
    CHECK_EQ(parse("n,a=user=2Cadmin=3D1,payload", header), Gs2Error::Ok);
    CHECK(header.hasAuthzid);
    CHECK_EQ(header.authzid, std::string("user,admin=1"));
}

GS2_TEST(header_uppercase_hex_escape_accepted) {
    Gs2Header header;
    CHECK_EQ(parse("n,a=alice=2Cteam,payload", header), Gs2Error::Ok);
    CHECK_EQ(header.authzid, std::string("alice,team"));
}

GS2_TEST(header_frame_flag_prefix) {
    Gs2Header header;
    CHECK_EQ(parse("F,p=tls-unique,,gss", header), Gs2Error::Ok);
    CHECK(header.frameFlag);
    CHECK_EQ(header.cbFlag, CbFlag::Required);
    CHECK_EQ(header.cbName, std::string("tls-unique"));
}

GS2_TEST(header_frame_flag_with_authzid) {
    Gs2Header header;
    CHECK_EQ(parse("F,y,a=root=3D0,rest", header), Gs2Error::Ok);
    CHECK(header.frameFlag);
    CHECK_EQ(header.cbFlag, CbFlag::Supports);
    CHECK(header.hasAuthzid);
    CHECK_EQ(header.authzid, std::string("root=0"));
}

GS2_TEST(header_rejects_empty_input) {
    Gs2Header header;
    CHECK_EQ(parse("", header), Gs2Error::EmptyInput);
}

GS2_TEST(header_rejects_missing_final_comma) {
    Gs2Header header;
    CHECK_EQ(parse("n,payload", header), Gs2Error::MissingCsv);
}

GS2_TEST(header_rejects_truncated_after_binding) {
    Gs2Header header;
    CHECK_EQ(parse("n,", header), Gs2Error::Truncated);
}

GS2_TEST(header_rejects_unknown_flag) {
    Gs2Header header;
    CHECK_EQ(parse("z,,rest", header), Gs2Error::InvalidBindingFlag);
}

GS2_TEST(header_rejects_bare_p_flag) {
    Gs2Header header;
    CHECK_EQ(parse("p,,rest", header), Gs2Error::InvalidBindingFlag);
}

GS2_TEST(header_rejects_empty_cb_name) {
    Gs2Header header;
    CHECK_EQ(parse("p=,,rest", header), Gs2Error::EmptyChannelBindingName);
}

GS2_TEST(header_rejects_bad_frame_flag) {
    Gs2Header header;
    CHECK_EQ(parse("Fx,n,,rest", header), Gs2Error::UnsupportedFrameFlag);
}

GS2_TEST(header_rejects_unknown_second_field) {
    Gs2Header header;
    CHECK_EQ(parse("n,b=alice,rest", header), Gs2Error::InvalidAuthzid);
}

GS2_TEST(unescape_accepts_2c_and_3d) {
    std::string decoded;
    CHECK_EQ(unescapeAuthzid("a=2Cb=3Dc", decoded), Gs2Error::Ok);
    CHECK_EQ(decoded, std::string("a,b=c"));
}

GS2_TEST(unescape_rejects_empty) {
    std::string decoded;
    CHECK_EQ(unescapeAuthzid("", decoded), Gs2Error::EmptyAuthzid);
}

GS2_TEST(unescape_rejects_bare_comma) {
    std::string decoded;
    CHECK_EQ(unescapeAuthzid("alice,admin", decoded),
             Gs2Error::BareCommaInAuthzid);
}

GS2_TEST(unescape_rejects_bare_equals) {
    std::string decoded;
    // "ad" are hex digits but do not encode 2C/3D -> illegal escape value.
    CHECK_EQ(unescapeAuthzid("alice=admin", decoded),
             Gs2Error::InvalidAuthzidEscape);
    // Non-hexadecimal digits after '=' make it a bare equals sign.
    CHECK_EQ(unescapeAuthzid("alice=ZZ", decoded),
             Gs2Error::BareEqualsInAuthzid);
    CHECK_EQ(unescapeAuthzid("alice=2", decoded),
             Gs2Error::BareEqualsInAuthzid);
    CHECK_EQ(unescapeAuthzid("alice=", decoded),
             Gs2Error::BareEqualsInAuthzid);
}

GS2_TEST(unescape_rejects_disallowed_escape_letters) {
    std::string decoded;
    CHECK_EQ(unescapeAuthzid("alice=gg", decoded),
             Gs2Error::BareEqualsInAuthzid);
}

GS2_TEST(unescape_rejects_disallowed_escape_value) {
    std::string decoded;
    CHECK_EQ(unescapeAuthzid("alice=20", decoded),
             Gs2Error::InvalidAuthzidEscape);
}

GS2_TEST(header_bare_comma_terminates_authzid_field) {
    // A bare comma is the field delimiter. The strict parser stops at the
    // final header comma; any injected remainder is outside the gs2-header
    // and is rejected downstream when parsed as the GSS-API token.
    Gs2Header header;
    CHECK_EQ(parse("n,a=alice,rest", header), Gs2Error::Ok);
    CHECK(header.hasAuthzid);
    CHECK_EQ(header.authzid, std::string("alice"));
    CHECK_EQ(header.headerLength, 10u);
}

GS2_TEST(header_rejects_bare_equals_in_authzid) {
    Gs2Header header;
    CHECK_EQ(parse("n,a=alice=admin,rest", header),
             Gs2Error::InvalidAuthzidEscape);
    Gs2Header header2;
    CHECK_EQ(parse("n,a=alice=ZZ,rest", header2),
             Gs2Error::BareEqualsInAuthzid);
}

GS2_TEST(header_rejects_bad_escape_in_authzid) {
    Gs2Header header;
    CHECK_EQ(parse("n,a=alice=41,rest", header),
             Gs2Error::InvalidAuthzidEscape);
}

GS2_TEST(header_rejects_empty_authzid_value) {
    Gs2Header header;
    CHECK_EQ(parse("n,a=,rest", header), Gs2Error::EmptyAuthzid);
}
