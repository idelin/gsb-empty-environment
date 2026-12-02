#include "lmp/wire.hpp"

#include <cstring>
#include <stdexcept>

namespace lmp::wire {

bool isKnownMsgType(uint16_t type) {
    return type >= 1U && type <= 15U;
}

const char* msgTypeName(uint16_t type) {
    switch (static_cast<MsgType>(type)) {
    case MsgType::Config: return "Config";
    case MsgType::ConfigAck: return "ConfigAck";
    case MsgType::ConfigNack: return "ConfigNack";
    case MsgType::Hello: return "Hello";
    case MsgType::BeginVerify: return "BeginVerify";
    case MsgType::BeginVerifyAck: return "BeginVerifyAck";
    case MsgType::BeginVerifyNack: return "BeginVerifyNack";
    case MsgType::EndVerify: return "EndVerify";
    case MsgType::EndVerifyAck: return "EndVerifyAck";
    case MsgType::Test: return "Test";
    case MsgType::TestStatusSuccess: return "TestStatusSuccess";
    case MsgType::TestStatusFailure: return "TestStatusFailure";
    case MsgType::LinkSummary: return "LinkSummary";
    case MsgType::LinkSummaryAck: return "LinkSummaryAck";
    case MsgType::LinkSummaryNack: return "LinkSummaryNack";
    }
    return "Unknown";
}

const char* parseErrorString(ParseError error) {
    switch (error) {
    case ParseError::None: return "none";
    case ParseError::TruncatedHeader: return "truncated common header";
    case ParseError::BadVersion: return "unsupported LMP version";
    case ParseError::UnknownMessageType: return "unknown message type";
    case ParseError::LengthTooSmall: return "LMP length smaller than header";
    case ParseError::LengthMisaligned: return "LMP length not 4-byte aligned";
    case ParseError::LengthOutOfBounds: return "LMP length exceeds datagram";
    case ParseError::TruncatedObjectHeader: return "truncated object header";
    case ParseError::BadObjectLength: return "invalid object length";
    case ParseError::ObjectOverflow: return "object exceeds LMP length";
    case ParseError::BadObjectBody: return "object body too short or malformed";
    case ParseError::MissingAuthObject: return "missing authentication object";
    }
    return "unknown parse error";
}

std::vector<uint8_t> encodeConfigBody(const ConfigParameters& params) {
    std::vector<uint8_t> body(12U, 0U);
    bePut16(body.data() + 0, params.hello_interval_ms);
    bePut16(body.data() + 2, params.hello_dead_interval_ms);
    bePut16(body.data() + 4, params.verify_interval_ms);
    bePut16(body.data() + 6, params.reserved);
    bePut32(body.data() + 8, params.reserved2);
    return body;
}

bool decodeConfigBody(const uint8_t* body, std::size_t body_len,
                      ConfigParameters& out) {
    if (body == nullptr || body_len < 4U) {
        return false;
    }
    out.hello_interval_ms = beGet16(body + 0);
    out.hello_dead_interval_ms = beGet16(body + 2);
    if (body_len >= 6U) {
        out.verify_interval_ms = beGet16(body + 4);
    }
    if (body_len >= 8U) {
        out.reserved = beGet16(body + 6);
    }
    if (body_len >= 12U) {
        out.reserved2 = beGet32(body + 8);
    }
    return true;
}

namespace {

ParseError decodeObjectBody(const ObjectView& view, ParsedMessage& msg) {
    const uint8_t* body = view.body;
    const std::size_t body_len = view.body_length;

    switch (static_cast<ObjectClass>(view.cls)) {
    case ObjectClass::CcId:
        if (body_len < 4U) {
            return ParseError::BadObjectBody;
        }
        if (view.ctype == kCcIdLocal) {
            msg.cc_id.local = beGet32(body);
            msg.cc_id.has_local = true;
        } else if (view.ctype == kCcIdRemote) {
            msg.cc_id.remote = beGet32(body);
            msg.cc_id.has_remote = true;
        }
        return ParseError::None;

    case ObjectClass::NodeId:
        if (view.ctype == kNodeIdIPv4) {
            if (body_len < 4U) {
                return ParseError::BadObjectBody;
            }
            msg.node_id.ipv4 = beGet32(body);
            msg.node_id.ipv6 = false;
            msg.node_id.present = true;
        } else if (view.ctype == kNodeIdIPv6) {
            if (body_len < 16U) {
                return ParseError::BadObjectBody;
            }
            std::memcpy(msg.node_id.ipv6_bytes.data(), body, 16U);
            msg.node_id.ipv6 = true;
            msg.node_id.present = true;
        }
        return ParseError::None;

    case ObjectClass::MessageId:
        if (body_len < 4U) {
            return ParseError::BadObjectBody;
        }
        if (view.ctype == kMessageIdRequest) {
            msg.message_id.id = beGet32(body);
            msg.message_id.is_ack = false;
            msg.message_id.present = true;
        } else if (view.ctype == kMessageIdAck) {
            msg.message_id_ack.id = beGet32(body);
            msg.message_id_ack.is_ack = true;
            msg.message_id_ack.present = true;
        }
        return ParseError::None;

    case ObjectClass::Config:
        if (decodeConfigBody(body, body_len, msg.config)) {
            msg.config_present = true;
        }
        return ParseError::None;

    case ObjectClass::Hello:
        if (view.ctype == kHelloCType) {
            if (body_len < 8U) {
                return ParseError::BadObjectBody;
            }
            msg.hello.tx_seq = beGet32(body + 0);
            msg.hello.rcv_seq = beGet32(body + 4);
            msg.hello.present = true;
        }
        return ParseError::None;

    case ObjectClass::BeginVerify:
        if (view.ctype == kBeginVerifyCType) {
            if (body_len < 4U) {
                return ParseError::BadObjectBody;
            }
            msg.begin_verify.verify_interval_ms = beGet16(body + 0);
            msg.begin_verify.number_of_data_links = beGet16(body + 2);
            msg.begin_verify.present = true;
        }
        return ParseError::None;

    case ObjectClass::VerifyId:
        if (view.ctype == kVerifyIdCType) {
            if (body_len < 4U) {
                return ParseError::BadObjectBody;
            }
            msg.verify_id.id = beGet32(body);
            msg.verify_id.present = true;
        }
        return ParseError::None;

    case ObjectClass::TeLink:
        if (view.ctype == kTeLinkIPv4 || view.ctype == kTeLinkUnnumbered) {
            if (body_len < 4U) {
                return ParseError::BadObjectBody;
            }
            msg.te_link.ctype = view.ctype;
            msg.te_link.local_id = beGet32(body + 0);
            if (body_len >= 8U) {
                msg.te_link.remote_id = beGet32(body + 4);
            }
            msg.te_link.present = true;
        } else if (view.ctype == kTeLinkIPv6) {
            if (body_len < 32U) {
                return ParseError::BadObjectBody;
            }
            msg.te_link.ctype = view.ctype;
            std::memcpy(msg.te_link.ipv6_local.data(), body, 16U);
            std::memcpy(msg.te_link.ipv6_remote.data(), body + 16U, 16U);
            msg.te_link.present = true;
        }
        return ParseError::None;

    case ObjectClass::DataLink:
        if (view.ctype == kDataLinkCType) {
            if (body_len < 4U) {
                return ParseError::BadObjectBody;
            }
            DataLinkInfo link;
            link.local_interface = beGet32(body + 0);
            if (body_len >= 8U) {
                link.remote_interface = beGet32(body + 4);
            }
            msg.data_links.push_back(link);
        }
        return ParseError::None;

    case ObjectClass::InterfaceId:
        if (body_len >= 4U &&
            (view.ctype == kInterfaceIPv4Local ||
             view.ctype == kInterfaceIPv4Remote ||
             view.ctype == kInterfaceUnnumberedLocal ||
             view.ctype == kInterfaceUnnumberedRemote)) {
            msg.interface_ids.push_back(beGet32(body + 0));
        }
        return ParseError::None;

    case ObjectClass::IntegrityAuth:
        if (view.ctype == kAuthCType) {
            if (body_len < kAuthKeyIdSize + kAuthDigestSize) {
                return ParseError::BadObjectBody;
            }
            msg.auth.key_id = beGet32(body + 0);
            std::memcpy(msg.auth.digest.data(), body + kAuthKeyIdSize,
                        kAuthDigestSize);
            msg.auth.digest_offset = view.body_offset + kAuthKeyIdSize;
            msg.auth.present = true;
        }
        return ParseError::None;

    case ObjectClass::LinkId:
    case ObjectClass::BeginVerifyAck:
    default:
        // Structural object; typed consumers use the generic view when needed.
        return ParseError::None;
    }
}

} // namespace

ParseError parseMessage(const uint8_t* data, std::size_t len,
                       ParsedMessage& out) {
    out = ParsedMessage{};

    if (data == nullptr || len < kCommonHeaderSize) {
        return ParseError::TruncatedHeader;
    }

    const uint8_t version_byte = data[0];
    // Canonical RFC-style packing puts Version in the high nibble (0x10).
    // Also tolerate a packed full-byte Version encoding (0x01).
    if ((version_byte >> 4) != kProtocolVersion && version_byte != 0x01U) {
        return ParseError::BadVersion;
    }

    out.header.version_nibble = kProtocolVersion;
    out.header.flags = data[1];
    out.header.msg_type = beGet16(data + 2);
    out.header.length = beGet16(data + 4);
    out.header.reserved1 = beGet16(data + 6);
    out.header.reserved2 = beGet32(data + 8);

    if (!isKnownMsgType(out.header.msg_type)) {
        return ParseError::UnknownMessageType;
    }
    if (out.header.length < kCommonHeaderSize) {
        return ParseError::LengthTooSmall;
    }
    if ((out.header.length & 3U) != 0U) {
        return ParseError::LengthMisaligned;
    }
    if (static_cast<std::size_t>(out.header.length) > len) {
        return ParseError::LengthOutOfBounds;
    }

    std::size_t offset = kCommonHeaderSize;
    const std::size_t message_end = static_cast<std::size_t>(out.header.length);

    while (offset < message_end) {
        if (message_end - offset < kObjectHeaderSize) {
            return ParseError::TruncatedObjectHeader;
        }

        ObjectView view;
        view.header_offset = offset;
        view.negotiable = (data[offset] & 0x80U) != 0;
        view.ctype = static_cast<uint8_t>(data[offset] & 0x7FU);
        view.cls = data[offset + 1];
        view.length = beGet16(data + offset + 2);

        if (view.length < kObjectHeaderSize) {
            return ParseError::BadObjectLength;
        }
        if ((view.length & 3U) != 0U) {
            return ParseError::BadObjectLength;
        }
        const std::size_t object_length = static_cast<std::size_t>(view.length);
        if (object_length > message_end - offset) {
            return ParseError::ObjectOverflow;
        }

        view.body_offset = offset + kObjectHeaderSize;
        view.body_length = object_length - kObjectHeaderSize;
        view.body = data + view.body_offset;

        const ParseError body_error = decodeObjectBody(view, out);
        if (body_error != ParseError::None) {
            return body_error;
        }

        out.objects.push_back(view);
        offset += object_length;
    }

    return ParseError::None;
}

ParseError parseMessage(const std::vector<uint8_t>& packet,
                       ParsedMessage& out) {
    return parseMessage(packet.data(), packet.size(), out);
}

MessageBuilder::MessageBuilder(uint16_t msg_type, uint8_t flags)
    : buffer_(kCommonHeaderSize, 0U) {
    buffer_[0] = static_cast<uint8_t>((kProtocolVersion << 4) & 0xFFU);
    buffer_[1] = flags;
    bePut16(buffer_.data() + 2, msg_type);
}

MessageBuilder::MessageBuilder(MsgType msg_type, uint8_t flags)
    : MessageBuilder(static_cast<uint16_t>(msg_type), flags) {}

void MessageBuilder::appendObjectHeader(uint8_t cls, uint8_t ctype,
                                        uint16_t object_len, bool negotiable) {
    buffer_.push_back(static_cast<uint8_t>(
        (negotiable ? 0x80U : 0U) | (ctype & 0x7FU)));
    buffer_.push_back(static_cast<uint8_t>(cls & 0xFFU));
    uint8_t length_bytes[2];
    bePut16(length_bytes, object_len);
    buffer_.insert(buffer_.end(), length_bytes, length_bytes + 2);
}

MessageBuilder& MessageBuilder::addObject(uint8_t cls, uint8_t ctype,
                                         const uint8_t* body,
                                         std::size_t body_len,
                                         bool negotiable) {
    if (body_len > 65532U) {
        throw std::length_error("LMP object body exceeds 16-bit length");
    }
    const std::size_t padded_body = (body_len + 3U) & ~static_cast<std::size_t>(3U);
    const uint16_t object_len =
        static_cast<uint16_t>(kObjectHeaderSize + padded_body);

    appendObjectHeader(cls, ctype, object_len, negotiable);
    if (body_len != 0U && body != nullptr) {
        buffer_.insert(buffer_.end(), body, body + body_len);
    }
    const std::size_t padding = padded_body - body_len;
    buffer_.insert(buffer_.end(), padding, 0U);
    return *this;
}

MessageBuilder& MessageBuilder::addObject(uint8_t cls, uint8_t ctype,
                                         const std::vector<uint8_t>& body,
                                         bool negotiable) {
    return addObject(cls, ctype, body.data(), body.size(), negotiable);
}

MessageBuilder& MessageBuilder::addCcId(uint32_t local_cc_id,
                                        uint32_t remote_cc_id) {
    std::vector<uint8_t> local_body(4U);
    bePut32(local_body.data(), local_cc_id);
    addObject(static_cast<uint8_t>(ObjectClass::CcId), kCcIdLocal,
              local_body, false);
    std::vector<uint8_t> remote_body(4U);
    bePut32(remote_body.data(), remote_cc_id);
    addObject(static_cast<uint8_t>(ObjectClass::CcId), kCcIdRemote,
              remote_body, false);
    return *this;
}

MessageBuilder& MessageBuilder::addNodeId(uint32_t ipv4_node_id) {
    std::vector<uint8_t> body(4U);
    bePut32(body.data(), ipv4_node_id);
    addObject(static_cast<uint8_t>(ObjectClass::NodeId), kNodeIdIPv4, body);
    return *this;
}

MessageBuilder& MessageBuilder::addNodeIdIpv6(
    const std::array<uint8_t, 16>& ipv6) {
    addObject(static_cast<uint8_t>(ObjectClass::NodeId), kNodeIdIPv6,
              std::vector<uint8_t>(ipv6.begin(), ipv6.end()));
    return *this;
}

MessageBuilder& MessageBuilder::addMessageId(uint32_t id) {
    std::vector<uint8_t> body(4U);
    bePut32(body.data(), id);
    addObject(static_cast<uint8_t>(ObjectClass::MessageId),
              kMessageIdRequest, body);
    return *this;
}

MessageBuilder& MessageBuilder::addMessageIdAck(uint32_t id) {
    std::vector<uint8_t> body(4U);
    bePut32(body.data(), id);
    addObject(static_cast<uint8_t>(ObjectClass::MessageId),
              kMessageIdAck, body);
    return *this;
}

MessageBuilder& MessageBuilder::addHello(uint32_t tx_seq, uint32_t rcv_seq) {
    std::vector<uint8_t> body(8U);
    bePut32(body.data() + 0, tx_seq);
    bePut32(body.data() + 4, rcv_seq);
    addObject(static_cast<uint8_t>(ObjectClass::Hello), kHelloCType, body);
    return *this;
}

MessageBuilder& MessageBuilder::addBeginVerify(uint16_t interval_ms,
                                              uint16_t num_data_links) {
    std::vector<uint8_t> body(8U, 0U);
    bePut16(body.data() + 0, interval_ms);
    bePut16(body.data() + 2, num_data_links);
    return addObject(static_cast<uint8_t>(ObjectClass::BeginVerify),
                     kBeginVerifyCType, body);
}

MessageBuilder& MessageBuilder::addVerifyId(uint32_t verify_id) {
    std::vector<uint8_t> body(4U);
    bePut32(body.data(), verify_id);
    addObject(static_cast<uint8_t>(ObjectClass::VerifyId), kVerifyIdCType,
              body);
    return *this;
}

MessageBuilder& MessageBuilder::addTeLink(uint32_t local_link_id,
                                         uint32_t remote_link_id,
                                         uint8_t ctype) {
    std::vector<uint8_t> body(8U, 0U);
    bePut32(body.data() + 0, local_link_id);
    bePut32(body.data() + 4, remote_link_id);
    return addObject(static_cast<uint8_t>(ObjectClass::TeLink), ctype, body);
}

MessageBuilder& MessageBuilder::addDataLink(uint32_t local_interface,
                                           uint32_t remote_interface) {
    std::vector<uint8_t> body(8U, 0U);
    bePut32(body.data() + 0, local_interface);
    bePut32(body.data() + 4, remote_interface);
    return addObject(static_cast<uint8_t>(ObjectClass::DataLink),
                     kDataLinkCType, body);
}

MessageBuilder& MessageBuilder::addInterfaceId(uint32_t interface_id,
                                               uint8_t ctype) {
    std::vector<uint8_t> body(4U);
    bePut32(body.data(), interface_id);
    return addObject(static_cast<uint8_t>(ObjectClass::InterfaceId), ctype,
                     body);
}

MessageBuilder& MessageBuilder::addConfig(const ConfigParameters& params) {
    return addObject(static_cast<uint8_t>(ObjectClass::Config),
                     kConfigCType, encodeConfigBody(params));
}

MessageBuilder& MessageBuilder::addAuthPlaceholder(uint32_t key_id) {
    std::vector<uint8_t> body(kAuthKeyIdSize + kAuthDigestSize, 0U);
    bePut32(body.data(), key_id);
    return addObject(static_cast<uint8_t>(ObjectClass::IntegrityAuth),
                     kAuthCType, body);
}

std::vector<uint8_t> MessageBuilder::build() const {
    std::vector<uint8_t> packet = buffer_;
    if (packet.size() > 0xFFFFU) {
        throw std::length_error("LMP message exceeds 16-bit length");
    }
    bePut16(packet.data() + 4, static_cast<uint16_t>(packet.size()));
    return packet;
}

} // namespace lmp::wire
