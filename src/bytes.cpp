#include "ft_wlc/bytes.hpp"

#include <cctype>
#include <iomanip>
#include <sstream>

namespace ft_wlc {

ByteView ByteView::subspan(std::size_t offset, std::size_t length) const {
    if (offset > size_) offset = size_;
    if (offset + length > size_) length = size_ - offset;
    return ByteView(data_ + offset, length);
}

ByteView ByteView::subspan(std::size_t offset) const {
    return subspan(offset, size_ - (offset <= size_ ? offset : size_));
}

Bytes toBytes(ByteView view) {
    return Bytes(view.data(), view.data() + view.size());
}

Bytes concatBytes(std::initializer_list<ByteView> parts) {
    std::size_t total = 0;
    for (const ByteView& part : parts) total += part.size();
    Bytes result;
    result.reserve(total);
    for (const ByteView& part : parts) {
        result.insert(result.end(), part.begin(), part.end());
    }
    return result;
}

std::uint16_t loadLe16(const Byte* p) noexcept {
    return static_cast<std::uint16_t>(p[0] | (static_cast<std::uint16_t>(p[1]) << 8));
}

std::uint16_t loadBe16(const Byte* p) noexcept {
    return static_cast<std::uint16_t>((static_cast<std::uint16_t>(p[0]) << 8) | p[1]);
}

std::uint32_t loadLe32(const Byte* p) noexcept {
    return static_cast<std::uint32_t>(p[0]) |
           (static_cast<std::uint32_t>(p[1]) << 8) |
           (static_cast<std::uint32_t>(p[2]) << 16) |
           (static_cast<std::uint32_t>(p[3]) << 24);
}

void storeLe16(Byte* p, std::uint16_t value) noexcept {
    p[0] = static_cast<Byte>(value & 0xffU);
    p[1] = static_cast<Byte>((value >> 8) & 0xffU);
}

void storeBe16(Byte* p, std::uint16_t value) noexcept {
    p[0] = static_cast<Byte>((value >> 8) & 0xffU);
    p[1] = static_cast<Byte>(value & 0xffU);
}

void storeLe32(Byte* p, std::uint32_t value) noexcept {
    p[0] = static_cast<Byte>(value & 0xffU);
    p[1] = static_cast<Byte>((value >> 8) & 0xffU);
    p[2] = static_cast<Byte>((value >> 16) & 0xffU);
    p[3] = static_cast<Byte>((value >> 24) & 0xffU);
}

std::string hexEncode(ByteView data) {
    static const char digits[] = "0123456789abcdef";
    std::string result;
    result.resize(data.size() * 2);
    for (std::size_t i = 0; i < data.size(); ++i) {
        result[i * 2] = digits[data[i] >> 4];
        result[i * 2 + 1] = digits[data[i] & 0x0fU];
    }
    return result;
}

Bytes hexDecode(const std::string& text, bool* valid) {
    Bytes result;
    result.reserve(text.size() / 2);
    int high = -1;
    for (char raw : text) {
        if (raw == ':' || raw == '-' || raw == ' ' || raw == '\n' || raw == '\r') continue;
        int value;
        if (raw >= '0' && raw <= '9') value = raw - '0';
        else if (raw >= 'a' && raw <= 'f') value = raw - 'a' + 10;
        else if (raw >= 'A' && raw <= 'F') value = raw - 'A' + 10;
        else {
            if (valid) *valid = false;
            return {};
        }
        if (high < 0) {
            high = value;
        } else {
            result.push_back(static_cast<Byte>((high << 4) | value));
            high = -1;
        }
    }
    if (high >= 0) {
        if (valid) *valid = false;
        return {};
    }
    if (valid) *valid = true;
    return result;
}

bool constantTimeEqual(ByteView left, ByteView right) noexcept {
    if (left.size() != right.size()) return false;
    Byte difference = 0;
    for (std::size_t i = 0; i < left.size(); ++i) {
        difference = static_cast<Byte>(difference ^ left[i] ^ right[i]);
    }
    return difference == 0;
}

MacAddress::MacAddress(ByteView view) {
    if (view.size() != 6) return;
    for (std::size_t i = 0; i < 6; ++i) octets[i] = view[i];
}

bool MacAddress::isZero() const noexcept {
    for (Byte value : octets) {
        if (value != 0) return false;
    }
    return true;
}

std::string MacAddress::toString() const {
    std::ostringstream stream;
    stream << std::hex << std::setfill('0');
    for (std::size_t i = 0; i < octets.size(); ++i) {
        if (i != 0) stream << ':';
        stream << std::setw(2) << static_cast<unsigned>(octets[i]);
    }
    return stream.str();
}

Bytes MacAddress::toBytes() const {
    return Bytes(octets.begin(), octets.end());
}

MacAddress parseMacAddress(const std::string& text, bool* valid) {
    Bytes bytes = hexDecode(text, valid);
    if (bytes.size() != 6) {
        if (valid) *valid = false;
        return MacAddress{};
    }
    return MacAddress(ByteView(bytes));
}

}  // namespace ft_wlc
