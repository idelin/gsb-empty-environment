// SPDX-License-Identifier: MIT
#include "test_util.hpp"

#include <cstdint>
#include <vector>

#include "kmip_guard/ttlv.hpp"
#include "kmip_guard/kmip_tags.hpp"

using namespace kmip_guard;

namespace {

// Build a raw TTLV item from explicit header fields and raw value bytes
// (caller controls padding, so malformed wire cases can be synthesized).
std::vector<uint8_t> rawItem(uint32_t tag, uint8_t type, uint32_t length,
                            const std::vector<uint8_t>& valueWithPadding) {
    std::vector<uint8_t> out;
    out.push_back(static_cast<uint8_t>((tag >> 16) & 0xFF));
    out.push_back(static_cast<uint8_t>((tag >> 8) & 0xFF));
    out.push_back(static_cast<uint8_t>(tag & 0xFF));
    out.push_back(type);
    out.push_back(static_cast<uint8_t>((length >> 24) & 0xFF));
    out.push_back(static_cast<uint8_t>((length >> 16) & 0xFF));
    out.push_back(static_cast<uint8_t>((length >> 8) & 0xFF));
    out.push_back(static_cast<uint8_t>(length & 0xFF));
    out.insert(out.end(), valueWithPadding.begin(), valueWithPadding.end());
    return out;
}

std::vector<uint8_t> padded(const std::vector<uint8_t>& semantic,
                            uint8_t padByte = 0x00) {
    std::vector<uint8_t> out = semantic;
    const size_t pad = (8 - semantic.size() % 8) % 8;
    out.insert(out.end(), pad, padByte);
    return out;
}

void expectParseKind(const std::vector<uint8_t>& bytes, ParseErrorKind kind,
                     const TtlvParseOptions& options = TtlvParseOptions::kmipStrict()) {
    try {
        (void)decodeTtlv(bytes, options);
        KMIP_CHECK(false); // expected throw not raised
    } catch (const TtlvParseError& error) {
        if (error.kind != kind) {
            std::cerr << "  [kind mismatch] expected=" << parseErrorKindName(kind)
                      << " actual=" << parseErrorKindName(error.kind)
                      << " offset=" << error.offset << " what=" << error.what() << '\n';
        }
        KMIP_CHECK_EQ(static_cast<int>(error.kind), static_cast<int>(kind));
    }
}

} // namespace

KMIP_TEST(ttlv, all_ten_types_roundtrip) {
    std::vector<TtlvItem> items;
    items.push_back(makeStructure(0x420001, {makeEnumeration(0x4200E2, 2)}));
    items.push_back(makeInteger(0x420002, -123456789));
    items.push_back(makeLongInteger(0x420003, -9'000'000'000LL));
    items.push_back(makeBigInteger(0x420004, {0x01, 0x02, 0x03}));
    items.push_back(makeEnumeration(0x420005, 0x00000006u));
    items.push_back(makeBoolean(0x420006, true));
    items.push_back(makeText(0x420007, "KMIP-密钥"));
    items.push_back(makeByteString(0x420008, {0xDE, 0xAD, 0xBE, 0xEF}));
    items.push_back(makeDateTime(0x420009, 1'700'000'000LL));
    items.push_back(makeInterval(0x42000A, 3600u));

    const size_t expectedCount = items.size();
    const TtlvItem message = makeStructure(0x4200F0, std::move(items));
    const std::vector<uint8_t> wire = encodeTtlv(message);
    const TtlvItem root = decodeTtlv(wire);
    KMIP_CHECK(root.isStructure());
    KMIP_CHECK_EQ(root.children.size(), expectedCount);

    KMIP_CHECK_EQ(root.children[0].type, ItemType::Structure);
    KMIP_CHECK_EQ(root.children[0].findChild(0x4200E2)->asUint32(), 2u);
    KMIP_CHECK_EQ(root.children[1].asInt32(), -123456789);
    KMIP_CHECK_EQ(root.children[2].asInt64(), -9'000'000'000LL);
    KMIP_CHECK(root.children[3].type == ItemType::BigInteger);
    KMIP_CHECK(root.children[3].value == std::vector<uint8_t>{0x01, 0x02, 0x03});
    KMIP_CHECK_EQ(root.children[4].asUint32(), 6u);
    KMIP_CHECK(root.children[5].asBool() == true);
    KMIP_CHECK_EQ(root.children[6].asText(), std::string("KMIP-密钥"));
    KMIP_CHECK(root.children[7].asBytes() == std::vector<uint8_t>{0xDE, 0xAD, 0xBE, 0xEF});
    KMIP_CHECK_EQ(root.children[8].asDateTimeSeconds(), 1'700'000'000LL);
    KMIP_CHECK_EQ(root.children[9].asIntervalSeconds(), 3600u);
}

KMIP_TEST(ttlv, exact_header_and_zero_padding_bytes) {
    // Boolean tag 0x4200E2, type 0x06, unpadded Length=1, value 0x01,
    // followed by 7 zero padding bytes -> exactly 16 wire bytes.
    const TtlvItem boolean = makeBoolean(kmip_tag::kState, true); // kState == 0x4200E2
    const std::vector<uint8_t> wire = encodeTtlv(boolean);
    const std::vector<uint8_t> expected = {
        0x42, 0x00, 0xE2, 0x06, 0x00, 0x00, 0x00, 0x01,
        0x01, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00};
    KMIP_CHECK(wire == expected);
    KMIP_CHECK_EQ(wire.size(), 16u);

    // Text "abc" (Length=3) + 5 zero pad bytes; header Length stays unpadded 3.
    const std::vector<uint8_t> textWire = encodeTtlv(makeText(0x4200E0, "abc"));
    KMIP_CHECK_EQ(textWire.size(), 8u + 3u + 5u);
    KMIP_CHECK_EQ(textWire[4], 0x00);
    KMIP_CHECK_EQ(textWire[5], 0x00);
    KMIP_CHECK_EQ(textWire[6], 0x00);
    KMIP_CHECK_EQ(textWire[7], 0x03); // Length low byte = 3 (unpadded)
    for (size_t i = 11; i < textWire.size(); ++i) KMIP_CHECK_EQ(textWire[i], 0x00);

    // Integer Length=4 + 4 pad; total 16.
    const std::vector<uint8_t> intWire = encodeTtlv(makeInteger(0x420002, 0x01020304));
    KMIP_CHECK_EQ(intWire.size(), 16u);
    KMIP_CHECK(intWire[8] == 0x01 && intWire[9] == 0x02 &&
               intWire[10] == 0x03 && intWire[11] == 0x04);
    for (size_t i = 12; i < 16; ++i) KMIP_CHECK_EQ(intWire[i], 0x00);
}

KMIP_TEST(ttlv, rejects_illegal_scalar_lengths) {
    // Integer must be Length=4.
    expectParseKind(rawItem(0x420002, 0x02, 8, padded({1, 2, 3, 4, 5, 6, 7, 8})),
                    ParseErrorKind::IllegalScalarLength);
    // Enumeration must be Length=4.
    expectParseKind(rawItem(0x4200E2, 0x05, 2, padded({0x00, 0x02})),
                    ParseErrorKind::IllegalScalarLength);
    // Boolean must be Length=1.
    expectParseKind(rawItem(0x4200E2, 0x06, 2, padded({0x01, 0x00})),
                    ParseErrorKind::IllegalScalarLength);
    // DateTime must be Length=8.
    expectParseKind(rawItem(0x4200E5, 0x09, 4, padded({0, 0, 0, 1})),
                    ParseErrorKind::IllegalScalarLength);
    // Interval must be Length=4.
    expectParseKind(rawItem(0x4200E7, 0x0A, 8, padded(std::vector<uint8_t>(8, 0x00))),
                    ParseErrorKind::IllegalScalarLength);
    // LongInteger must be Length=8.
    expectParseKind(rawItem(0x420003, 0x03, 4, padded({0, 0, 0, 1})),
                    ParseErrorKind::IllegalScalarLength);
}

KMIP_TEST(ttlv, rejects_nonzero_padding) {
    // Text Length=1, semantic 'A', single padding byte 0x01 (must be zero).
    expectParseKind(rawItem(0x4200E0, 0x07, 1,
                            {0x41, 0x01, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00}),
                    ParseErrorKind::NonZeroPadding);
    // Integer Length=4 with one corrupt padding byte.
    std::vector<uint8_t> badPad = {0x00, 0x00, 0x00, 0x01, 0x00, 0x00, 0x00, 0xFF};
    expectParseKind(rawItem(0x420002, 0x02, 4, badPad),
                    ParseErrorKind::NonZeroPadding);
}

KMIP_TEST(ttlv, rejects_deep_nesting) {
    TtlvItem deep = makeEnumeration(0x4200E2, 1);
    for (int depth = 0; depth < 100; ++depth) {
        deep = makeStructure(0x420001, {deep});
    }
    const std::vector<uint8_t> wire = encodeTtlv(deep);
    expectParseKind(wire, ParseErrorKind::NestingTooDeep);

    // Explicit small limit: a chain of 5 structures exceeds maxDepth=3.
    TtlvItem chain = makeBoolean(0x420006, true);
    for (int i = 0; i < 5; ++i) chain = makeStructure(0x420001, {chain});
    TtlvParseOptions options = TtlvParseOptions::kmipStrict();
    options.maxDepth = 3;
    expectParseKind(encodeTtlv(chain), ParseErrorKind::NestingTooDeep, options);

    // A normal shallow message (depth well under default) parses.
    TtlvItem shallow = makeStructure(0x420001, {
        makeStructure(0x420002, {
            makeEnumeration(0x4200E2, 2),
            makeText(0x4200E0, "ok")})});
    KMIP_CHECK(decodeTtlv(encodeTtlv(shallow)).isStructure());
}

KMIP_TEST(ttlv, rejects_duplicate_singleton_tags_but_allows_collections) {
    // Two sibling State enumerations -> duplicate single-value tag.
    const TtlvItem dup = makeStructure(0x4200EC, {
        makeEnumeration(kmip_tag::kState, 1),
        makeEnumeration(kmip_tag::kState, 2)});
    expectParseKind(encodeTtlv(dup), ParseErrorKind::DuplicateSingletonTag);

    // Duplicate tags inside nested structures are caught too.
    const TtlvItem nestedDup = makeStructure(0x420001, {
        makeStructure(0x420079, {
            makeInteger(kmip_tag::kCryptographicLength, 256),
            makeInteger(kmip_tag::kCryptographicLength, 128)})});
    expectParseKind(encodeTtlv(nestedDup), ParseErrorKind::DuplicateSingletonTag);

    // Repeatable collection tags (BatchItem / Link) may repeat.
    const TtlvItem collections = makeStructure(kmip_tag::kRequestMessage, {
        makeStructure(kmip_tag::kBatchItem, {makeEnumeration(kmip_tag::kOperation, 17)}),
        makeStructure(kmip_tag::kBatchItem, {makeEnumeration(kmip_tag::kOperation, 18)}),
        makeStructure(kmip_tag::kLink, {makeEnumeration(kmip_tag::kLinkType, 1)}),
        makeStructure(kmip_tag::kLink, {makeEnumeration(kmip_tag::kLinkType, 2)})});
    const TtlvItem decoded = decodeTtlv(encodeTtlv(collections));
    KMIP_CHECK_EQ(decoded.findChildren(kmip_tag::kBatchItem).size(), 2u);
    KMIP_CHECK_EQ(decoded.findChildren(kmip_tag::kLink).size(), 2u);

    // Duplicate detection can be disabled for permissive generic parsing.
    TtlvParseOptions permissive = TtlvParseOptions::kmipStrict();
    permissive.enforceDuplicateSingleton = false;
    KMIP_CHECK(decodeTtlv(encodeTtlv(dup), permissive).isStructure());
}

KMIP_TEST(ttlv, rejects_trailing_bytes_truncation_and_bad_type) {
    const std::vector<uint8_t> valid = encodeTtlv(makeEnumeration(0x4200E2, 2));
    std::vector<uint8_t> trailing = valid;
    trailing.push_back(0x00);
    expectParseKind(trailing, ParseErrorKind::TrailingBytes);
    trailing.push_back(0x42); // still trailing at the same first extra offset
    expectParseKind(trailing, ParseErrorKind::TrailingBytes);

    expectParseKind({0x42, 0x00}, ParseErrorKind::TruncatedHeader);
    expectParseKind(std::vector<uint8_t>{0x42, 0x00, 0xE2, 0x05, 0x00, 0x00, 0x00},
                    ParseErrorKind::TruncatedHeader);

    // Header declares Length=0x00000100 but only a few value bytes exist.
    expectParseKind(rawItem(0x4200E2, 0x05, 256, {0x00, 0x00, 0x00, 0x02}),
                    ParseErrorKind::TruncatedValue);

    // Malicious huge length must be rejected (length cap or bounds check),
    // never by attempting a giant allocation.
    try {
        (void)decodeTtlv(rawItem(0x4200E2, 0x08, 0xFFFFFFFFu, {0x01}));
        KMIP_CHECK(false);
    } catch (const TtlvParseError& error) {
        KMIP_CHECK(error.kind == ParseErrorKind::LengthLimitExceeded ||
                   error.kind == ParseErrorKind::TruncatedValue);
    }

    // Unknown / reserved type codes.
    expectParseKind(rawItem(0x4200E2, 0x0B, 0, {}), ParseErrorKind::InvalidItemType);
    expectParseKind(rawItem(0x4200E2, 0x00, 0, {}), ParseErrorKind::InvalidItemType);
}

KMIP_TEST(ttlv, rejects_bad_boolean_and_invalid_utf8) {
    expectParseKind(rawItem(0x420006, 0x06, 1,
                            {0x02, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00}),
                    ParseErrorKind::InvalidScalarValue);
    // 0xFF is never valid UTF-8.
    expectParseKind(rawItem(0x420007, 0x07, 1,
                            {0xFF, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00}),
                    ParseErrorKind::InvalidTextEncoding);
    // Over-long encoding of 'A' (0xC1 0x81).
    expectParseKind(rawItem(0x420007, 0x07, 2, {0xC1, 0x81, 0, 0, 0, 0, 0, 0}),
                    ParseErrorKind::InvalidTextEncoding);
}

KMIP_TEST(ttlv, preserves_unknown_tags_and_hex_helpers) {
    // KMIP 2.1 extended tag 0x420140 (outside the core 0x4200xx profile block)
    // must round-trip untouched because the codec is tag agnostic.
    const TtlvItem unknown = makeInteger(0x420140, 42);
    const TtlvItem decoded = decodeTtlv(encodeTtlv(unknown));
    KMIP_CHECK_EQ(decoded.tag, 0x420140u);
    KMIP_CHECK_EQ(decoded.asInt32(), 42);

    const std::string hex = toHex(std::vector<uint8_t>{0x42, 0x00, 0x01, 0xFF});
    KMIP_CHECK_EQ(hex, std::string("420001FF"));
    const std::vector<uint8_t> back = fromHex("42 00:01\nff");
    KMIP_CHECK(back == std::vector<uint8_t>{0x42, 0x00, 0x01, 0xFF});
    KMIP_CHECK_THROWS(fromHex("abc"), std::invalid_argument);
}

KMIP_TEST(ttlv, tree_navigation_and_accessors_throw) {
    const TtlvItem root = makeStructure(0x420001, {
        makeText(0x4200E0, "key-1"),
        makeStructure(0x4200EC, {makeEnumeration(0x4200ED, 2)})});
    KMIP_CHECK(root.hasChild(0x4200E0));
    KMIP_CHECK_EQ(root.findChild(0x4200E0)->asText(), std::string("key-1"));
    KMIP_CHECK(root.findChild(0x999999) == nullptr);
    KMIP_CHECK_EQ(root.findChildren(0x4200E0).size(), 1u);

    const TtlvItem& text = *root.findChild(0x4200E0);
    KMIP_CHECK_THROWS(text.asInt32(), TtlvAccessError);
    KMIP_CHECK_THROWS(text.asBool(), TtlvAccessError);
    KMIP_CHECK_THROWS(text.asDateTimeSeconds(), TtlvAccessError);
}
