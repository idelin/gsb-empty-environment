#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <initializer_list>
#include <stdexcept>
#include <string>
#include <string_view>
#include <vector>

namespace eapfast {

using Bytes = std::vector<std::uint8_t>;

class ByteSpan {
public:
    constexpr ByteSpan() noexcept = default;

    constexpr ByteSpan(const std::uint8_t* data, std::size_t size) noexcept
        : data_(data), size_(size) {}

    template <std::size_t N>
    constexpr ByteSpan(const std::array<std::uint8_t, N>& value) noexcept
        : data_(value.data()), size_(N) {}

    ByteSpan(const Bytes& value) noexcept
        : data_(value.data()), size_(value.size()) {}

    ByteSpan(std::initializer_list<std::uint8_t> value) noexcept
        : data_(value.begin()), size_(value.size()) {}

    explicit ByteSpan(std::string_view value) noexcept
        : data_(reinterpret_cast<const std::uint8_t*>(value.data())),
          size_(value.size()) {}

    const std::uint8_t* data() const noexcept { return data_; }
    std::size_t size() const noexcept { return size_; }
    bool empty() const noexcept { return size_ == 0; }

private:
    const std::uint8_t* data_ = nullptr;
    std::size_t size_ = 0;
};

enum class ErrorCode {
    invalid_argument,
    malformed_tlv,
    reserved_bit_set,
    unknown_mandatory_tlv,
    duplicate_attribute,
    missing_attribute,
    invalid_pac_opaque,
    pac_authentication_failed,
    pac_expired,
    authority_id_mismatch,
    identity_mismatch,
    invalid_key_material,
    invalid_crypto_binding,
    crypto_binding_missing,
    crypto_binding_replay,
    unexpected_state,
    tunnel_mismatch
};

class Error : public std::runtime_error {
public:
    Error(ErrorCode code, const std::string& message)
        : std::runtime_error(message), code_(code) {}

    ErrorCode code() const noexcept { return code_; }

private:
    ErrorCode code_;
};

std::uint16_t read_u16_be(ByteSpan value);
std::uint32_t read_u32_be(ByteSpan value);
void append_u16_be(Bytes& out, std::uint16_t value);
void append_u32_be(Bytes& out, std::uint32_t value);

// Length is public information, but every byte present in both inputs is
// compared without an early exit.
bool constant_time_equal(ByteSpan left, ByteSpan right) noexcept;

Bytes concat(std::initializer_list<ByteSpan> parts);
void secure_wipe(Bytes& value) noexcept;

// Uses a standard-library random source and expands it with HMAC-SHA-256 so
// that even a weak std::random_device implementation is not used directly.
Bytes random_bytes(std::size_t size);

}  // namespace eapfast
