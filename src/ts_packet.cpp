#include "bissca/ts_packet.hpp"

#include "bissca/hmac.hpp"

#include <cstring>

namespace bissca::ts {

namespace {

constexpr uint8_t AFC_PAYLOAD_ONLY = 0x01;
constexpr uint8_t AFC_ADAPTATION_ONLY = 0x02;
constexpr uint8_t AFC_BOTH = 0x03;

} // namespace

size_t payloadLength(const TsHeader& header) {
    if (!header.payloadPresent) return 0;
    if (header.payloadOffset >= PACKET_SIZE) return 0;
    return PACKET_SIZE - header.payloadOffset;
}

TsPacket parsePacket(const uint8_t* data, size_t length) {
    if (data == nullptr || length < PACKET_SIZE) {
        throwError(ErrorCode::TruncatedPacket, "MPEG-TS packet must be 188 bytes");
    }
    if (data[0] != TS_SYNC_BYTE) {
        throwError(ErrorCode::BadSync, "sync byte 0x47 expected, got 0x" + toHex(data, 1));
    }

    TsPacket packet;
    packet.raw.assign(data, data + PACKET_SIZE);
    const uint8_t* p = packet.raw.data();

    TsHeader& h = packet.header;
    h.sync = p[0];
    h.transportErrorIndicator = (p[1] & 0x80) != 0;
    h.payloadUnitStartIndicator = (p[1] & 0x40) != 0;
    h.transportPriority = (p[1] & 0x20) != 0;
    h.pid = static_cast<uint16_t>(((p[1] & 0x1F) << 8) | p[2]);
    h.tsc = static_cast<uint8_t>((p[3] >> 6) & 0x03);
    h.adaptationControl = static_cast<uint8_t>((p[3] >> 4) & 0x03);
    h.continuityCounter = static_cast<uint8_t>(p[3] & 0x0F);

    if (h.adaptationControl == 0x00) {
        throwError(ErrorCode::BadAdaptationField, "AFC=00 is reserved");
    }

    size_t offset = 4;
    h.payloadPresent = (h.adaptationControl == AFC_PAYLOAD_ONLY ||
                        h.adaptationControl == AFC_BOTH);
    h.hasAdaptationField = (h.adaptationControl == AFC_ADAPTATION_ONLY ||
                            h.adaptationControl == AFC_BOTH);

    if (h.hasAdaptationField) {
        if (offset + 1 > PACKET_SIZE) {
            throwError(ErrorCode::BadAdaptationField, "adaptation length octet out of packet");
        }
        h.adaptationLength = p[offset];
        offset += 1;
        if (offset + h.adaptationLength > PACKET_SIZE) {
            throwError(ErrorCode::BadAdaptationField, "adaptation field length overruns packet");
        }
        h.adaptationField.assign(p + offset, p + offset + h.adaptationLength);
        offset += h.adaptationLength;
    }

    h.payloadOffset = offset;
    if (h.payloadPresent) {
        packet.payload.assign(p + offset, p + PACKET_SIZE);
    }
    return packet;
}

TsPacket parsePacket(const Bytes& packet) {
    return parsePacket(packet.data(), packet.size());
}

Bytes buildPacket(uint16_t pid, uint8_t tsc, uint8_t continuityCounter,
                  const Bytes& payload, const Bytes* adaptation,
                  bool payloadUnitStart, bool transportError, bool priority) {
    if (pid > PID_MASK) throwError(ErrorCode::InvalidArgument, "PID exceeds 13 bits");
    if (tsc > 3) throwError(ErrorCode::InvalidArgument, "TSC exceeds 2 bits");
    if (continuityCounter > 0x0F) throwError(ErrorCode::InvalidArgument, "CC exceeds 4 bits");

    Bytes packet(PACKET_SIZE, 0xFF);
    packet[0] = TS_SYNC_BYTE;
    packet[1] = static_cast<uint8_t>(
        (transportError ? 0x80 : 0) | (payloadUnitStart ? 0x40 : 0) |
        (priority ? 0x20 : 0) | ((pid >> 8) & 0x1F));
    packet[2] = static_cast<uint8_t>(pid & 0xFF);

    if (adaptation == nullptr) {
        if (payload.size() != PACKET_SIZE - 4) {
            throwError(ErrorCode::InvalidArgument,
                       "payload-only TS packet needs exactly 184 payload bytes");
        }
        packet[3] = static_cast<uint8_t>((tsc << 6) | (AFC_PAYLOAD_ONLY << 4) |
                                         (continuityCounter & 0x0F));
        std::memcpy(packet.data() + 4, payload.data(), payload.size());
        return packet;
    }

    const Bytes& af = *adaptation;
    if (af.size() > PACKET_SIZE - 5) {
        throwError(ErrorCode::InvalidArgument, "adaptation content too long");
    }
    size_t payloadStart = 5 + af.size();
    if (payloadStart + payload.size() != PACKET_SIZE) {
        throwError(ErrorCode::InvalidArgument,
                   "adaptation+payload must fill the 188-byte TS packet exactly");
    }
    packet[3] = static_cast<uint8_t>((tsc << 6) | (AFC_BOTH << 4) |
                                      (continuityCounter & 0x0F));
    packet[4] = static_cast<uint8_t>(af.size());
    if (!af.empty()) std::memcpy(packet.data() + 5, af.data(), af.size());
    if (!payload.empty()) {
        std::memcpy(packet.data() + payloadStart, payload.data(), payload.size());
    }
    return packet;
}

Bytes derivePacketIv(const TsHeader& header, const Bytes& cw, size_t payloadLength) {
    if (cw.size() != 16) throwError(ErrorCode::CryptoError, "control word must be 16 bytes");
    ByteWriter context(32);
    static const char domain[] = "BISSCA/TS-CTS-IV/v1";
    context.bytes(reinterpret_cast<const uint8_t*>(domain), sizeof(domain) - 1);
    context.u16(header.pid);
    context.u8(header.tsc);
    context.u8(header.adaptationControl);
    context.u8(header.continuityCounter & 0x0F);
    context.u16(static_cast<uint16_t>(payloadLength & 0xFFFF));
    Bytes mac = hmacSha256(cw, context.data());
    return Bytes(mac.begin(), mac.begin() + 16);
}

Bytes derivePacketIv(const TsHeader& header, const Bytes& cw) {
    return derivePacketIv(header, cw, payloadLength(header));
}

Bytes scramblePayload(const TsHeader& header, const Bytes& cw,
                      const Bytes& plainPayload) {
    Bytes iv = derivePacketIv(header, cw, plainPayload.size());
    return aes128CbcCtsEncrypt(cw, iv, plainPayload);
}

Bytes descramblePayload(const TsHeader& header, const Bytes& cw,
                        const Bytes& scrambledPayload) {
    Bytes iv = derivePacketIv(header, cw, scrambledPayload.size());
    return aes128CbcCtsDecrypt(cw, iv, scrambledPayload);
}

Bytes withClearPayload(const TsPacket& packet, const Bytes& plainPayload) {
    if (plainPayload.size() != packet.payload.size()) {
        throwError(ErrorCode::InvalidArgument, "clear payload length does not match TS payload region");
    }
    Bytes out = packet.raw;
    if (!plainPayload.empty()) {
        std::memcpy(out.data() + packet.header.payloadOffset, plainPayload.data(),
                    plainPayload.size());
    }
    out[3] = static_cast<uint8_t>(out[3] & 0x3F); // TSC := 00
    return out;
}

const char* tscName(uint8_t tsc) {
    switch (tsc & 0x03) {
        case 0: return "clear(00)";
        case 1: return "reserved(01)";
        case 2: return "even(10)";
        case 3: return "odd(11)";
    }
    return "unknown";
}

} // namespace bissca::ts
