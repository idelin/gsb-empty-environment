#include "der.hpp"

#include <algorithm>
#include <array>
#include <cctype>
#include <limits>

namespace cmp::detail {
namespace {

bool fail(Error& error, ErrorCode code, std::string detail) {
    error.code = code;
    error.detail = std::move(detail);
    return false;
}

bool tagClassValid(std::uint8_t tagClass) {
    return tagClass <= 3;
}

bool parseTag(const ByteBuffer& data, std::size_t& position,
              std::size_t end, DerElement& element, Error& error) {
    if (position >= end) {
        return fail(error, ErrorCode::InvalidDer, "truncated DER tag");
    }

    std::uint8_t first = data[position++];
    element.tagClass = static_cast<std::uint8_t>(first >> 6);
    element.constructed = (first & 0x20U) != 0;
    element.tagNumber = first & 0x1FU;
    if (!tagClassValid(element.tagClass)) {
        return fail(error, ErrorCode::InvalidDer, "invalid DER tag class");
    }

    if (element.tagNumber == 0x1FU) {
        element.tagNumber = 0;
        std::uint32_t count = 0;
        bool firstChunk = true;
        while (true) {
            if (position >= end) {
                return fail(error, ErrorCode::InvalidDer, "truncated high-tag-number tag");
            }
            std::uint8_t byte = data[position++];
            if (firstChunk && (byte & 0x7FU) == 0) {
                return fail(error, ErrorCode::InvalidDer, "non-minimal high-tag-number tag");
            }
            if (element.tagNumber > (std::numeric_limits<std::uint32_t>::max() >> 7U)) {
                return fail(error, ErrorCode::InvalidDer, "high-tag-number overflow");
            }
            element.tagNumber = static_cast<std::uint32_t>((element.tagNumber << 7U) | (byte & 0x7FU));
            firstChunk = false;
            ++count;
            if ((byte & 0x80U) == 0) {
                break;
            }
            if (count > 5) {
                return fail(error, ErrorCode::InvalidDer, "high-tag-number too large");
            }
        }
    }

    if (element.tagClass == 0 && element.tagNumber == 0) {
        return fail(error, ErrorCode::InvalidDer, "end-of-contents is not valid DER");
    }
    return true;
}

bool parseLength(const ByteBuffer& data, std::size_t& position, std::size_t end,
                 std::size_t& length, Error& error) {
    if (position >= end) {
        return fail(error, ErrorCode::InvalidDer, "truncated DER length");
    }
    std::uint8_t first = data[position++];
    if (first == 0x80U) {
        return fail(error, ErrorCode::InvalidDer, "indefinite length is not valid DER");
    }
    if ((first & 0x80U) == 0) {
        length = first;
        return true;
    }

    std::size_t count = first & 0x7FU;
    if (count == 0 || count > sizeof(std::size_t)) {
        return fail(error, ErrorCode::InvalidDer, "invalid DER long-form length");
    }
    if (position + count > end) {
        return fail(error, ErrorCode::InvalidDer, "truncated DER long-form length");
    }
    if (data[position] == 0) {
        return fail(error, ErrorCode::InvalidDer, "non-minimal DER long-form length");
    }

    std::size_t value = 0;
    for (std::size_t i = 0; i < count; ++i) {
        std::uint8_t byte = data[position++];
        if (value > (std::numeric_limits<std::size_t>::max() >> 8U)) {
            return fail(error, ErrorCode::InvalidDer, "DER length overflow");
        }
        value = (value << 8U) | byte;
    }
    if (value < 128) {
        return fail(error, ErrorCode::InvalidDer, "non-minimal DER long-form length");
    }
    length = value;
    return true;
}

bool parseDecimal(const std::string& text, std::size_t begin, std::size_t length,
                  int& value) {
    if (length == 0 || begin + length > text.size()) {
        return false;
    }
    int parsed = 0;
    for (std::size_t i = begin; i < begin + length; ++i) {
        char c = text[i];
        if (c < '0' || c > '9') {
            return false;
        }
        parsed = parsed * 10 + (c - '0');
    }
    value = parsed;
    return true;
}

std::int64_t daysFromCivil(int year, unsigned month, unsigned day) {
    year -= month <= 2;
    const std::int64_t era = (year >= 0 ? year : year - 399) / 400;
    const unsigned yoe = static_cast<unsigned>(year - era * 400);
    const unsigned doy = (153U * (month + (month > 2 ? static_cast<unsigned>(-3) : 9U)) + 2U) / 5U
                       + day - 1U;
    const unsigned doe = yoe * 365U + yoe / 4U - yoe / 100U + doy;
    return era * 146097 + static_cast<std::int64_t>(doe) - 719468;
}

bool leapYear(int year) {
    return (year % 4 == 0 && year % 100 != 0) || year % 400 == 0;
}

unsigned daysInMonth(int year, unsigned month) {
    static const unsigned days[] = {31, 28, 31, 30, 31, 30, 31, 31, 30, 31, 30, 31};
    if (month == 2 && leapYear(year)) {
        return 29;
    }
    return days[month - 1];
}

} // namespace

DerReader::DerReader(const ByteBuffer& data, std::size_t begin, std::size_t end)
    : data_(&data), position_(begin), end_(end) {}

bool DerReader::next(DerElement& element, Error& error) {
    if (position_ >= end_) {
        return fail(error, ErrorCode::InvalidDer, "unexpected end of constructed value");
    }
    element.begin = position_;
    if (!parseTag(*data_, position_, end_, element, error)) {
        return false;
    }

    std::size_t length = 0;
    if (!parseLength(*data_, position_, end_, length, error)) {
        return false;
    }
    if (length > end_ - position_) {
        return fail(error, ErrorCode::InvalidDer, "DER value exceeds enclosing length");
    }
    element.valueBegin = position_;
    element.valueEnd = position_ + length;
    element.end = element.valueEnd;
    position_ = element.end;
    return true;
}

DerReader DerReader::childReader(const DerElement& element) const {
    return DerReader(*data_, element.valueBegin, element.valueEnd);
}

ByteBuffer DerReader::bytes(const DerElement& element) const {
    return toBytes(*data_, element);
}

ByteBuffer DerReader::valueBytes(const DerElement& element) const {
    return ByteBuffer(data_->begin() + static_cast<std::ptrdiff_t>(element.valueBegin),
                      data_->begin() + static_cast<std::ptrdiff_t>(element.valueEnd));
}

bool parseWholeElement(const ByteBuffer& data, DerElement& element, Error& error) {
    DerReader reader(data, 0, data.size());
    if (!reader.next(element, error)) {
        return false;
    }
    if (!reader.atEnd()) {
        return fail(error, ErrorCode::InvalidDer, "trailing bytes after top-level value");
    }
    return true;
}

bool parseChildren(const ByteBuffer& data, const DerElement& parent,
                   std::vector<DerElement>& children, Error& error) {
    children.clear();
    if (!parent.constructed) {
        return fail(error, ErrorCode::InvalidDer, "primitive value has no children");
    }
    DerReader reader(data, parent.valueBegin, parent.valueEnd);
    while (!reader.atEnd()) {
        DerElement child;
        if (!reader.next(child, error)) {
            return false;
        }
        children.push_back(child);
    }
    return true;
}

bool expectUniversal(const DerElement& element, std::uint32_t tag,
                     bool constructed, Error& error, const char* what) {
    if (!element.isUniversal(tag) || element.constructed != constructed) {
        return fail(error, ErrorCode::InvalidMessageEncoding, std::string("expected ") + what);
    }
    return true;
}

bool expectContext(const DerElement& element, std::uint32_t tag,
                   bool constructed, Error& error, const char* what) {
    if (!element.isContext(tag) || element.constructed != constructed) {
        return fail(error, ErrorCode::InvalidMessageEncoding, std::string("expected ") + what);
    }
    return true;
}

bool parseInteger(const ByteBuffer& data, const DerElement& element,
                  std::int64_t& value, Error& error) {
    if (!element.isUniversal(2) || element.constructed) {
        return fail(error, ErrorCode::InvalidMessageEncoding, "expected INTEGER");
    }
    std::size_t length = element.valueEnd - element.valueBegin;
    if (length == 0) {
        return fail(error, ErrorCode::InvalidDer, "empty INTEGER");
    }
    if (length > 9) {
        return fail(error, ErrorCode::InvalidDer, "INTEGER does not fit in 64 bits");
    }

    const std::uint8_t* bytes = data.data() + element.valueBegin;
    bool negative = (bytes[0] & 0x80U) != 0;
    if (length > 1) {
        if (bytes[0] == 0x00U && (bytes[1] & 0x80U) == 0) {
            return fail(error, ErrorCode::InvalidDer, "non-minimal positive INTEGER");
        }
        if (bytes[0] == 0xFFU && (bytes[1] & 0x80U) != 0) {
            return fail(error, ErrorCode::InvalidDer, "non-minimal negative INTEGER");
        }
    }
    if (length == 9 && negative) {
        return fail(error, ErrorCode::InvalidDer, "negative INTEGER does not fit in 64 bits");
    }

    std::uint64_t parsed = negative ? std::numeric_limits<std::uint64_t>::max() : 0U;
    for (std::size_t i = 0; i < length; ++i) {
        parsed = (parsed << 8U) | bytes[i];
    }
    if (negative) {
        std::uint64_t magnitude = (~parsed) + 1U;
        if (magnitude == (std::uint64_t{1} << 63U)) {
            value = std::numeric_limits<std::int64_t>::min();
        } else {
            value = -static_cast<std::int64_t>(magnitude);
        }
    } else {
        if (parsed > static_cast<std::uint64_t>(std::numeric_limits<std::int64_t>::max())) {
            return fail(error, ErrorCode::InvalidDer,
                        "positive INTEGER does not fit in 64 bits");
        }
        value = static_cast<std::int64_t>(parsed);
    }
    return true;
}

bool parseNonNegativeInteger(const ByteBuffer& data, const DerElement& element,
                             std::uint64_t& value, Error& error) {
    std::int64_t signedValue = 0;
    if (!parseInteger(data, element, signedValue, error)) {
        return false;
    }
    if (signedValue < 0) {
        return fail(error, ErrorCode::InvalidDer, "expected non-negative INTEGER");
    }
    value = static_cast<std::uint64_t>(signedValue);
    return true;
}

bool parseBoolean(const ByteBuffer& data, const DerElement& element,
                  bool& value, Error& error) {
    if (!element.isUniversal(1) || element.constructed ||
        element.valueEnd - element.valueBegin != 1) {
        return fail(error, ErrorCode::InvalidMessageEncoding, "expected one-octet BOOLEAN");
    }
    std::uint8_t byte = data[element.valueBegin];
    if (byte != 0x00U && byte != 0xFFU) {
        return fail(error, ErrorCode::InvalidDer, "DER BOOLEAN must be 0x00 or 0xff");
    }
    value = byte == 0xFFU;
    return true;
}

bool parseNull(const ByteBuffer& data, const DerElement& element, Error& error) {
    (void)data;
    if (!element.isUniversal(5) || element.constructed ||
        element.valueEnd != element.valueBegin) {
        return fail(error, ErrorCode::InvalidMessageEncoding, "expected NULL");
    }
    return true;
}

bool parseOctetString(const ByteBuffer& data, const DerElement& element,
                      ByteBuffer& value, Error& error) {
    if (!element.isUniversal(4) || element.constructed) {
        return fail(error, ErrorCode::InvalidMessageEncoding, "expected primitive OCTET STRING");
    }
    value.assign(data.begin() + static_cast<std::ptrdiff_t>(element.valueBegin),
                 data.begin() + static_cast<std::ptrdiff_t>(element.valueEnd));
    return true;
}

bool parseBitString(const ByteBuffer& data, const DerElement& element,
                    ByteBuffer& value, Error& error) {
    if (!element.isUniversal(3) || element.constructed) {
        return fail(error, ErrorCode::InvalidMessageEncoding, "expected primitive BIT STRING");
    }
    std::size_t length = element.valueEnd - element.valueBegin;
    if (length == 0) {
        return fail(error, ErrorCode::InvalidDer, "empty BIT STRING");
    }
    std::uint8_t unused = data[element.valueBegin];
    if (unused > 7 || (length == 1 && unused != 0)) {
        return fail(error, ErrorCode::InvalidDer, "invalid BIT STRING unused-bit count");
    }
    if (unused != 0) {
        return fail(error, ErrorCode::InvalidDer,
                    "CMP PKIProtection BIT STRING must have no unused bits");
    }
    value.assign(data.begin() + static_cast<std::ptrdiff_t>(element.valueBegin + 1),
                 data.begin() + static_cast<std::ptrdiff_t>(element.valueEnd));
    return true;
}

bool parseOid(const ByteBuffer& data, const DerElement& element,
              std::string& oid, Error& error) {
    if (!element.isUniversal(6) || element.constructed) {
        return fail(error, ErrorCode::InvalidMessageEncoding, "expected OBJECT IDENTIFIER");
    }
    std::size_t length = element.valueEnd - element.valueBegin;
    if (length == 0) {
        return fail(error, ErrorCode::InvalidDer, "empty OBJECT IDENTIFIER");
    }

    std::size_t position = element.valueBegin;
    bool firstChunk = true;
    bool haveFirst = false;
    std::string result;
    std::uint64_t component = 0;

    while (position < element.valueEnd) {
        std::uint8_t byte = data[position++];
        if (firstChunk && (byte & 0x80U) != 0 && (byte & 0x7FU) == 0) {
            return fail(error, ErrorCode::InvalidDer, "non-minimal OID component");
        }
        if (component > (std::numeric_limits<std::uint64_t>::max() >> 7U)) {
            return fail(error, ErrorCode::InvalidDer, "OID component overflow");
        }
        component = (component << 7U) | (byte & 0x7FU);
        firstChunk = false;
        if ((byte & 0x80U) != 0) {
            continue;
        }

        if (!haveFirst) {
            haveFirst = true;
            std::uint64_t arc0 = 0;
            std::uint64_t arc1 = 0;
            if (component < 40) {
                arc0 = 0;
                arc1 = component;
            } else if (component < 80) {
                arc0 = 1;
                arc1 = component - 40;
            } else {
                arc0 = 2;
                arc1 = component - 80;
            }
            result = std::to_string(arc0) + "." + std::to_string(arc1);
        } else {
            result += "." + std::to_string(component);
        }
        component = 0;
        firstChunk = true;
    }

    if (!haveFirst || !firstChunk) {
        return fail(error, ErrorCode::InvalidDer, "truncated OBJECT IDENTIFIER component");
    }
    oid = std::move(result);
    return true;
}

bool parseGeneralizedTime(const ByteBuffer& data, const DerElement& element,
                          std::int64_t& epochSeconds, Error& error) {
    if (!element.isUniversal(24) || element.constructed) {
        return fail(error, ErrorCode::InvalidMessageEncoding, "expected GeneralizedTime");
    }
    std::string text(data.begin() + static_cast<std::ptrdiff_t>(element.valueBegin),
                     data.begin() + static_cast<std::ptrdiff_t>(element.valueEnd));
    if (text.size() < 15) {
        return fail(error, ErrorCode::InvalidMessageTime, "GeneralizedTime is too short");
    }

    int year = 0, month = 0, day = 0, hour = 0, minute = 0, second = 0;
    if (!parseDecimal(text, 0, 4, year) ||
        !parseDecimal(text, 4, 2, month) ||
        !parseDecimal(text, 6, 2, day) ||
        !parseDecimal(text, 8, 2, hour) ||
        !parseDecimal(text, 10, 2, minute) ||
        !parseDecimal(text, 12, 2, second)) {
        return fail(error, ErrorCode::InvalidMessageTime, "invalid GeneralizedTime digits");
    }
    if (month < 1 || month > 12 || day < 1 ||
        static_cast<unsigned>(day) > daysInMonth(year, static_cast<unsigned>(month)) ||
        hour > 23 || minute > 59 || second > 59) {
        return fail(error, ErrorCode::InvalidMessageTime, "GeneralizedTime field out of range");
    }

    std::size_t position = 14;
    std::int64_t fractionSeconds = 0;
    if (position < text.size() && text[position] == '.') {
        ++position;
        std::size_t fractionBegin = position;
        while (position < text.size() && std::isdigit(static_cast<unsigned char>(text[position]))) {
            ++position;
        }
        if (position == fractionBegin) {
            return fail(error, ErrorCode::InvalidMessageTime, "empty GeneralizedTime fraction");
        }
        std::string fraction = text.substr(fractionBegin, std::min<std::size_t>(6, position - fractionBegin));
        while (fraction.size() < 6) {
            fraction.push_back('0');
        }
        int micros = 0;
        for (char c : fraction) {
            micros = micros * 10 + (c - '0');
        }
        fractionSeconds = micros / 1000000;
    }

    int offsetSeconds = 0;
    bool haveZone = false;
    if (position < text.size()) {
        char zone = text[position++];
        if (zone == 'Z') {
            haveZone = true;
        } else if (zone == '+' || zone == '-') {
            if (position + 4 != text.size()) {
                return fail(error, ErrorCode::InvalidMessageTime, "invalid GeneralizedTime offset");
            }
            int offsetHour = 0, offsetMinute = 0;
            if (!parseDecimal(text, position, 2, offsetHour) ||
                !parseDecimal(text, position + 2, 2, offsetMinute) ||
                offsetHour > 23 || offsetMinute > 59) {
                return fail(error, ErrorCode::InvalidMessageTime, "invalid GeneralizedTime offset");
            }
            offsetSeconds = (offsetHour * 60 + offsetMinute) * 60;
            if (zone == '-') {
                offsetSeconds = -offsetSeconds;
            }
            position += 4;
            haveZone = true;
        }
    }
    if (!haveZone || position != text.size()) {
        return fail(error, ErrorCode::InvalidMessageTime, "GeneralizedTime must end with Z or an offset");
    }

    std::int64_t days = daysFromCivil(year, static_cast<unsigned>(month), static_cast<unsigned>(day));
    std::int64_t seconds = days * 86400 + hour * 3600 + minute * 60 + second - offsetSeconds + fractionSeconds;
    epochSeconds = seconds;
    return true;
}

bool parseAlgorithmIdentifier(const ByteBuffer& data, const DerElement& element,
                              AlgorithmIdentifier& value, Error& error) {
    if (!element.isUniversal(16) || !element.constructed) {
        return fail(error, ErrorCode::InvalidAlgorithmIdentifier,
                    "AlgorithmIdentifier must be a SEQUENCE");
    }
    std::vector<DerElement> children;
    if (!parseChildren(data, element, children, error)) {
        return false;
    }
    if (children.size() < 1 || children.size() > 2) {
        return fail(error, ErrorCode::InvalidAlgorithmIdentifier,
                    "AlgorithmIdentifier must contain an OID and optional parameters");
    }
    if (!parseOid(data, children[0], value.oid, error)) {
        return false;
    }
    value.parameters.clear();
    if (children.size() == 2) {
        value.parameters = toBytes(data, children[1]);
        if (value.parameters.empty()) {
            return fail(error, ErrorCode::InvalidAlgorithmIdentifier,
                        "empty AlgorithmIdentifier parameters");
        }
    }
    return true;
}

ByteBuffer toBytes(const ByteBuffer& data, const DerElement& element) {
    return ByteBuffer(data.begin() + static_cast<std::ptrdiff_t>(element.begin),
                      data.begin() + static_cast<std::ptrdiff_t>(element.end));
}

} // namespace cmp::detail
