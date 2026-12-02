#include "mini_test.hpp"

#include "gsb/pkinit/oid.hpp"
#include "gsb/pkinit/sid.hpp"

#include <string>

using namespace gsb::pkinit;
using namespace gsb::pkinit::der;

namespace {

Bytes hexBytes(const std::string& hex) {
    Bytes out;
    for (std::size_t i = 0; i + 1 < hex.size(); i += 2) {
        auto nibble = [](char ch) -> unsigned {
            if (ch >= '0' && ch <= '9') return static_cast<unsigned>(ch - '0');
            if (ch >= 'a' && ch <= 'f') return static_cast<unsigned>(ch - 'a' + 10);
            return static_cast<unsigned>(ch - 'A' + 10);
        };
        out.push_back(static_cast<std::uint8_t>((nibble(hex[i]) << 4) | nibble(hex[i + 1])));
    }
    return out;
}

std::string hexString(const Bytes& bytes) {
    static const char* digits = "0123456789abcdef";
    std::string out;
    for (std::uint8_t byte : bytes) {
        out.push_back(digits[byte >> 4]);
        out.push_back(digits[byte & 0x0F]);
    }
    return out;
}

}  // namespace

GSB_TEST(oid_known_der_content_bytes) {
    GSB_CHECK_EQ(hexString(kOidNtdsCaSecurityExt.content()),
                 std::string("2b0601040182371902"));
    GSB_CHECK_EQ(hexString(kOidMsUpn.content()),
                 std::string("2b060104018237140203"));
    GSB_CHECK_EQ(hexString(kOidPkinitSan.content()),
                 std::string("2b0601050202"));
    GSB_CHECK_EQ(hexString(kOidClientAuth.content()),
                 std::string("2b06010505070302"));
    GSB_CHECK_EQ(hexString(kOidPkinitClientAuthMs.content()),
                 std::string("2b060105020304"));
    GSB_CHECK_EQ(kOidNtdsObjectSid.dotted(), std::string("1.3.6.1.4.1.311.25.2.1"));
}

GSB_TEST(oid_dotted_roundtrip_and_equality) {
    Oid parsed = Oid::fromContent(ByteView(kOidMsUpn.content()));
    GSB_CHECK(parsed == kOidMsUpn);
    GSB_CHECK_EQ(parsed.dotted(), std::string("1.3.6.1.4.1.311.20.2.3"));
    GSB_CHECK(kOidNtdsCaSecurityExt.hasPrefix(Oid::fromDotted("1.3.6.1.4.1.311.25")));
    GSB_CHECK(!kOidNtdsCaSecurityExt.hasPrefix(kOidNtdsObjectSid));
}

GSB_TEST(oid_rejects_invalid_and_non_minimal) {
    GSB_CHECK_THROWS(Oid::fromDotted("3.1.2"));
    GSB_CHECK_THROWS(Oid::fromDotted("1.40.1"));
    GSB_CHECK_THROWS(Oid::fromDotted("1.3."));
    Bytes nonMinimal = hexBytes("2b060105028001");
    GSB_CHECK_THROWS(Oid::fromContent(ByteView(nonMinimal)));
    // Last arc starts a base-128 group with continuation bit set but no bytes.
    Bytes truncated = hexBytes("2b06010582");
    GSB_CHECK_THROWS(Oid::fromContent(ByteView(truncated)));
}

GSB_TEST(sid_binary_domain_admin_known_vector) {
    Bytes binary = hexBytes("010500000000000515000000010000000200000003000000f4010000");
    std::optional<Sid> sid = parseSidBinary(ByteView(binary));
    GSB_CHECK(sid.has_value());
    GSB_CHECK_EQ(sid->canonical, std::string("S-1-5-21-1-2-3-500"));
    GSB_CHECK_EQ(sidBinaryToCanonical(ByteView(binary)),
                 std::string("S-1-5-21-1-2-3-500"));
}

GSB_TEST(sid_string_and_binary_roundtrip) {
    const std::string sddl = "S-1-5-21-1111111111-2222222222-3333333333-500";
    std::optional<Sid> sid = parseSidString(sddl);
    GSB_CHECK(sid.has_value());
    GSB_CHECK_EQ(sid->canonical, sddl);
    std::optional<Bytes> binary = sidStringToBinary(sddl);
    GSB_CHECK(binary.has_value());
    GSB_CHECK_EQ(binary->size(), 28U);
    GSB_CHECK_EQ((*binary)[0], 0x01U);
    GSB_CHECK_EQ((*binary)[1], 0x05U);
    GSB_CHECK_EQ(sidBinaryToCanonical(ByteView(*binary)), sddl);
}

GSB_TEST(sid_string_normalization_case_and_whitespace) {
    GSB_CHECK(sameSidString("  s-1-5-21-1-2-3-500 ", "S-1-5-21-1-2-3-500"));
    GSB_CHECK(!sameSidString("S-1-5-21-1-2-3-500", "S-1-5-21-1-2-3-1107"));
    GSB_CHECK_EQ(canonicalSidOrRaw("garbage"), std::string("garbage"));
    GSB_CHECK_EQ(canonicalSidOrRaw("S-1-5-21-1-2-3-500"),
                 std::string("S-1-5-21-1-2-3-500"));
}

GSB_TEST(sid_rejects_malformed) {
    GSB_CHECK(!parseSidBinary(ByteView(Bytes{})));
    Bytes badRevision = hexBytes("020500000000000515000000010000000200000003000000f4010000");
    GSB_CHECK(!parseSidBinary(ByteView(badRevision)));
    Bytes truncated = hexBytes("010500000000000515000000");
    GSB_CHECK(!parseSidBinary(ByteView(truncated)));
    Bytes countMismatch = hexBytes("010600000000000515000000010000000200000003000000f4010000");
    GSB_CHECK(!parseSidBinary(ByteView(countMismatch)));
    GSB_CHECK(!parseSidString("not-a-sid"));
    GSB_CHECK(!parseSidString("S-1-5-21-abc-500"));
    GSB_CHECK(!parseSidString("S-2-5-21-1-500"));
}
