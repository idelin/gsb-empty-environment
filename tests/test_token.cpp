#include <array>
#include <cstdint>
#include <string>
#include <vector>

#include "opal_test.hpp"
#include "tcg_opal/tcg_opal.hpp"

using namespace tcg::opal;

OPAL_TEST(token_hand_computed_vectors) {
    OPAL_CHECK((Token::tinyUint(0).wire() == std::vector<Byte>{0x00}));
    OPAL_CHECK((Token::tinyUint(1).wire() == std::vector<Byte>{0x01}));
    OPAL_CHECK((Token::tinyUint(63).wire() == std::vector<Byte>{0x3F}));
    OPAL_CHECK((Token::tinySInt(-1).wire() == std::vector<Byte>{0x7F}));
    OPAL_CHECK((Token::tinySInt(31).wire() == std::vector<Byte>{0x5F}));
    OPAL_CHECK((Token::tinySInt(-32).wire() == std::vector<Byte>{0x60}));

    OPAL_CHECK((Token::integer(std::uint64_t{1}).wire() == std::vector<Byte>{0x01}));
    OPAL_CHECK((Token::integer(std::uint64_t{64}).wire() ==
                std::vector<Byte>{0x81, 0x40}));
    OPAL_CHECK((Token::integer(std::uint64_t{255}).wire() ==
                std::vector<Byte>{0x81, 0xFF}));
    OPAL_CHECK((Token::integer(std::uint64_t{256}).wire() ==
                std::vector<Byte>{0x82, 0x01, 0x00}));
    const std::vector<Byte> wide = Token::integer(std::uint64_t{0x123456789ABCDEF0ULL}).wire();
    OPAL_CHECK_EQ(wide.size(), 9u);
    OPAL_CHECK_EQ(wide[0], 0x88);
    OPAL_CHECK_EQ(wide[1], 0x12);
    OPAL_CHECK_EQ(wide[8], 0xF0);

    OPAL_CHECK((Token::bytes(std::vector<Byte>{1, 2, 3}).wire() ==
                std::vector<Byte>{0xA3, 0x01, 0x02, 0x03}));
    const std::array<Byte, 8> uid = uid::kAuthority;
    const Token uidToken = Token::uid(uid);
    OPAL_CHECK_EQ(uidToken.wire().size(), 9u);
    OPAL_CHECK_EQ(uidToken.wire()[0], 0xA8);
    OPAL_CHECK(uidToken.asUid().ok());
    OPAL_CHECK((uidToken.asUid().value() == uid));

    const std::vector<Byte> mediumPayload(200, 0xAB);
    const Token medium = Token::bytes(mediumPayload);
    OPAL_CHECK_EQ(medium.width(), TokenWidth::Medium);
    OPAL_CHECK_EQ(medium.wire()[0], 0xD0);
    OPAL_CHECK_EQ(medium.wire()[1], 0xC8);
    OPAL_CHECK_EQ(medium.wire().size(), 202u);
    OPAL_CHECK(medium.asBytes().ok());
    OPAL_CHECK_EQ(medium.asBytes()->size(), 200u);
    OPAL_CHECK_EQ((*medium.asBytes())[199], 0xAB);

    const std::vector<Byte> longPayload(2048, 0xCD);
    const Token longToken = Token::bytes(longPayload);
    OPAL_CHECK_EQ(longToken.width(), TokenWidth::Long);
    OPAL_CHECK_EQ(longToken.wire()[0], 0xE2);
    OPAL_CHECK_EQ(longToken.wire()[1], 0x00);
    OPAL_CHECK_EQ(longToken.wire()[2], 0x08);
    OPAL_CHECK_EQ(longToken.wire()[3], 0x00);
    OPAL_CHECK_EQ(longToken.wire().size(), 2052u);
    OPAL_CHECK_EQ(longToken.asBytes()->size(), 2048u);

    OPAL_CHECK((Token::empty().wire() == std::vector<Byte>{0xFF}));
    std::size_t consumed = 0;
    auto emptyParsed = parseToken(ByteView(Token::empty().wire()), consumed);
    OPAL_CHECK(emptyParsed.ok());
    OPAL_CHECK_EQ(consumed, 1u);
    OPAL_CHECK_EQ(emptyParsed->kind(), TokenKind::Empty);
}

OPAL_TEST(token_signed_decoding) {
    OPAL_CHECK_EQ(Token::tinySInt(-1).asSInt().value(), -1);
    OPAL_CHECK_EQ(Token::tinySInt(-32).asSInt().value(), -32);
    OPAL_CHECK_EQ(Token::tinySInt(31).asSInt().value(), 31);
    OPAL_CHECK_EQ(Token::integer(std::int64_t{-33}).asSInt().value(), -33);
    OPAL_CHECK_EQ(Token::integer(std::int64_t{-129}).asSInt().value(), -129);
    OPAL_CHECK_EQ(Token::integer(std::int64_t{100000}).asSInt().value(), 100000);
    OPAL_CHECK_EQ(Token::integer(std::uint64_t{42}).asUint().value(), 42);

    const Token text = Token::text("Locking");
    OPAL_CHECK_EQ(text.kind(), TokenKind::Bytes);
    OPAL_CHECK(text.asBytes().ok());
    const auto textBytes = text.asBytes().value();
    OPAL_CHECK(std::string(reinterpret_cast<const char*>(textBytes.data()),
                           textBytes.size()) == "Locking");
}

OPAL_TEST(token_stream_round_trip) {
    std::vector<Token> original = {
        Token::tinyUint(0),
        Token::integer(std::uint64_t{7}),
        Token::integer(std::uint64_t{1000000}),
        Token::text("opal"),
        Token::uid(uid::kLockingGlobalRange),
        Token::tinySInt(-5),
        Token::empty(),
    };
    const std::vector<Byte> encoded = encodeTokenStream(original);
    auto parsed = parseTokenStream(ByteView(encoded));
    OPAL_CHECK(parsed.ok());
    OPAL_CHECK_EQ(parsed->size(), original.size());
    for (std::size_t i = 0; i < original.size(); ++i) {
        OPAL_CHECK((*parsed)[i].wire() == original[i].wire());
    }
}

OPAL_TEST(token_parser_rejects_forged_streams) {
    OPAL_CHECK_EQ(parseTokenStream(ByteView{}).code(), OpalError::TokenStreamEmpty);

    const std::vector<Byte> truncatedShort = {0x85, 0x01};
    OPAL_CHECK_EQ(parseTokenStream(ByteView(truncatedShort)).code(),
                  OpalError::TokenDataOutOfBounds);

    const std::vector<Byte> badTag = {0xEE};
    OPAL_CHECK_EQ(parseTokenStream(ByteView(badTag)).code(), OpalError::InvalidTokenTag);

    const std::vector<Byte> truncatedLongHeader = {0xE2, 0x00, 0x08};
    OPAL_CHECK_EQ(parseTokenStream(ByteView(truncatedLongHeader)).code(),
                  OpalError::TokenHeaderOutOfBounds);

    const std::vector<Byte> longOverflow = {0xE2, 0xFF, 0xFF, 0xFF};
    OPAL_CHECK_EQ(parseTokenStream(ByteView(longOverflow)).code(),
                  OpalError::TokenDataOutOfBounds);

    const std::vector<Byte> reservedSelector = {0xE3, 0x00, 0x00, 0x00};
    OPAL_CHECK_EQ(parseTokenStream(ByteView(reservedSelector)).code(),
                  OpalError::InvalidTokenTag);

    const std::vector<Byte> trailingGarbage = {0x01, 0xEE};
    OPAL_CHECK_EQ(parseTokenStream(ByteView(trailingGarbage)).code(),
                  OpalError::InvalidTokenTag);

    OPAL_CHECK_EQ(Token::text("x").asUint().code(), OpalError::TokenTypeMismatch);
    OPAL_CHECK_EQ(Token::integer(std::uint64_t{1}).asSInt().code(),
                  OpalError::TokenTypeMismatch);
    OPAL_CHECK_EQ(Token::integer(std::uint64_t{1}).asBytes().code(),
                  OpalError::TokenTypeMismatch);
    OPAL_CHECK_EQ(Token::bytes(std::vector<Byte>{1, 2, 3}).asUid().code(),
                  OpalError::TokenTypeMismatch);
}
