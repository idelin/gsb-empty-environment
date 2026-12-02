#include "gsb/pkinit/der.hpp"

#include <algorithm>
#include <cctype>
#include <cstring>
#include <cstdio>
#include <limits>

namespace gsb::pkinit::der {

ByteView ByteView::subspan(std::size_t offset, std::size_t count) const {
    if (offset > size_ || count > size_ - offset) {
        throw DerError("DER ByteView subspan out of range");
    }
    return ByteView(data_ + offset, count);
}

bool Tag::matches(std::uint8_t expectedRaw) const {
    const std::uint8_t expectedClass = static_cast<std::uint8_t>((expectedRaw >> 6) & 0x03U);
    const bool expectedConstructed = (expectedRaw & 0x20U) != 0;
    const std::uint32_t expectedNumber =
        static_cast<std::uint32_t>(expectedRaw & 0x1FU);
    if (highForm || expectedNumber == 0x1FU) {
        return klass == expectedClass && constructed == expectedConstructed &&
               number == (expectedNumber == 0x1FU ? number : expectedNumber);
    }
    return raw == expectedRaw;
}

std::string Tag::describe() const {
    char buffer[64];
    std::snprintf(buffer, sizeof(buffer), "tag 0x%02X (class=%u constructed=%d number=%u)",
                  static_cast<unsigned>(raw), static_cast<unsigned>(klass),
                  constructed ? 1 : 0, static_cast<unsigned>(number));
    return std::string(buffer);
}

std::uint8_t Reader::readByte() {
    if (position_ >= buffer_.size()) {
        throw DerError("DER read past end of buffer");
    }
    return buffer_[position_++];
}

Tag Reader::readTag() {
    const std::uint8_t first = readByte();
    Tag tag;
    tag.raw = first;
    tag.klass = static_cast<std::uint8_t>((first >> 6) & 0x03U);
    tag.constructed = (first & 0x20U) != 0;
    if ((first & 0x1FU) == 0x1FU) {
        tag.highForm = true;
        std::uint32_t number = 0;
        int groups = 0;
        std::uint8_t byte = 0;
        do {
            byte = readByte();
            if (groups >= 5) {
                throw DerError("DER high-tag-number form too long");
            }
            number = (number << 7) | static_cast<std::uint32_t>(byte & 0x7FU);
            if (number > std::numeric_limits<std::uint32_t>::max()) {
                throw DerError("DER tag number overflow");
            }
            ++groups;
        } while ((byte & 0x80U) != 0);
        tag.number = number;
    } else {
        tag.number = static_cast<std::uint32_t>(first & 0x1FU);
    }
    return tag;
}

std::size_t Reader::readLength() {
    const std::uint8_t first = readByte();
    if (first < 0x80U) {
        return static_cast<std::size_t>(first);
    }
    const std::uint8_t count = static_cast<std::uint8_t>(first & 0x7FU);
    if (count == 0) {
        throw DerError("DER indefinite length encoding is not allowed");
    }
    if (count > sizeof(std::uint64_t)) {
        throw DerError("DER length octet count too large");
    }
    std::uint64_t length = 0;
    for (std::uint8_t i = 0; i < count; ++i) {
        length = (length << 8) | static_cast<std::uint64_t>(readByte());
    }
    if (length < 0x80U) {
        throw DerError("DER length is not minimally encoded");
    }
    if (length > remaining()) {
        throw DerError("DER declared length exceeds remaining buffer");
    }
    return static_cast<std::size_t>(length);
}

Tlv Reader::readTlv() {
    const std::size_t start = position_;
    Tag tag = readTag();
    const std::size_t contentLength = readLength();
    ByteView content = take(contentLength);
    Tlv tlv;
    tlv.tag = tag;
    tlv.content = content;
    tlv.totalLength = position_ - start;
    return tlv;
}

Tlv Reader::expectTlv(std::uint8_t expectedRaw) {
    Tlv tlv = readTlv();
    if (!tlv.tag.matches(expectedRaw)) {
        throw DerError(std::string("expected DER tag ") +
                       Tag{expectedRaw, static_cast<std::uint32_t>(expectedRaw & 0x1FU),
                           static_cast<std::uint8_t>((expectedRaw >> 6) & 0x03U),
                           (expectedRaw & 0x20U) != 0, false}
                           .describe() +
                       " but got " + tlv.tag.describe());
    }
    return tlv;
}

Reader Reader::enter(std::uint8_t expectedRaw) {
    Tlv tlv = expectTlv(expectedRaw);
    return Reader(tlv.content);
}

ByteView Reader::expectContent(std::uint8_t expectedRaw) {
    return expectTlv(expectedRaw).content;
}

ByteView Reader::take(std::size_t count) {
    if (count > remaining()) {
        throw DerError("DER take exceeds remaining buffer");
    }
    ByteView result(buffer_.data() + position_, count);
    position_ += count;
    return result;
}

void Reader::requireExhausted(const char* context) {
    if (!eof()) {
        throw DerError(std::string("DER structure has trailing bytes: ") + context +
                       " (offset " + std::to_string(position_) + ")");
    }
}

std::int64_t Reader::decodeInteger(ByteView content) {
    if (content.empty()) {
        throw DerError("DER INTEGER has empty content");
    }
    if (content.size() > 8) {
        throw DerError("DER INTEGER too large for int64");
    }
    std::uint64_t value = 0;
    for (std::size_t i = 0; i < content.size(); ++i) {
        value = (value << 8) | static_cast<std::uint64_t>(content[i]);
    }
    const bool negative = (content[0] & 0x80U) != 0;
    if (!negative) {
        if (value > static_cast<std::uint64_t>(std::numeric_limits<std::int64_t>::max())) {
            throw DerError("DER positive INTEGER overflows int64");
        }
        return static_cast<std::int64_t>(value);
    }
    // Two's complement: the n content bytes occupy the low n*8 bits of the
    // 64-bit pattern; set every higher bit to sign-extend a negative value.
    std::uint64_t bitPattern = value;
    if (content.size() < 8) {
        const std::uint64_t validBits = content.size() * 8U;
        const std::uint64_t lowMask = (std::uint64_t{1} << validBits) - 1U;
        bitPattern = value | ~lowMask;
    }
    std::int64_t result;
    static_assert(sizeof(result) == sizeof(bitPattern), "int64 size");
    std::memcpy(&result, &bitPattern, sizeof(result));
    return result;
}

namespace {

void appendLength(Bytes& output, std::size_t length) {
    if (length < 0x80U) {
        output.push_back(static_cast<std::uint8_t>(length));
        return;
    }
    std::uint8_t octets[sizeof(std::size_t)] = {};
    int count = 0;
    std::size_t value = length;
    while (value > 0) {
        octets[count++] = static_cast<std::uint8_t>(value & 0xFFU);
        value >>= 8;
    }
    output.push_back(static_cast<std::uint8_t>(0x80U | static_cast<unsigned>(count)));
    for (int i = count - 1; i >= 0; --i) {
        output.push_back(octets[static_cast<std::size_t>(i)]);
    }
}

Bytes withHeader(std::uint8_t tag, const Bytes& content) {
    Bytes output;
    output.reserve(content.size() + 12U);
    output.push_back(tag);
    appendLength(output, content.size());
    output.insert(output.end(), content.begin(), content.end());
    return output;
}

}  // namespace

Bytes encodeTlv(std::uint8_t tag, ByteView content) {
    return withHeader(tag, Bytes(content.begin(), content.end()));
}

Bytes encodeTlv(std::uint8_t tag, const Bytes& content) {
    return withHeader(tag, content);
}

Bytes encodeSequence(const std::vector<Bytes>& items) {
    Bytes content;
    std::size_t total = 0;
    for (const Bytes& item : items) {
        total += item.size();
    }
    content.reserve(total);
    for (const Bytes& item : items) {
        content.insert(content.end(), item.begin(), item.end());
    }
    return encodeTlv(0x30U, content);
}

Bytes encodeSet(const std::vector<Bytes>& items) {
    Bytes content;
    for (const Bytes& item : items) {
        content.insert(content.end(), item.begin(), item.end());
    }
    return encodeTlv(0x31U, content);
}

Bytes encodeInteger(std::uint64_t value) {
    Bytes content;
    if (value == 0) {
        content.push_back(0);
    } else {
        while (value > 0) {
            content.insert(content.begin(), static_cast<std::uint8_t>(value & 0xFFU));
            value >>= 8;
        }
        if ((content[0] & 0x80U) != 0) {
            content.insert(content.begin(), 0);
        }
    }
    return encodeTlv(0x02U, content);
}

Bytes encodeSignedInteger(std::int64_t value) {
    if (value >= 0) {
        return encodeInteger(static_cast<std::uint64_t>(value));
    }
    const std::uint64_t bits = static_cast<std::uint64_t>(value);
    Bytes content;
    for (int i = 7; i >= 0; --i) {
        content.push_back(static_cast<std::uint8_t>((bits >> (i * 8)) & 0xFFU));
    }
    while (content.size() > 1 && content.front() == 0xFFU && (content[1] & 0x80U) != 0) {
        content.erase(content.begin());
    }
    return encodeTlv(0x02U, content);
}

Bytes encodeBoolean(bool value) {
    return encodeTlv(0x01U, Bytes{static_cast<std::uint8_t>(value ? 0xFFU : 0x00U)});
}

Bytes encodeNull() {
    return Bytes{0x05U, 0x00U};
}

Bytes encodeOctetString(ByteView content) {
    return encodeTlv(0x04U, content);
}

Bytes encodeOctetString(const Bytes& content) {
    return encodeTlv(0x04U, content);
}

Bytes encodeUtf8String(const std::string& value) {
    return encodeTlv(0x0CU, Bytes(value.begin(), value.end()));
}

Bytes encodePrintableString(const std::string& value) {
    return encodeTlv(0x13U, Bytes(value.begin(), value.end()));
}

Bytes encodeIa5String(const std::string& value) {
    return encodeTlv(0x16U, Bytes(value.begin(), value.end()));
}

Bytes encodeGeneralString(const std::string& value) {
    return encodeTlv(0x1BU, Bytes(value.begin(), value.end()));
}

Bytes encodeUtcTime(const std::string& value) {
    return encodeTlv(0x17U, Bytes(value.begin(), value.end()));
}

Bytes encodeGeneralizedTime(const std::string& value) {
    return encodeTlv(0x18U, Bytes(value.begin(), value.end()));
}

Bytes encodeBitString(const Bytes& data, std::uint8_t unusedBits) {
    Bytes content;
    content.reserve(data.size() + 1);
    content.push_back(unusedBits);
    content.insert(content.end(), data.begin(), data.end());
    return encodeTlv(0x03U, content);
}

Bytes encodeOidContent(const std::vector<std::uint32_t>& arcs) {
    if (arcs.size() < 2 || arcs[0] > 2) {
        throw DerError("invalid OID arcs");
    }
    Bytes content;
    const std::uint32_t first = arcs[0] * 40U + arcs[1];
    if (first > 0xFFU) {
        throw DerError("OID first arcs do not fit one byte");
    }
    content.push_back(static_cast<std::uint8_t>(first));
    for (std::size_t i = 2; i < arcs.size(); ++i) {
        std::uint32_t value = arcs[i];
        std::uint8_t groups[5] = {};
        int count = 0;
        groups[count++] = static_cast<std::uint8_t>(value & 0x7FU);
        value >>= 7;
        while (value > 0) {
            groups[count++] = static_cast<std::uint8_t>((value & 0x7FU) | 0x80U);
            value >>= 7;
        }
        for (int g = count - 1; g >= 0; --g) {
            content.push_back(groups[static_cast<std::size_t>(g)]);
        }
    }
    return content;
}

std::int64_t civilToEpoch(int year, int month, int day,
                          int hour, int minute, int second) {
    if (month < 1 || month > 12 || day < 1 || day > 31 ||
        hour < 0 || hour > 23 || minute < 0 || minute > 59 ||
        second < 0 || second > 60) {
        throw DerError("invalid civil date/time component");
    }
    int y = year;
    if (month <= 2) {
        --y;
    }
    const int era = (y >= 0 ? y : y - 399) / 400;
    const int yearOfEra = y - era * 400;
    const int adjustedMonth = month + (month > 2 ? -3 : 9);
    const int dayOfYear = (153 * adjustedMonth + 2) / 5 + day - 1;
    const int dayOfEra = yearOfEra * 365 + yearOfEra / 4 - yearOfEra / 100 + dayOfYear;
    const std::int64_t days = static_cast<std::int64_t>(era) * 146097 + dayOfEra - 719468;
    return days * 86400 + hour * 3600 + minute * 60 + second;
}

namespace {

int twoDigit(const std::string& text, std::size_t offset) {
    if (offset + 2 > text.size() ||
        !std::isdigit(static_cast<unsigned char>(text[offset])) ||
        !std::isdigit(static_cast<unsigned char>(text[offset + 1]))) {
        throw DerError("invalid DER time digits");
    }
    return (text[offset] - '0') * 10 + (text[offset + 1] - '0');
}

}  // namespace

std::int64_t parseX509Time(ByteView content, std::uint8_t tag) {
    const std::string text(reinterpret_cast<const char*>(content.data()), content.size());
    if (tag == 0x17U) {  // UTCTime: YYMMDDHHMMSSZ
        if (text.size() != 13 || text.back() != 'Z') {
            throw DerError("invalid UTCTime encoding");
        }
        const int yy = twoDigit(text, 0);
        const int year = yy >= 50 ? 1900 + yy : 2000 + yy;
        const int month = twoDigit(text, 2);
        const int day = twoDigit(text, 4);
        const int hour = twoDigit(text, 6);
        const int minute = twoDigit(text, 8);
        const int second = twoDigit(text, 10);
        return civilToEpoch(year, month, day, hour, minute, second);
    }
    if (tag == 0x18U) {  // GeneralizedTime: YYYYMMDDHHMMSSZ
        if (text.size() != 15 || text.back() != 'Z') {
            throw DerError("invalid GeneralizedTime encoding");
        }
        int year = 0;
        for (std::size_t i = 0; i < 4; ++i) {
            if (!std::isdigit(static_cast<unsigned char>(text[i]))) {
                throw DerError("invalid GeneralizedTime year");
            }
            year = year * 10 + (text[i] - '0');
        }
        const int month = twoDigit(text, 4);
        const int day = twoDigit(text, 6);
        const int hour = twoDigit(text, 8);
        const int minute = twoDigit(text, 10);
        const int second = twoDigit(text, 12);
        return civilToEpoch(year, month, day, hour, minute, second);
    }
    throw DerError("unsupported X.509 time tag");
}

bool isStringTag(std::uint8_t tag) {
    return tag == 0x0CU ||  // UTF8String
           tag == 0x12U ||  // NumericString
           tag == 0x13U ||  // PrintableString
           tag == 0x16U ||  // IA5String
           tag == 0x1BU ||  // GeneralString
           tag == 0x1EU;    // BMPString (handled as best-effort)
}

std::string decodeTextString(ByteView content, std::uint8_t tag) {
    if (tag == 0x1EU) {
        // BMPString is UCS-2 big-endian; convert the ASCII subset we need.
        std::string result;
        if (content.size() % 2 != 0) {
            throw DerError("invalid BMPString length");
        }
        for (std::size_t i = 0; i + 1 < content.size(); i += 2) {
            const std::uint16_t code =
                static_cast<std::uint16_t>((static_cast<std::uint16_t>(content[i]) << 8) |
                                          content[i + 1]);
            if (code < 0x80U) {
                result.push_back(static_cast<char>(code));
            } else {
                // Not expected for UPN/principal strings; emit replacement.
                result.append("\xEF\xBF\xBD");
            }
        }
        return result;
    }
    if (!isStringTag(tag)) {
        throw DerError("tag is not a DER string type");
    }
    return std::string(reinterpret_cast<const char*>(content.data()), content.size());
}

}  // namespace gsb::pkinit::der
