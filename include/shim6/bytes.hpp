#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <string_view>
#include <vector>

namespace shim6 {

using Bytes = std::vector<std::uint8_t>;
using ByteView = std::string_view;

std::uint16_t loadBe16(const std::uint8_t* pointer);
std::uint32_t loadBe32(const std::uint8_t* pointer);
std::uint64_t loadBe48(const std::uint8_t* pointer);
std::uint64_t loadBe64(const std::uint8_t* pointer);

void storeBe16(std::uint8_t* pointer, std::uint16_t value);
void storeBe32(std::uint8_t* pointer, std::uint32_t value);
void storeBe48(std::uint8_t* pointer, std::uint64_t value);
void storeBe64(std::uint8_t* pointer, std::uint64_t value);

void appendBe16(Bytes& output, std::uint16_t value);
void appendBe32(Bytes& output, std::uint32_t value);
void appendBe48(Bytes& output, std::uint64_t value);
void appendBe64(Bytes& output, std::uint64_t value);
void appendRaw(Bytes& output, const std::uint8_t* data, std::size_t length);
void appendBytes(Bytes& output, const Bytes& data);

Bytes operator+(const Bytes& left, const Bytes& right);

bool constantTimeEqual(const std::uint8_t* left, const std::uint8_t* right,
                       std::size_t length);
bool constantTimeEqual(const Bytes& left, const Bytes& right);

std::string toHex(const std::uint8_t* data, std::size_t length);
std::string toHex(const Bytes& data);

template <std::size_t Size>
std::string toHex(const std::array<std::uint8_t, Size>& data) {
    return toHex(data.data(), data.size());
}

Bytes fromHex(std::string_view text);

} // namespace shim6
