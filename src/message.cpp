#include "pana/message.hpp"

#include <cstdio>
#include <set>
#include <string>

namespace pana {

const char* messageTypeName(MessageType type) {
    switch (type) {
        case MessageType::PanaClientInitiation: return "PCI";
        case MessageType::PanaAuthRequest: return "PAR";
        case MessageType::PanaAuthAnswer: return "PAN";
        case MessageType::PanaTerminationRequest: return "PTR";
        case MessageType::PanaTerminationAnswer: return "PTN";
        case MessageType::PanaNotificationRequest: return "PNR";
        case MessageType::PanaNotificationAnswer: return "PNA";
    }
    return "UNKNOWN";
}

bool isRequestType(MessageType type) {
    return type == MessageType::PanaClientInitiation ||
           type == MessageType::PanaAuthRequest ||
           type == MessageType::PanaTerminationRequest ||
           type == MessageType::PanaNotificationRequest;
}

bool isAnswerType(MessageType type) {
    return type == MessageType::PanaAuthAnswer ||
           type == MessageType::PanaTerminationAnswer ||
           type == MessageType::PanaNotificationAnswer;
}

MessageType answerTypeFor(MessageType requestType) {
    switch (requestType) {
        case MessageType::PanaAuthRequest: return MessageType::PanaAuthAnswer;
        case MessageType::PanaTerminationRequest: return MessageType::PanaTerminationAnswer;
        case MessageType::PanaNotificationRequest: return MessageType::PanaNotificationAnswer;
        default: return requestType;
    }
}

std::uint16_t FlagView::raw() const {
    std::uint16_t bits = 0;
    if (request) bits |= FLAG_R;
    if (start) bits |= FLAG_S;
    if (complete) bits |= FLAG_C;
    if (reauth) bits |= FLAG_A;
    if (ping) bits |= FLAG_P;
    if (ipReconfig) bits |= FLAG_I;
    return bits;
}

FlagView FlagView::fromRaw(std::uint16_t flags) {
    FlagView view;
    view.request = (flags & FLAG_R) != 0;
    view.start = (flags & FLAG_S) != 0;
    view.complete = (flags & FLAG_C) != 0;
    view.reauth = (flags & FLAG_A) != 0;
    view.ping = (flags & FLAG_P) != 0;
    view.ipReconfig = (flags & FLAG_I) != 0;
    return view;
}

void PanaMessage::validateFlags(MessageType type, std::uint16_t flags) {
    if ((flags & FLAG_RESERVED_MASK) != 0) {
        char flagHex[5];
        std::snprintf(flagHex, sizeof(flagHex), "%04x",
                      static_cast<unsigned>(flags));
        fail(PanaError::BadFlags,
             std::string("flags 0x") + flagHex + " set reserved flag bits");
    }

    const FlagView f = FlagView::fromRaw(flags);

    // R must agree with the message direction.
    if (isRequestType(type) && !f.request) {
        fail(PanaError::BadFlags,
             std::string(messageTypeName(type)) + " is a request and must set R");
    }
    if (isAnswerType(type) && f.request) {
        fail(PanaError::BadFlags,
             std::string(messageTypeName(type)) + " is an answer and must clear R");
    }

    // S and C are mutually exclusive and only legal on PAR/PAN.
    if (f.start || f.complete) {
        if (type != MessageType::PanaAuthRequest && type != MessageType::PanaAuthAnswer) {
            fail(PanaError::BadFlags,
                 "S/C bits are only legal on PAR/PAN, got " +
                     std::string(messageTypeName(type)));
        }
        if (f.start && f.complete) {
            fail(PanaError::BadFlags, "S (Start) and C (Complete) must not be set together");
        }
    }

    // A (re-authentication) and P (ping) only on PNR/PNA.
    if ((f.reauth || f.ping) &&
        type != MessageType::PanaNotificationRequest &&
        type != MessageType::PanaNotificationAnswer) {
        fail(PanaError::BadFlags,
             "A/P bits are only legal on PNR/PNA, got " +
                 std::string(messageTypeName(type)));
    }
    if (f.reauth && f.ping) {
        fail(PanaError::BadFlags, "A (re-authentication) and P (ping) must not be set together");
    }

    // I (IP reconfiguration) is only set by the PAA on PAR.
    if (f.ipReconfig && type != MessageType::PanaAuthRequest) {
        fail(PanaError::BadFlags,
             "I (IP reconfiguration) bit is only legal on PAR, got " +
                 std::string(messageTypeName(type)));
    }
}

Bytes PanaMessage::encode() const {
    std::size_t payloadLength = 0;
    for (const Avp& avp : avps) {
        payloadLength += avp.wireSize();
    }
    const std::size_t totalLength = PANA_HEADER_SIZE + payloadLength;
    if (totalLength > PANA_MAX_MESSAGE_LENGTH) {
        fail(PanaError::EncodingFailure, "encoded PANA message exceeds 65535 octets");
    }

    Bytes out;
    out.reserve(totalLength);
    writeBe16(out, 0x0000);  // Reserved (must be zero)
    writeBe16(out, static_cast<std::uint16_t>(totalLength));
    writeBe16(out, flags);
    writeBe16(out, static_cast<std::uint16_t>(static_cast<std::uint32_t>(type)));
    writeBe32(out, sessionId);
    writeBe32(out, sequence);
    for (const Avp& avp : avps) {
        Bytes encodedAvp = avp.encode();
        out.insert(out.end(), encodedAvp.begin(), encodedAvp.end());
    }
    if (out.size() != totalLength) {
        fail(PanaError::EncodingFailure, "internal length mismatch while encoding");
    }
    return out;
}

PanaMessage decodeMessage(const Byte* data, std::size_t size) {
    if (size < PANA_HEADER_SIZE) {
        fail(PanaError::Truncated,
             "datagram of " + std::to_string(size) + " octets shorter than 16-byte header");
    }

    const std::uint16_t reserved = readBe16(data + 0);
    const std::uint16_t messageLength = readBe16(data + 2);
    const std::uint16_t flags = readBe16(data + 4);
    const std::uint16_t typeValue = readBe16(data + 6);
    const std::uint32_t sessionId = readBe32(data + 8);
    const std::uint32_t sequence = readBe32(data + 12);

    if (reserved != 0) {
        fail(PanaError::BadReserved, "fixed-header Reserved field is 0x" +
                                          [&] {
                                              char buf[5];
                                              std::snprintf(buf, sizeof(buf), "%04x", reserved);
                                              return std::string(buf);
                                          }());
    }
    if (messageLength < PANA_HEADER_SIZE) {
        fail(PanaError::BadLength,
             "Message Length " + std::to_string(messageLength) + " smaller than header");
    }
    if (messageLength > size) {
        fail(PanaError::BadLength,
             "Message Length " + std::to_string(messageLength) +
                 " exceeds datagram size " + std::to_string(size));
    }
    // A single PANA datagram carries exactly one message; any trailing bytes
    // are a framing/smuggling violation.
    if (messageLength != size) {
        fail(PanaError::BadLength,
             "datagram size " + std::to_string(size) +
                 " does not equal Message Length " + std::to_string(messageLength));
    }

    MessageType type;
    switch (static_cast<MessageType>(typeValue)) {
        case MessageType::PanaClientInitiation:
        case MessageType::PanaAuthRequest:
        case MessageType::PanaAuthAnswer:
        case MessageType::PanaTerminationRequest:
        case MessageType::PanaTerminationAnswer:
        case MessageType::PanaNotificationRequest:
        case MessageType::PanaNotificationAnswer:
            type = static_cast<MessageType>(typeValue);
            break;
        default:
            fail(PanaError::BadMessageType,
                 "unknown Message Type " + std::to_string(typeValue));
    }

    PanaMessage::validateFlags(type, flags);

    PanaMessage message;
    message.type = type;
    message.flags = flags;
    message.sessionId = sessionId;
    message.sequence = sequence;
    message.avps = parseAvpList(data + PANA_HEADER_SIZE, messageLength - PANA_HEADER_SIZE);

    // Reject duplicate standard AVPs (in particular more than one AUTH).
    std::set<std::uint32_t> seenStandard;
    for (const Avp& avp : message.avps) {
        if (avp.code >= AVP_CODE_AUTH && avp.code <= AVP_CODE_TERMINATION_CAUSE) {
            if (!seenStandard.insert(avp.code).second) {
                fail(PanaError::DuplicateAvp,
                     "duplicate standard AVP code " + std::to_string(avp.code));
            }
        }
    }

    return message;
}

PanaMessage decodeMessage(const Bytes& datagram) {
    return decodeMessage(datagram.data(), datagram.size());
}

}  // namespace pana
