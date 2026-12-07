#include "knxsecure/frame.hpp"

#include <algorithm>
#include <utility>

namespace knxsecure {
namespace {

std::uint16_t readBe16(const std::uint8_t* data) {
    return static_cast<std::uint16_t>((static_cast<std::uint16_t>(data[0]) << 8) |
                                      static_cast<std::uint16_t>(data[1]));
}

std::uint64_t readSequence(const std::uint8_t* data) {
    std::uint64_t value = 0;
    for (std::size_t i = 0; i < kSequenceBytes; ++i) {
        value = (value << 8) | data[i];
    }
    return value;
}

void writeSequence(std::uint64_t value, std::uint8_t* out) {
    for (std::size_t i = 0; i < kSequenceBytes; ++i) {
        out[kSequenceBytes - 1 - i] = static_cast<std::uint8_t>(value & 0xFF);
        value >>= 8;
    }
}

std::uint32_t readBe32(const std::uint8_t* data) {
    return (static_cast<std::uint32_t>(data[0]) << 24) |
           (static_cast<std::uint32_t>(data[1]) << 16) |
           (static_cast<std::uint32_t>(data[2]) << 8) |
           static_cast<std::uint32_t>(data[3]);
}

void writeBe32(std::uint32_t value, std::uint8_t* out) {
    out[0] = static_cast<std::uint8_t>((value >> 24) & 0xFF);
    out[1] = static_cast<std::uint8_t>((value >> 16) & 0xFF);
    out[2] = static_cast<std::uint8_t>((value >> 8) & 0xFF);
    out[3] = static_cast<std::uint8_t>(value & 0xFF);
}

}  // namespace

DestinationType ExtendedFrame::destinationType() const {
    return ((control2 & 0x80U) != 0U) ? DestinationType::Group
                                      : DestinationType::Individual;
}

std::uint8_t ExtendedFrame::hopCount() const {
    return static_cast<std::uint8_t>((control2 >> 4) & 0x07U);
}

std::uint8_t ExtendedFrame::extendedFrameFormat() const {
    return static_cast<std::uint8_t>(control2 & 0x0FU);
}

std::uint8_t computeTp1Checksum(const std::uint8_t* data, std::size_t size) {
    std::uint8_t checksum = 0;
    for (std::size_t i = 0; i < size; ++i) {
        checksum = static_cast<std::uint8_t>(checksum ^ data[i]);
    }
    return checksum;
}

Error parseExtendedFrame(const std::uint8_t* data, std::size_t size,
                         ExtendedFrame& out) {
    if (data == nullptr) {
        return Error::InvalidArgument;
    }
    // control1 + source + destination + control2 + minimum APDU + checksum
    if (size < 9) {
        return Error::TruncatedFrame;
    }
    if ((data[0] & 0x80U) != 0U) {
        return Error::NotExtendedFrame;
    }

    const std::uint8_t expectedChecksum = computeTp1Checksum(data, size - 1);
    if (expectedChecksum != data[size - 1]) {
        return Error::BadChecksum;
    }

    ExtendedFrame frame;
    frame.control1 = data[0];
    frame.source = readBe16(data + 1);
    frame.destination = readBe16(data + 3);
    frame.control2 = data[5];
    frame.apdu.assign(data + 6, data + size - 1);
    if (frame.apdu.size() < 2) {
        return Error::TruncatedFrame;
    }
    out = std::move(frame);
    return Error::Ok;
}

std::vector<std::uint8_t> serializeExtendedFrame(const ExtendedFrame& frame) {
    if (frame.apdu.size() < 2) {
        return {};
    }
    std::vector<std::uint8_t> out;
    out.reserve(7 + frame.apdu.size());
    out.push_back(frame.control1);
    out.push_back(static_cast<std::uint8_t>((frame.source >> 8) & 0xFF));
    out.push_back(static_cast<std::uint8_t>(frame.source & 0xFF));
    out.push_back(static_cast<std::uint8_t>((frame.destination >> 8) & 0xFF));
    out.push_back(static_cast<std::uint8_t>(frame.destination & 0xFF));
    out.push_back(frame.control2);
    out.insert(out.end(), frame.apdu.begin(), frame.apdu.end());
    out.push_back(computeTp1Checksum(out.data(), out.size()));
    return out;
}

Error parseSecureApdu(const std::uint8_t* data, std::size_t size, SecureApdu& out) {
    if (data == nullptr) {
        return Error::InvalidArgument;
    }
    // TPCI/APCI (2) + SCF (1) + SeqNo (6) + MAC (4)
    if (size < 13) {
        return Error::TruncatedFrame;
    }

    const std::uint16_t apci = static_cast<std::uint16_t>(
        ((static_cast<std::uint16_t>(data[0]) & 0x03U) << 8) |
        static_cast<std::uint16_t>(data[1]));
    if (apci != kSecureApci || data[1] != kSecureApciHigh) {
        return Error::NotSecureApci;
    }

    SecureApdu result;
    result.tpci = data[0];

    const Error scfError = SecurityControlField::parse(data[2], result.scf);
    if (scfError != Error::Ok) {
        return scfError;
    }

    result.sequence = readSequence(data + 3);
    result.body.assign(data + 9, data + size - 4);
    result.mac = readBe32(data + size - 4);
    out = std::move(result);
    return Error::Ok;
}

std::vector<std::uint8_t> serializeSecureApdu(const SecureApdu& apdu) {
    std::vector<std::uint8_t> out;
    out.reserve(13 + apdu.body.size());
    out.push_back(static_cast<std::uint8_t>(apdu.tpci | 0x03U));
    out.push_back(kSecureApciHigh);
    out.push_back(apdu.scf.raw());

    std::uint8_t seqBytes[kSequenceBytes]{};
    writeSequence(apdu.sequence, seqBytes);
    out.insert(out.end(), seqBytes, seqBytes + kSequenceBytes);
    out.insert(out.end(), apdu.body.begin(), apdu.body.end());

    std::uint8_t macBytes[4]{};
    writeBe32(apdu.mac, macBytes);
    out.insert(out.end(), macBytes, macBytes + 4);
    return out;
}

}  // namespace knxsecure
