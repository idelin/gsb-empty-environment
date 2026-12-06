#include "shim6/bytes.hpp"

#include <cstring>
#include <iomanip>
#include <sstream>

namespace shim6 {

std::uint16_t loadBe16(const std::uint8_t* pointer) {
    return static_cast<std::uint16_t>((static_cast<std::uint16_t>(pointer[0]) << 8) |
                                      static_cast<std::uint16_t>(pointer[1]));
}

std::uint32_t loadBe32(const std::uint8_t* pointer) {
    return (static_cast<std::uint32_t>(pointer[0]) << 24) |
           (static_cast<std::uint32_t>(pointer[1]) << 16) |
           (static_cast<std::uint32_t>(pointer[2]) << 8) |
           static_cast<std::uint32_t>(pointer[3]);
}

std::uint64_t loadBe48(const std::uint8_t* pointer) {
    std::uint64_t value = 0;
    for (int i = 0; i < 6; ++i) {
        value = (value << 8) | pointer[i];
    }
    return value;
}

std::uint64_t loadBe64(const std::uint8_t* pointer) {
    std::uint64_t value = 0;
    for (int i = 0; i < 8; ++i) {
        value = (value << 8) | pointer[i];
    }
    return value;
}

void storeBe16(std::uint8_t* pointer, std::uint16_t value) {
    pointer[0] = static_cast<std::uint8_t>((value >> 8) & 0xffU);
    pointer[1] = static_cast<std::uint8_t>(value & 0xffU);
}

void storeBe32(std::uint8_t* pointer, std::uint32_t value) {
    pointer[0] = static_cast<std::uint8_t>((value >> 24) & 0xffU);
    pointer[1] = static_cast<std::uint8_t>((value >> 16) & 0xffU);
    pointer[2] = static_cast<std::uint8_t>((value >> 8) & 0xffU);
    pointer[3] = static_cast<std::uint8_t>(value & 0xffU);
}

void storeBe48(std::uint8_t* pointer, std::uint64_t value) {
    for (int i = 5; i >= 0; --i) {
        pointer[i] = static_cast<std::uint8_t>(value & 0xffU);
        value >>= 8;
    }
}

void storeBe64(std::uint8_t* pointer, std::uint64_t value) {
    for (int i = 7; i >= 0; --i) {
        pointer[i] = static_cast<std::uint8_t>(value & 0xffU);
        value >>= 8;
    }
}

void appendBe16(Bytes& output, std::uint16_t value) {
    std::uint8_t encoded[2];
    storeBe16(encoded, value);
    appendRaw(output, encoded, sizeof(encoded));
}

void appendBe32(Bytes& output, std::uint32_t value) {
    std::uint8_t encoded[4];
    storeBe32(encoded, value);
    appendRaw(output, encoded, sizeof(encoded));
}

void appendBe48(Bytes& output, std::uint64_t value) {
    std::uint8_t encoded[6];
    storeBe48(encoded, value);
    appendRaw(output, encoded, sizeof(encoded));
}

void appendBe64(Bytes& output, std::uint64_t value) {
    std::uint8_t encoded[8];
    storeBe64(encoded, value);
    appendRaw(output, encoded, sizeof(encoded));
}

void appendRaw(Bytes& output, const std::uint8_t* data, std::size_t length) {
    if (length == 0) {
        return;
    }
    output.insert(output.end(), data, data + length);
}

void appendBytes(Bytes& output, const Bytes& data) {
    appendRaw(output, data.data(), data.size());
}

Bytes operator+(const Bytes& left, const Bytes& right) {
    Bytes result;
    result.reserve(left.size() + right.size());
    appendBytes(result, left);
    appendBytes(result, right);
    return result;
}

bool constantTimeEqual(const std::uint8_t* left, const std::uint8_t* right,
                      std::size_t length) {
    std::uint8_t difference = 0;
    for (std::size_t i = 0; i < length; ++i) {
        difference |= static_cast<std::uint8_t>(left[i] ^ right[i]);
    }
    return difference == 0;
}

bool constantTimeEqual(const Bytes& left, const Bytes& right) {
    if (left.size() != right.size()) {
        return false;
    }
    return constantTimeEqual(left.data(), right.data(), left.size());
}

std::string toHex(const std::uint8_t* data, std::size_t length) {
    std::ostringstream stream;
    stream << std::hex << std::setfill('0');
    for (std::size_t i = 0; i < length; ++i) {
        stream << std::setw(2) << static_cast<unsigned>(data[i]);
    }
    return stream.str();
}

std::string toHex(const Bytes& data) {
    return toHex(data.data(), data.size());
}

Bytes fromHex(std::string_view text) {
    if (text.size() % 2 != 0) {
        return {};
    }
    Bytes result;
    result.reserve(text.size() / 2);
    auto nibble = [](char character) -> int {
        if (character >= '0' && character <= '9') return character - '0';
        if (character >= 'a' && character <= 'f') return character - 'a' + 10;
        if (character >= 'A' && character <= 'F') return character - 'A' + 10;
        return -1;
    };
    for (std::size_t i = 0; i < text.size(); i += 2) {
        int high = nibble(text[i]);
        int low = nibble(text[i + 1]);
        if (high < 0 || low < 0) {
            return {};
        }
        result.push_back(static_cast<std::uint8_t>((high << 4) | low));
    }
    return result;
}

} // namespace shim6
