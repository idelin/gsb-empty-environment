#include "s2/s2_frame.hpp"

#include <cstring>

namespace s2 {

ByteVector encodeS2Aad(const S2AadInput& input) {
    ByteVector aad;
    const char domain[] = "G9959-S2-AAD-v1";
    aad.reserve(sizeof(domain) - 1 + 1 + 1 + 4 + 2 + 1 + 1 + 1 + 2 +
                input.extension_bytes.size());
    appendBytes(aad, domain, sizeof(domain) - 1);
    appendU8(aad, input.sender_node_id);
    appendU8(aad, input.receiver_node_id);
    appendBe32(aad, input.home_id);
    appendBe16(aad, input.message_length);
    appendU8(aad, input.sequence_number);
    appendU8(aad, input.key_bits);
    appendU8(aad, static_cast<Byte>(input.kind));
    appendBe16(aad, static_cast<std::uint16_t>(input.extension_bytes.size()));
    appendBytes(aad, input.extension_bytes.data(), input.extension_bytes.size());
    return aad;
}

S2Status encodeS2Frame(const S2FrameHeader& header, ByteSpan extension_bytes,
                      ByteSpan ciphertext, const CcmTag& tag, ByteVector& wire) {
    if (extension_bytes.size() > 0xFFU || ciphertext.size() > 0xFFFFU ||
        header.message_length != ciphertext.size() || header.version != kS2Version) {
        return S2Status::InvalidArgument;
    }
    if (header.kind != FrameKind::Unicast && header.kind != FrameKind::Multicast) {
        return S2Status::InvalidArgument;
    }

    wire.clear();
    wire.reserve(kS2HeaderSize + extension_bytes.size() + ciphertext.size() + kCcmTagSize);
    appendU8(wire, kS2Magic0);
    appendU8(wire, kS2Magic1);
    appendU8(wire, header.version);
    appendU8(wire, static_cast<Byte>(header.kind));
    appendBe32(wire, header.home_id);
    appendU8(wire, header.source_node);
    appendU8(wire, header.destination_node);
    appendU8(wire, header.sequence);
    appendU8(wire, static_cast<Byte>(extension_bytes.size()));
    appendBe16(wire, header.message_length);
    appendBytes(wire, extension_bytes.data(), extension_bytes.size());
    appendBytes(wire, ciphertext.data(), ciphertext.size());
    appendBytes(wire, tag.data(), tag.size());
    return S2Status::Ok;
}

S2Status parseS2Frame(ByteSpan wire, ParsedS2Frame& frame) {
    frame = ParsedS2Frame{};
    if (wire.size() < kS2HeaderSize + kCcmTagSize) {
        return S2Status::TruncatedFrame;
    }
    if (wire[0] != kS2Magic0 || wire[1] != kS2Magic1) {
        return S2Status::MalformedFrame;
    }
    if (wire[2] != kS2Version) {
        return S2Status::UnsupportedVersion;
    }

    const FrameKind kind = static_cast<FrameKind>(wire[3]);
    if (kind != FrameKind::Unicast && kind != FrameKind::Multicast) {
        return S2Status::MalformedFrame;
    }

    S2FrameHeader header;
    header.version = wire[2];
    header.kind = kind;
    header.home_id = loadBe32(wire.data() + 4);
    header.source_node = wire[8];
    header.destination_node = wire[9];
    header.sequence = wire[10];
    const std::uint8_t extension_length = wire[11];
    header.message_length = loadBe16(wire.data() + 12);

    const std::size_t expected_size =
        kS2HeaderSize + static_cast<std::size_t>(extension_length) +
        header.message_length + kCcmTagSize;
    if (wire.size() < expected_size) {
        return S2Status::TruncatedFrame;
    }
    if (wire.size() > expected_size) {
        return S2Status::MalformedFrame;
    }

    const std::size_t extension_offset = kS2HeaderSize;
    const std::size_t ciphertext_offset = extension_offset + extension_length;
    const std::size_t tag_offset = ciphertext_offset + header.message_length;

    frame.header = header;
    frame.extension_bytes.assign(wire.data() + extension_offset,
                                  wire.data() + extension_offset + extension_length);
    frame.ciphertext.assign(wire.data() + ciphertext_offset,
                            wire.data() + ciphertext_offset + header.message_length);
    std::memcpy(frame.tag.data(), wire.data() + tag_offset, kCcmTagSize);

    S2Status status = decodeS2Extension(ByteSpan(frame.extension_bytes), frame.extension);
    if (status != S2Status::Ok) {
        return status;
    }
    return S2Status::Ok;
}

}  // namespace s2
