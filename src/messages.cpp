#include "pkmv2/messages.hpp"

#include "pkmv2/ccm.hpp"

#include <cstring>

namespace pkmv2 {

namespace {

class Writer {
public:
    void u8(std::uint8_t value) { output_.push_back(value); }

    void u16(std::uint16_t value) {
        Byte bytes[2];
        storeBe16(bytes, value);
        append(bytes, sizeof(bytes));
    }

    void u32(std::uint32_t value) {
        Byte bytes[4];
        storeBe32(bytes, value);
        append(bytes, sizeof(bytes));
    }

    void u64(std::uint64_t value) {
        Byte bytes[8];
        storeBe64(bytes, value);
        append(bytes, sizeof(bytes));
    }

    void raw(const Byte* data, std::size_t size) {
        append(data, size);
    }

    void bytesWithU16Length(const Bytes& value) {
        u16(static_cast<std::uint16_t>(value.size()));
        append(value.data(), value.size());
    }

    void bytesWithU32Length(const Bytes& value) {
        u32(static_cast<std::uint32_t>(value.size()));
        append(value.data(), value.size());
    }

    const Bytes& data() const { return output_; }
    Bytes take() { return std::move(output_); }

private:
    void append(const Byte* data, std::size_t size) {
        if (data != nullptr && size != 0) {
            output_.insert(output_.end(), data, data + size);
        }
    }

    Bytes output_;
};

class Reader {
public:
    Reader(const Byte* data, std::size_t size) : data_(data), size_(size) {}

    bool u8(std::uint8_t& value) {
        if (remaining() < 1) return false;
        value = data_[pos_++];
        return true;
    }

    bool u16(std::uint16_t& value) {
        if (remaining() < 2) return false;
        value = loadBe16(data_ + pos_);
        pos_ += 2;
        return true;
    }

    bool u32(std::uint32_t& value) {
        if (remaining() < 4) return false;
        value = loadBe32(data_ + pos_);
        pos_ += 4;
        return true;
    }

    bool u64(std::uint64_t& value) {
        if (remaining() < 8) return false;
        value = loadBe64(data_ + pos_);
        pos_ += 8;
        return true;
    }

    template <std::size_t N>
    bool fixed(FixedBytes<N>& value) {
        if (remaining() < N) return false;
        std::memcpy(value.data(), data_ + pos_, N);
        pos_ += N;
        return true;
    }

    bool bytes(std::size_t length, Bytes& value) {
        if (length > remaining()) return false;
        value.assign(data_ + pos_, data_ + pos_ + length);
        pos_ += length;
        return true;
    }

    std::size_t remaining() const { return size_ - pos_; }

private:
    const Byte* data_;
    std::size_t size_;
    std::size_t pos_ = 0;
};

void writeAuthenticatedFields(Writer& writer, const ControlMessage& message) {
    writer.u8(static_cast<std::uint8_t>(message.type));
    writer.u16(message.said);
    writer.bytesWithU16Length(message.akId);
    writer.raw(message.bsRandom.data(), message.bsRandom.size());
    writer.raw(message.msRandom.data(), message.msRandom.size());
    writer.u8(static_cast<std::uint8_t>(message.suite));
    writer.u8(message.eks);
    writer.u32(message.sequence);
    writer.u16(static_cast<std::uint16_t>(message.teks.size()));

    for (const TekOffer& offer : message.teks) {
        writer.u8(offer.eks);
        writer.u64(offer.lifetimeMillis);
        writer.raw(offer.wrapNonce.data(), offer.wrapNonce.size());
        writer.bytesWithU32Length(offer.wrappedKey);
    }
}

bool isValidControlType(std::uint8_t value) {
    return value >= static_cast<std::uint8_t>(ControlType::SaTekChallenge) &&
           value <= static_cast<std::uint8_t>(ControlType::KeyReply);
}

}  // namespace

const char* toString(Role role) {
    return role == Role::Ms ? "MS" : "BS";
}

const char* toString(Suite suite) {
    return suite == Suite::AesCcm128 ? "AES-128-CCM" : "unknown-suite";
}

const char* toString(ControlType type) {
    switch (type) {
        case ControlType::SaTekChallenge: return "SA-TEK-Challenge";
        case ControlType::SaTekRequest: return "SA-TEK-Request";
        case ControlType::SaTekResponse: return "SA-TEK-Response";
        case ControlType::KeyRequest: return "Key-Request";
        case ControlType::KeyReply: return "Key-Reply";
    }
    return "Unknown";
}

const char* toString(Direction direction) {
    return direction == Direction::Uplink ? "uplink" : "downlink";
}

Bytes encodeControlFields(const ControlMessage& message) {
    Writer writer;
    writeAuthenticatedFields(writer, message);
    return writer.take();
}

Bytes buildControlMacInput(const ControlMessage& message) {
    Bytes input = makeBytes("PKMv2-CMAC-binding-v1");
    const Bytes fields = encodeControlFields(message);
    input.insert(input.end(), fields.begin(), fields.end());
    return input;
}

Bytes encodeControlMessage(const ControlMessage& message) {
    Bytes wire = makeBytes("PKM2");
    wire.push_back(kControlVersion);
    const Bytes fields = encodeControlFields(message);
    wire.insert(wire.end(), fields.begin(), fields.end());
    wire.insert(wire.end(), message.mac.begin(), message.mac.end());
    return wire;
}

Status decodeControlMessage(const Bytes& wire, ControlMessage& message) {
    message = ControlMessage{};
    if (wire.size() < 4 + 1 + kCmacTagSize) {
        return Status(Error::MessageTooShort, "wire length=" + std::to_string(wire.size()));
    }
    if (std::memcmp(wire.data(), "PKM2", 4) != 0) {
        return Status(Error::BadMagic);
    }
    if (wire[4] != kControlVersion) {
        return Status(Error::BadVersion, "version=" + std::to_string(wire[4]));
    }

    Reader reader(wire.data() + 5, wire.size() - 5);
    std::uint8_t typeCode = 0;
    if (!reader.u8(typeCode) || !isValidControlType(typeCode)) {
        return Status(Error::UnknownControlType, "type=" + std::to_string(typeCode));
    }
    message.type = static_cast<ControlType>(typeCode);

    if (!reader.u16(message.said)) {
        return Status(Error::MessageTooShort);
    }

    std::uint16_t akIdLength = 0;
    if (!reader.u16(akIdLength) || akIdLength > 64U ||
        !reader.bytes(akIdLength, message.akId)) {
        return Status(Error::MessageTooShort, "bad AKID length");
    }

    if (!reader.fixed(message.bsRandom) || !reader.fixed(message.msRandom)) {
        return Status(Error::MessageTooShort);
    }

    std::uint8_t suiteCode = 0;
    if (!reader.u8(suiteCode)) {
        return Status(Error::MessageTooShort);
    }
    message.suite = static_cast<Suite>(suiteCode);

    if (!reader.u8(message.eks) || !reader.u32(message.sequence)) {
        return Status(Error::MessageTooShort);
    }

    std::uint16_t tekCount = 0;
    if (!reader.u16(tekCount) || tekCount > 8U) {
        return Status(Error::TekEncodingInvalid, "bad TEK count");
    }

    message.teks.reserve(tekCount);
    for (std::uint16_t i = 0; i < tekCount; ++i) {
        TekOffer offer;
        std::uint32_t wrappedLength = 0;
        if (!reader.u8(offer.eks) || !reader.u64(offer.lifetimeMillis) ||
            !reader.fixed(offer.wrapNonce) || !reader.u32(wrappedLength) ||
            wrappedLength > 4096U ||
            !reader.bytes(wrappedLength, offer.wrappedKey)) {
            return Status(Error::TekEncodingInvalid, "bad TEK offer");
        }
        message.teks.push_back(std::move(offer));
    }

    if (reader.remaining() != kCmacTagSize) {
        return Status(Error::MessageTooShort,
                      "remaining=" + std::to_string(reader.remaining()));
    }
    if (!reader.fixed(message.mac) || reader.remaining() != 0) {
        return Status(Error::TrailingBytes);
    }
    return Status();
}

std::uint32_t encodeWirePn(Direction direction, std::uint32_t sequencePn) {
    if (direction == Direction::Uplink) {
        return (sequencePn & ~kUplinkPnBit) | kUplinkPnBit;
    }
    return sequencePn & ~kUplinkPnBit;
}

std::uint32_t decodeWirePn(Direction direction, std::uint32_t wirePn) {
    if (direction == Direction::Uplink) {
        return wirePn ^ kUplinkPnBit;
    }
    return wirePn & ~kUplinkPnBit;
}

bool wirePnMatchesDirection(Direction direction, std::uint32_t wirePn) {
    if (direction == Direction::Uplink) {
        return (wirePn & kUplinkPnBit) != 0 &&
               (wirePn & ~kUplinkPnBit) >= 1U &&
               (wirePn & ~kUplinkPnBit) <= kPnHardLimit;
    }
    return (wirePn & kUplinkPnBit) == 0 && wirePn >= 1U &&
           wirePn <= kPnHardLimit;
}

Bytes buildDataAad(const DataFrame& frame, Suite suite) {
    Writer writer;
    writer.raw(makeBytes("PKMv2-DATA-AAD-v1").data(),
               makeBytes("PKMv2-DATA-AAD-v1").size());
    writer.u8(kControlVersion);
    writer.u8(static_cast<std::uint8_t>(suite));
    writer.u16(frame.said);
    writer.u8(static_cast<std::uint8_t>(frame.eks));
    writer.u8(static_cast<std::uint8_t>(frame.direction));
    writer.u32(frame.wirePn);
    writer.u32(static_cast<std::uint32_t>(frame.macHeaderAad.size()));
    writer.raw(frame.macHeaderAad.data(), frame.macHeaderAad.size());
    return writer.take();
}

FixedBytes<kCcmNonceLength> dataNonce(const DataFrame& frame) {
    return makeWiMaxCcmNonce(frame.said, frame.eks,
                             static_cast<std::uint8_t>(frame.direction),
                             frame.wirePn);
}

}  // namespace pkmv2
