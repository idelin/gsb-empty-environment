#include "lorawan11/frame.hpp"

namespace lorawan11 {

const char* mtypeToString(MType type) {
    switch (type) {
        case MType::JoinRequest: return "JoinRequest";
        case MType::JoinAccept: return "JoinAccept";
        case MType::UnconfirmedDataUp: return "UnconfirmedDataUp";
        case MType::ConfirmedDataUp: return "ConfirmedDataUp";
        case MType::UnconfirmedDataDown: return "UnconfirmedDataDown";
        case MType::ConfirmedDataDown: return "ConfirmedDataDown";
        case MType::RejoinRequest: return "RejoinRequest";
        case MType::Proprietary: return "Proprietary";
    }
    return "Unknown";
}

bool isDataMType(MType type) {
    return type == MType::UnconfirmedDataUp ||
           type == MType::ConfirmedDataUp ||
           type == MType::UnconfirmedDataDown ||
           type == MType::ConfirmedDataDown;
}

bool isUplinkMType(MType type) {
    return type == MType::JoinRequest ||
           type == MType::UnconfirmedDataUp ||
           type == MType::ConfirmedDataUp ||
           type == MType::RejoinRequest;
}

bool isDownlinkDataMType(MType type) {
    return type == MType::UnconfirmedDataDown ||
           type == MType::ConfirmedDataDown;
}

Mhdr Mhdr::parse(uint8_t byte) {
    Mhdr header{};
    header.raw = byte;
    header.mtype = static_cast<MType>((byte >> 5) & 0x07u);
    header.rfu = static_cast<uint8_t>((byte >> 2) & 0x07u);
    header.major = static_cast<uint8_t>(byte & 0x03u);
    return header;
}

FCtrl FCtrl::parse(uint8_t byte) {
    FCtrl control{};
    control.raw = byte;
    control.foptsLen = static_cast<uint8_t>(byte & 0x0Fu);
    control.ack = (byte & 0x10u) != 0;
    control.adrAckReq = (byte & 0x20u) != 0;
    control.adr = (byte & 0x40u) != 0;
    control.fDir = (byte & 0x80u) != 0;
    return control;
}

FrameParseResult parseDataFrame(const uint8_t* data, std::size_t length) {
    FrameParseResult result;
    if (data == nullptr || length < 12) {
        result.status = Status::FrameTooShort;  // MHDR + FHDR(7) + MIC(4)
        return result;
    }

    ParsedFrame& frame = result.frame;
    frame.buffer = data;
    frame.length = length;
    frame.mhdr = Mhdr::parse(data[0]);

    // LoRaWAN R1 (1.0.x and 1.1) always encodes Major = 0.
    if (frame.mhdr.major != 0) {
        result.status = Status::BadMhdr;
        return result;
    }
    if (!isDataMType(frame.mhdr.mtype)) {
        result.status = Status::BadMhdr;
        return result;
    }

    // FHDR fixed part: DevAddr(4) | FCtrl(1) | FCnt(2) at offsets 1..7.
    frame.fhdr.devAddr = loadLe32(data + 1);
    frame.fhdr.fctrl = FCtrl::parse(data[5]);
    frame.fhdr.fcnt16 = loadLe16(data + 6);

    const std::size_t foptsLen = frame.fhdr.fctrl.foptsLen;
    frame.fhdr.length = 7 + foptsLen;

    // Layout bounds: MHDR(1) + FHDR(7+fopts) + MIC(4) must fit.
    const std::size_t minLength = 1u + frame.fhdr.length + 4u;
    if (length < minLength) {
        result.status = Status::TruncatedFhdr;
        return result;
    }

    frame.fhdr.fopts = ByteView(data + 8, foptsLen);
    frame.micOffset = length - 4;
    frame.mic = ByteView(data + frame.micOffset, 4);
    frame.message = ByteView(data, frame.micOffset);
    frame.macPayload = ByteView(data + 1, frame.micOffset - 1);

    // Bytes between FHDR end and MIC: optional FPort + FRMPayload.
    const std::size_t fhdrEnd = 1u + frame.fhdr.length;
    const std::size_t tailLength = frame.micOffset - fhdrEnd;
    if (tailLength > 0) {
        frame.hasFPort = true;
        frame.fPort = data[fhdrEnd];
        if (tailLength > 1) {
            frame.frmPayload = ByteView(data + fhdrEnd + 1, tailLength - 1);
        }
    }

    // Direction in FCtrl must agree with the MType direction class. Only data
    // MTypes reach this parser; fDir=1 means downlink.
    const bool expectDownlink = isDownlinkDataMType(frame.mhdr.mtype);
    if (frame.fhdr.fctrl.fDir != expectDownlink) {
        result.status = Status::BadMhdr;
        return result;
    }

    result.status = Status::Ok;
    return result;
}

FrameParseResult parseDataFrame(ByteView frame) {
    return parseDataFrame(frame.data(), frame.size());
}

Status parseJoinFrameView(const uint8_t* data, std::size_t length,
                          MType expectedType, JoinFrameView& out) {
    if (data == nullptr || length < 5) {
        return Status::FrameTooShort;  // MHDR + MIC
    }
    out.mhdr = Mhdr::parse(data[0]);
    if (out.mhdr.major != 0 || out.mhdr.mtype != expectedType) {
        return Status::BadMhdr;
    }
    out.message = ByteView(data, length - 4);
    out.mic = ByteView(data + length - 4, 4);
    return Status::Ok;
}

Status parseJoinFrameView(ByteView frame, MType expectedType, JoinFrameView& out) {
    return parseJoinFrameView(frame.data(), frame.size(), expectedType, out);
}

}  // namespace lorawan11
