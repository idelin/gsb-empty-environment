#include "pana_test.hpp"

#include "pana/message.hpp"

using namespace pana;

namespace {

Bytes rawHeader(std::uint16_t reserved, std::uint16_t length, std::uint16_t flags,
               std::uint16_t type, std::uint32_t sid, std::uint32_t seq) {
    Bytes wire;
    writeBe16(wire, reserved);
    writeBe16(wire, length);
    writeBe16(wire, flags);
    writeBe16(wire, type);
    writeBe32(wire, sid);
    writeBe32(wire, seq);
    return wire;
}

PanaMessage samplePar() {
    PanaMessage message;
    message.type = MessageType::PanaAuthRequest;
    message.flags = FLAG_R | FLAG_S;
    message.sessionId = 0x11223344u;
    message.sequence = 0x01020304u;
    message.avps.push_back(Avp::u32Value(AVP_CODE_KEY_ID, 7));
    message.avps.push_back(Avp::octetValue(AVP_CODE_NONCE, Bytes(32, 0x5a)));
    return message;
}

}  // namespace

PANA_TEST(header_fixed_layout_offsets) {
    const PanaMessage message = samplePar();
    const Bytes wire = message.encode();
    PANA_CHECK_EQ(wire.size(), 16u + 12u + 40u);  // Key-Id AVP + Nonce AVP
    PANA_CHECK_EQ(readBe16(wire.data() + 0), 0u);             // Reserved
    PANA_CHECK_EQ(readBe16(wire.data() + 2), static_cast<std::uint16_t>(wire.size()));
    PANA_CHECK_EQ(wire[4], static_cast<Byte>(0xC0));          // R + S
    PANA_CHECK_EQ(wire[5], 0x00);
    PANA_CHECK_EQ(readBe16(wire.data() + 6), 2u);             // PAR
    PANA_CHECK_EQ(readBe32(wire.data() + 8), 0x11223344u);
    PANA_CHECK_EQ(readBe32(wire.data() + 12), 0x01020304u);
}

PANA_TEST(flag_masks_map_to_wire_bits) {
    struct Case {
        std::uint16_t mask;
        Byte highByte;
        Byte lowByte;
    };
    const Case cases[] = {
        {FLAG_R, 0x80, 0x00},
        {FLAG_S, 0x40, 0x00},
        {FLAG_C, 0x20, 0x00},
        {FLAG_A, 0x10, 0x00},
        {FLAG_P, 0x08, 0x00},
        {FLAG_I, 0x04, 0x00},
    };
    for (const auto& c : cases) {
        PanaMessage m;
        m.type = MessageType::PanaNotificationRequest;
        m.flags = FLAG_R | c.mask;
        const Bytes wire = m.encode();
        PANA_CHECK_EQ(wire[4], static_cast<Byte>(0x80 | c.highByte));
        PANA_CHECK_EQ(wire[5], c.lowByte);
        const FlagView view = FlagView::fromRaw(c.mask);
        PANA_CHECK(view.raw() == c.mask);
    }
}

PANA_TEST(encode_decode_roundtrip_all_message_types) {
    struct Spec {
        MessageType type;
        std::uint16_t flags;
    };
    const Spec specs[] = {
        {MessageType::PanaClientInitiation, FLAG_R},
        {MessageType::PanaAuthRequest, FLAG_R | FLAG_S},
        {MessageType::PanaAuthAnswer, FLAG_S},
        {MessageType::PanaAuthRequest, FLAG_R | FLAG_C},
        {MessageType::PanaAuthAnswer, FLAG_C},
        {MessageType::PanaTerminationRequest, FLAG_R},
        {MessageType::PanaTerminationAnswer, 0},
        {MessageType::PanaNotificationRequest, FLAG_R | FLAG_P},
        {MessageType::PanaNotificationAnswer, FLAG_P},
        {MessageType::PanaNotificationRequest, FLAG_R | FLAG_A},
        {MessageType::PanaNotificationAnswer, FLAG_A},
        {MessageType::PanaAuthRequest, FLAG_R | FLAG_I},
    };
    for (const auto& spec : specs) {
        PanaMessage message;
        message.type = spec.type;
        message.flags = spec.flags;
        message.sessionId = 42;
        message.sequence = 99;
        message.avps.push_back(Avp::u32Value(AVP_CODE_RESULT_CODE, 0));
        const Bytes wire = message.encode();
        const PanaMessage decoded = decodeMessage(wire);
        PANA_CHECK(decoded.type == spec.type);
        PANA_CHECK_EQ(decoded.flags, spec.flags);
        PANA_CHECK_EQ(decoded.sessionId, 42u);
        PANA_CHECK_EQ(decoded.sequence, 99u);
        PANA_CHECK_EQ(decoded.avps.size(), 1u);
        PANA_CHECK_EQ(decoded.findAvp(AVP_CODE_RESULT_CODE)->asU32(), 0u);
    }
}

PANA_TEST(reject_datagram_shorter_than_header) {
    PANA_CHECK_THROWS_ERROR(decodeMessage(Bytes{}), PanaError::Truncated);
    PANA_CHECK_THROWS_ERROR(decodeMessage(Bytes(15, 0x00)), PanaError::Truncated);
}

PANA_TEST(reject_nonzero_header_reserved) {
    Bytes wire = rawHeader(0x0001, 16, FLAG_R, 1, 0, 1);
    PANA_CHECK_THROWS_ERROR(decodeMessage(wire), PanaError::BadReserved);
    wire = rawHeader(0x0100, 16, FLAG_R, 1, 0, 1);
    PANA_CHECK_THROWS_ERROR(decodeMessage(wire), PanaError::BadReserved);
    wire = rawHeader(0xFFFF, 16, FLAG_R, 1, 0, 1);
    PANA_CHECK_THROWS_ERROR(decodeMessage(wire), PanaError::BadReserved);
}

PANA_TEST(reject_invalid_message_length) {
    Bytes tooSmall = rawHeader(0, 15, FLAG_R, 1, 0, 1);
    PANA_CHECK_THROWS_ERROR(decodeMessage(tooSmall), PanaError::BadLength);

    Bytes beyondBuffer = rawHeader(0, 100, FLAG_R, 1, 0, 1);
    PANA_CHECK_THROWS_ERROR(decodeMessage(beyondBuffer), PanaError::BadLength);

    PanaMessage message = samplePar();
    Bytes wire = message.encode();
    wire.push_back(0x00);  // trailing byte while Length stays unchanged
    PANA_CHECK_THROWS_ERROR(decodeMessage(wire), PanaError::BadLength);
}

PANA_TEST(reject_unknown_message_type) {
    Bytes wire = rawHeader(0, 16, FLAG_R, 99, 1, 1);
    PANA_CHECK_THROWS_ERROR(decodeMessage(wire), PanaError::BadMessageType);
}

PANA_TEST(reject_reserved_flag_bits) {
    // Bit 15 (0x0001) and bit 6 (0x0200, future E bit) are reserved.
    PANA_CHECK_THROWS(PanaMessage::validateFlags(MessageType::PanaClientInitiation,
                                                  FLAG_R | 0x0001u),
                       PanaException);
    PANA_CHECK_THROWS(PanaMessage::validateFlags(MessageType::PanaClientInitiation,
                                                  FLAG_R | 0x0200u),
                       PanaException);
}

PANA_TEST(reject_illegal_flag_combinations) {
    // S and C together is the headline illegal combination.
    PANA_CHECK_THROWS_ERROR(
        PanaMessage::validateFlags(MessageType::PanaAuthRequest,
                                   FLAG_R | FLAG_S | FLAG_C),
        PanaError::BadFlags);

    const struct Illegal {
        MessageType type;
        std::uint16_t flags;
    } cases[] = {
        {MessageType::PanaClientInitiation, FLAG_R | FLAG_S},
        {MessageType::PanaClientInitiation, FLAG_R | FLAG_C},
        {MessageType::PanaClientInitiation, FLAG_R | FLAG_A},
        {MessageType::PanaClientInitiation, FLAG_R | FLAG_P},
        {MessageType::PanaClientInitiation, FLAG_R | FLAG_I},
        {MessageType::PanaAuthRequest, FLAG_S | FLAG_C},  // R missing too
        {MessageType::PanaAuthAnswer, FLAG_R | FLAG_S},   // answer must clear R
        {MessageType::PanaAuthRequest, FLAG_R | FLAG_A},
        {MessageType::PanaAuthRequest, FLAG_R | FLAG_P},
        {MessageType::PanaTerminationRequest, FLAG_R | FLAG_C},
        {MessageType::PanaTerminationAnswer, FLAG_C},
        {MessageType::PanaTerminationRequest, FLAG_R | FLAG_S},
        {MessageType::PanaNotificationRequest, FLAG_R | FLAG_A | FLAG_P},
        {MessageType::PanaNotificationAnswer, FLAG_R | FLAG_P},
        {MessageType::PanaNotificationRequest, FLAG_R | FLAG_I},
    };
    for (const auto& c : cases) {
        PANA_CHECK_THROWS_ERROR(PanaMessage::validateFlags(c.type, c.flags),
                                 PanaError::BadFlags);
    }
}

PANA_TEST(accept_legal_flag_matrix) {
    const struct Legal {
        MessageType type;
        std::uint16_t flags;
    } cases[] = {
        {MessageType::PanaClientInitiation, FLAG_R},
        {MessageType::PanaAuthRequest, FLAG_R | FLAG_S},
        {MessageType::PanaAuthAnswer, FLAG_S},
        {MessageType::PanaAuthRequest, FLAG_R | FLAG_C},
        {MessageType::PanaAuthAnswer, FLAG_C},
        {MessageType::PanaAuthRequest, FLAG_R | FLAG_I},
        {MessageType::PanaTerminationRequest, FLAG_R},
        {MessageType::PanaTerminationAnswer, 0},
        {MessageType::PanaNotificationRequest, FLAG_R | FLAG_P},
        {MessageType::PanaNotificationAnswer, FLAG_P},
        {MessageType::PanaNotificationRequest, FLAG_R | FLAG_A},
        {MessageType::PanaNotificationAnswer, FLAG_A},
        {MessageType::PanaNotificationRequest, FLAG_R},
        {MessageType::PanaNotificationAnswer, 0},
    };
    for (const auto& c : cases) {
        PanaMessage::validateFlags(c.type, c.flags);  // must not throw
    }
}

PANA_TEST(duplicate_standard_avp_rejected) {
    PanaMessage message = samplePar();
    message.avps.push_back(Avp::u32Value(AVP_CODE_KEY_ID, 8));  // duplicate code 4
    const Bytes wire = message.encode();
    PANA_CHECK_THROWS_ERROR(decodeMessage(wire), PanaError::DuplicateAvp);
}
