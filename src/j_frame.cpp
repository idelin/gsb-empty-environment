#include "link16/j_frame.hpp"

#include "link16/crypto.hpp"

#include <cstdio>
#include <cstring>

namespace link16 {

bool JSeriesHeader::isValid() const {
    return family <= 7u && number <= 9u;
}

bool JSeriesHeader::encode(std::array<uint8_t, kJHeaderSize>& output) const {
    if (!isValid()) {
        return false;
    }
    output.fill(0);
    output[0] = family;
    output[1] = number;
    crypto::writeBe16(output.data() + 2, sourceTrack);
    crypto::writeBe16(output.data() + 4, destinationTrack);
    output[6] = flags;
    output[7] = 0; // reserved
    crypto::writeBe32(output.data() + 8, serial);
    crypto::writeBe32(output.data() + 12, 0); // reserved
    return true;
}

bool JSeriesHeader::decode(const uint8_t* input, std::size_t length,
                           JSeriesHeader& output) {
    if (input == nullptr || length < kJHeaderSize) {
        return false;
    }
    JSeriesHeader parsed;
    parsed.family = input[0];
    parsed.number = input[1];
    parsed.sourceTrack = crypto::readBe16(input + 2);
    parsed.destinationTrack = crypto::readBe16(input + 4);
    parsed.flags = input[6];
    if (input[7] != 0) {
        return false;
    }
    parsed.serial = crypto::readBe32(input + 8);
    if (crypto::readBe32(input + 12) != 0) {
        return false;
    }
    if (!parsed.isValid()) {
        return false;
    }
    output = parsed;
    return true;
}

std::string JSeriesHeader::label() const {
    char buffer[16];
    std::snprintf(buffer, sizeof(buffer), "J%u.%u",
                  static_cast<unsigned>(family), static_cast<unsigned>(number));
    return std::string(buffer);
}

void OuterFrameHeader::encode(std::array<uint8_t, kOuterHeaderSize>& output) const {
    output.fill(0);
    crypto::writeBe32(output.data() + 0, magic);
    output[4] = version;
    output[5] = flags;
    crypto::writeBe64(output.data() + 6, epoch);
    crypto::writeBe16(output.data() + 14, frame);
    crypto::writeBe16(output.data() + 16, slot);
    crypto::writeBe32(output.data() + 18, transportPeriod);
    crypto::writeBe32(output.data() + 22, messagePeriod);
    crypto::writeBe16(output.data() + 26, jHeaderLength);
    crypto::writeBe32(output.data() + 28, payloadLength);
}

bool OuterFrameHeader::decode(const uint8_t* input, std::size_t length,
                              OuterFrameHeader& output) {
    if (input == nullptr || length < kOuterHeaderSize) {
        return false;
    }
    OuterFrameHeader parsed;
    parsed.magic = crypto::readBe32(input + 0);
    parsed.version = input[4];
    parsed.flags = input[5];
    parsed.epoch = crypto::readBe64(input + 6);
    parsed.frame = crypto::readBe16(input + 14);
    parsed.slot = crypto::readBe16(input + 16);
    parsed.transportPeriod = crypto::readBe32(input + 18);
    parsed.messagePeriod = crypto::readBe32(input + 22);
    parsed.jHeaderLength = crypto::readBe16(input + 26);
    parsed.payloadLength = crypto::readBe32(input + 28);
    output = parsed;
    return true;
}

const uint8_t* DecodedFrame::jHeaderBytes() const {
    return wire.data() + jHeaderOffset;
}

const uint8_t* DecodedFrame::payloadBytes() const {
    return wire.data() + payloadOffset;
}

const uint8_t* DecodedFrame::messageTagBytes() const {
    return wire.data() + messageTagOffset;
}

const uint8_t* DecodedFrame::transportTagBytes() const {
    return wire.data() + transportTagOffset;
}

bool parseWireFrame(const std::vector<uint8_t>& wire, DecodedFrame& decoded,
                   RejectReason& reason) {
    reason = RejectReason::MalformedFrame;

    const std::size_t minimumSize =
        kOuterHeaderSize + kJHeaderSize + kTagSize * 2;
    if (wire.size() < minimumSize) {
        return false;
    }

    OuterFrameHeader outer;
    if (!OuterFrameHeader::decode(wire.data(), wire.size(), outer)) {
        return false;
    }
    if (outer.magic != kFrameMagic) {
        reason = RejectReason::BadMagic;
        return false;
    }
    if (outer.version != kProtocolVersion) {
        reason = RejectReason::UnsupportedVersion;
        return false;
    }
    if ((outer.flags & static_cast<uint8_t>(~kFlagKnownMask)) != 0) {
        reason = RejectReason::BadFlags;
        return false;
    }
    if (outer.jHeaderLength != kJHeaderSize) {
        return false;
    }

    const std::size_t expectedSize =
        kOuterHeaderSize + static_cast<std::size_t>(outer.jHeaderLength) +
        static_cast<std::size_t>(outer.payloadLength) + kTagSize * 2;
    if (wire.size() != expectedSize) {
        return false;
    }

    DecodedFrame parsed;
    parsed.wire = wire;
    parsed.outer = outer;
    parsed.jHeaderOffset = kOuterHeaderSize;
    parsed.payloadOffset = parsed.jHeaderOffset + outer.jHeaderLength;
    parsed.messageTagOffset =
        parsed.payloadOffset + static_cast<std::size_t>(outer.payloadLength);
    parsed.transportTagOffset = parsed.messageTagOffset + kTagSize;

    decoded = std::move(parsed);
    reason = RejectReason::None;
    return true;
}

std::vector<uint8_t> buildWireFrame(
    const OuterFrameHeader& outer,
    const std::array<uint8_t, kJHeaderSize>& protectedJHeader,
    const std::vector<uint8_t>& encryptedPayload,
    const std::array<uint8_t, kTagSize>& messageTag,
    const std::array<uint8_t, kTagSize>& transportTag) {
    std::array<uint8_t, kOuterHeaderSize> headerBytes{};
    outer.encode(headerBytes);

    std::vector<uint8_t> frame;
    frame.reserve(headerBytes.size() + protectedJHeader.size() +
                  encryptedPayload.size() + messageTag.size() +
                  transportTag.size());
    frame.insert(frame.end(), headerBytes.begin(), headerBytes.end());
    frame.insert(frame.end(), protectedJHeader.begin(), protectedJHeader.end());
    frame.insert(frame.end(), encryptedPayload.begin(), encryptedPayload.end());
    frame.insert(frame.end(), messageTag.begin(), messageTag.end());
    frame.insert(frame.end(), transportTag.begin(), transportTag.end());
    return frame;
}

} // namespace link16
