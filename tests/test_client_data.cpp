#include "test_framework.hpp"

#include "u2f/client_data.hpp"

#include <string>
#include <string_view>

namespace {

bool parse(std::string_view json, u2f::ClientData& data) {
    u2f::Error error = u2f::Error::Ok;
    return u2f::parse_client_data(json, data, error);
}

} // namespace

U2F_TEST("clientData parses registration and assertion typ fields") {
    u2f::ClientData registration{};
    CHECK_TRUE(parse(
        "{\"typ\":\"navigator.id.finishEnrollment\","
        "\"challenge\":\"QUJDREVGR0hJSktMTU5PUFFSU1RVVldYWVpbXF1eX2A\","
        "\"origin\":\"https://example.com\"}",
        registration));
    CHECK_EQ(registration.typ, std::string(u2f::kClientDataTypeRegistration));
    CHECK_EQ(registration.origin, std::string("https://example.com"));
    CHECK_EQ(registration.challenge.size(), 43u);

    u2f::ClientData authentication{};
    CHECK_TRUE(parse(
        "{\"typ\":\"navigator.id.getAssertion\",\"challenge\":\"abc-_DEF\","
        "\"origin\":\"https://login.example.org:8443\"}",
        authentication));
    CHECK_EQ(authentication.typ, std::string(u2f::kClientDataTypeAuthentication));
    CHECK_EQ(authentication.origin, std::string("https://login.example.org:8443"));
    CHECK_EQ(authentication.challenge, std::string("abc-_DEF"));
}

U2F_TEST("clientData accepts extra fields and unicode escapes") {
    u2f::ClientData data{};
    CHECK_TRUE(parse(
        "{\"cid\":\"channel-id\",\"typ\":\"navigator.id.getAssertion\","
        "\"challenge\":\"ch\",\"origin\":\"https://example.\\u0063om\","
        "\"nested\":{\"a\":[1,2,true,null]},\"hashAlg\":\"SHA256\"}",
        data));
    CHECK_EQ(data.origin, std::string("https://example.com"));
    CHECK_EQ(data.typ, std::string("navigator.id.getAssertion"));
}

U2F_TEST("clientData rejects malformed and ambiguous JSON") {
    u2f::ClientData data{};
    u2f::Error error = u2f::Error::Ok;

    CHECK_FALSE(u2f::parse_client_data("{not json}", data, error));
    CHECK_EQ(error, u2f::Error::JsonParseError);

    CHECK_FALSE(u2f::parse_client_data(
        "{\"typ\":\"navigator.id.getAssertion\",\"challenge\":\"c\","
        "\"origin\":\"https://example.com\"} trailing",
        data, error));
    CHECK_EQ(error, u2f::Error::JsonParseError);

    CHECK_FALSE(u2f::parse_client_data(
        "{\"typ\":\"navigator.id.getAssertion\","
        "\"challenge\":\"c\",\"origin\":\"https://example.com\","
        "\"typ\":\"navigator.id.finishEnrollment\"}",
        data, error));
    CHECK_EQ(error, u2f::Error::JsonParseError);

    CHECK_FALSE(u2f::parse_client_data(
        "{\"typ\":\"navigator.id.getAssertion\",\"challenge\":\"c\"}", data, error));
    CHECK_EQ(error, u2f::Error::ClientDataMissingField);

    CHECK_FALSE(u2f::parse_client_data(
        "{\"typ\":\"navigator.id.getAssertion\",\"challenge\":7,"
        "\"origin\":\"https://example.com\"}",
        data, error));
    CHECK_EQ(error, u2f::Error::ClientDataMissingField);

    CHECK_FALSE(u2f::parse_client_data("[1,2,3]", data, error));
    CHECK_EQ(error, u2f::Error::JsonParseError);

    CHECK_FALSE(u2f::parse_client_data("", data, error));
    CHECK_EQ(error, u2f::Error::JsonParseError);
}
