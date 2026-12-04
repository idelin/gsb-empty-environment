#include <string>
#include <vector>

#include "gs2/oid.hpp"

#include "test_framework.hpp"

using namespace gs2;

namespace {

std::vector<std::uint8_t> bytes(std::initializer_list<unsigned> values) {
    std::vector<std::uint8_t> result;
    for (unsigned value : values) {
        result.push_back(static_cast<std::uint8_t>(value));
    }
    return result;
}

}  // namespace

GS2_TEST(oid_dotted_to_content_known_mechanisms) {
    Oid krb5;
    CHECK_EQ(Oid::fromDotted("1.2.840.113554.1.2.2", krb5), Gs2Error::Ok);
    CHECK(krb5.content() ==
          bytes({0x2A, 0x86, 0x48, 0x86, 0xF7, 0x12, 0x01, 0x02, 0x02}));

    Oid spnego;
    CHECK_EQ(Oid::fromDotted("1.3.6.1.5.5.2", spnego), Gs2Error::Ok);
    CHECK(spnego.content() == bytes({0x2B, 0x06, 0x01, 0x05, 0x05, 0x02}));

    Oid scram256;
    CHECK_EQ(Oid::fromDotted("1.3.6.1.5.5.18", scram256), Gs2Error::Ok);
    CHECK(scram256.content() ==
          bytes({0x2B, 0x06, 0x01, 0x05, 0x05, 0x12}));
}

GS2_TEST(oid_content_round_trips_to_dotted) {
    Oid oid;
    CHECK_EQ(Oid::fromContent(
                 bytes({0x2B, 0x06, 0x01, 0x05, 0x05, 0x0E}), oid),
             Gs2Error::Ok);
    CHECK_EQ(oid.dotted(), std::string("1.3.6.1.5.5.14"));
}

GS2_TEST(oid_multi_byte_base128_arc) {
    Oid oid;
    // 1.2.840.113554.1.18: 840 -> 0x86 0x48, 113554 -> 0x86 0xF7 0x12.
    CHECK_EQ(Oid::fromContent(
                 bytes({0x2A, 0x86, 0x48, 0x86, 0xF7, 0x12, 0x01, 0x12}),
                 oid),
             Gs2Error::Ok);
    CHECK_EQ(oid.dotted(), std::string("1.2.840.113554.1.18"));
}

GS2_TEST(oid_rejects_empty) {
    Oid oid;
    CHECK_EQ(Oid::fromDotted("", oid), Gs2Error::InvalidOid);
    CHECK_EQ(Oid::fromContent({}, oid), Gs2Error::InvalidOid);
}

GS2_TEST(oid_rejects_bad_dotted_syntax) {
    Oid oid;
    CHECK_EQ(Oid::fromDotted("1.3.x.5", oid), Gs2Error::InvalidOid);
    CHECK_EQ(Oid::fromDotted("3.1", oid), Gs2Error::InvalidOid);
    CHECK_EQ(Oid::fromDotted("1.40", oid), Gs2Error::InvalidOid);
    CHECK_EQ(Oid::fromDotted("1", oid), Gs2Error::InvalidOid);
    CHECK_EQ(Oid::fromDotted("1..3", oid), Gs2Error::InvalidOid);
    CHECK_EQ(Oid::fromDotted("1.03", oid), Gs2Error::InvalidOid);
}

GS2_TEST(oid_rejects_non_minimal_content) {
    Oid oid;
    // Leading 0x80 inside a base-128 group is non-minimal.
    CHECK_EQ(Oid::fromContent(bytes({0x2B, 0x80, 0x06}), oid),
             Gs2Error::InvalidOid);
    // Dangling continuation byte.
    CHECK_EQ(Oid::fromContent(bytes({0x2B, 0x86}), oid),
             Gs2Error::InvalidOid);
}
