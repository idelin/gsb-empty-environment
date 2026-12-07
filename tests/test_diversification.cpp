#include "calypso/diversification.hpp"

#include "test_framework.hpp"

using namespace calypso;

namespace {

Key16 masterKey() {
    const Bytes bytes = hexDecode("00112233445566778899aabbccddeeff");
    Key16 key{};
    std::copy(bytes.begin(), bytes.end(), key.begin());
    return key;
}

Bytes serial() { return hexDecode("0102030405060708"); }

Key16 keyFromHex(const std::string& value) {
    const Bytes bytes = hexDecode(value);
    Key16 key{};
    std::copy(bytes.begin(), bytes.end(), key.begin());
    return key;
}

}  // namespace

TEST(card_key_diversification_uses_eight_byte_serial) {
    CHECK_THROWS_CODE(diversifyCardKey(masterKey(), Bytes(7, 0x01)), ErrorCode::InvalidArgument);
    CHECK_THROWS_CODE(diversifyCardKey(masterKey(), Bytes(9, 0x01)), ErrorCode::InvalidArgument);

    const Key16 first = diversifyCardKey(masterKey(), serial());
    const Key16 second = diversifyCardKey(masterKey(), serial());
    CHECK_EQ(first.size(), 16U);
    CHECK(constantTimeEqual(first, second));

    const Bytes other_serial = hexDecode("0807060504030201");
    CHECK(!constantTimeEqual(first, diversifyCardKey(masterKey(), other_serial)));

    Key16 other_master = masterKey();
    other_master[0] ^= 0x01;
    CHECK(!constantTimeEqual(first, diversifyCardKey(other_master, serial())));
}

TEST(session_key_derivation_binds_challenges_kif_kvc) {
    const Key16 card_key = diversifyCardKey(masterKey(), serial());
    const Bytes card_challenge = hexDecode("1011121314151617");
    const Bytes sam_challenge = hexDecode("2021222324252627");

    const Key16 session_key =
        deriveSessionKey(card_key, card_challenge, sam_challenge, 0x01, 0x01);
    const Key16 repeat = deriveSessionKey(card_key, card_challenge, sam_challenge, 0x01, 0x01);
    CHECK(constantTimeEqual(session_key, repeat));

    CHECK(!constantTimeEqual(
        session_key, deriveSessionKey(card_key, hexDecode("1011121314151618"), sam_challenge, 1, 1)));
    CHECK(!constantTimeEqual(
        session_key, deriveSessionKey(card_key, card_challenge, hexDecode("2021222324252628"), 1, 1)));
    CHECK(!constantTimeEqual(session_key,
                             deriveSessionKey(card_key, card_challenge, sam_challenge, 0x02, 0x01)));
    CHECK(!constantTimeEqual(session_key,
                             deriveSessionKey(card_key, card_challenge, sam_challenge, 0x01, 0x02)));

    CHECK_THROWS_CODE(deriveSessionKey(card_key, Bytes(7), sam_challenge, 1, 1),
                      ErrorCode::InvalidArgument);
}

TEST(open_session_mac_binds_exact_command_and_response_prefix) {
    const Key16 card_key = keyFromHex("0123456789abcdef0123456789abcdef");
    const Bytes command = hexDecode("808a01010820212223242526271a");
    const Bytes prefix = hexDecode("10111213141516170101");

    const Key16 mac = computeOpenSessionMac(card_key, command, prefix);
    const Key16 verified = computeOpenSessionMac(card_key, command, prefix);
    CHECK(constantTimeEqual(mac, verified));

    Bytes tampered_command = command;
    tampered_command[6] ^= 0x01;
    CHECK(!constantTimeEqual(mac, computeOpenSessionMac(card_key, tampered_command, prefix)));

    Bytes tampered_prefix = prefix;
    tampered_prefix[9] = 0x02;
    CHECK(!constantTimeEqual(mac, computeOpenSessionMac(card_key, command, tampered_prefix)));
}
