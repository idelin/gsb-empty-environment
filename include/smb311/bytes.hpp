#ifndef SMB311_BYTES_HPP
#define SMB311_BYTES_HPP

#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <utility>
#include <vector>

namespace smb311 {

struct ByteSpan {
    const std::uint8_t* data;
    std::size_t size;

    constexpr ByteSpan() noexcept : data(nullptr), size(0) {}
    constexpr ByteSpan(const std::uint8_t* ptr, std::size_t count) noexcept
        : data(ptr), size(count) {}

    explicit ByteSpan(const std::vector<std::uint8_t>& bytes) noexcept
        : data(bytes.data()), size(bytes.size()) {}

    explicit ByteSpan(const std::string& bytes) noexcept
        : data(reinterpret_cast<const std::uint8_t*>(bytes.data())),
          size(bytes.size()) {}

    constexpr const std::uint8_t* begin() const noexcept { return data; }
    constexpr const std::uint8_t* end() const noexcept {
        return size == 0 ? data : data + size;
    }
    constexpr bool empty() const noexcept { return size == 0; }

    constexpr ByteSpan subspan(std::size_t offset,
                               std::size_t count) const noexcept {
        return data == nullptr ? ByteSpan() : ByteSpan(data + offset, count);
    }
};

enum class ErrorCode : std::uint16_t {
    none = 0,
    truncated,
    invalid_netbios_type,
    frame_too_large,
    trailing_data,
    invalid_magic,
    invalid_structure_size,
    misaligned_next_command,
    next_command_out_of_bounds,
    compound_loop,
    too_many_compound_messages,
    offset_overflow,
    size_overflow,
    invalid_offset,
    invalid_alignment,
    invalid_context,
    duplicate_context,
    missing_context,
    unsupported_dialect,
    unsupported_hash_algorithm,
    unsupported_cipher,
    invalid_transform_flags,
    invalid_reserved_field,
    nonce_reuse,
    session_binding_violation,
    plaintext_downgrade,
    invalid_state,
    decrypt_callback_missing,
    decrypt_failed,
    authenticated_size_mismatch,
    resource_limit,
    internal_error
};

struct Error {
    ErrorCode code;
    std::size_t offset;
    std::string detail;

    Error() noexcept : code(ErrorCode::none), offset(0), detail() {}
    Error(ErrorCode error_code, std::size_t error_offset, std::string message)
        : code(error_code), offset(error_offset), detail(std::move(message)) {}

    bool ok() const noexcept { return code == ErrorCode::none; }
    explicit operator bool() const noexcept { return ok(); }
};

template <typename T>
class Result {
public:
    Result(T value) : value_(std::move(value)), error_() {}
    Result(Error error) : value_(std::nullopt), error_(std::move(error)) {}

    bool ok() const noexcept { return error_.ok(); }
    explicit operator bool() const noexcept { return ok(); }

    T& value() & { return *value_; }
    const T& value() const& { return *value_; }
    T&& value() && { return std::move(*value_); }

    const Error& error() const noexcept { return error_; }

private:
    std::optional<T> value_;
    Error error_;
};

template <>
class Result<void> {
public:
    Result() noexcept : error_() {}
    Result(Error error) : error_(std::move(error)) {}

    bool ok() const noexcept { return error_.ok(); }
    explicit operator bool() const noexcept { return ok(); }
    const Error& error() const noexcept { return error_; }

private:
    Error error_;
};

using Validation = Result<void>;

inline Validation success() {
    return Validation();
}

inline Error make_error(ErrorCode code, std::size_t offset, std::string detail) {
    return Error(code, offset, std::move(detail));
}

std::uint16_t load_le16(const std::uint8_t* data) noexcept;
std::uint32_t load_le32(const std::uint8_t* data) noexcept;
std::uint64_t load_le64(const std::uint8_t* data) noexcept;
std::uint16_t load_be16(const std::uint8_t* data) noexcept;
std::uint32_t load_be24(const std::uint8_t* data) noexcept;
std::uint32_t load_be32(const std::uint8_t* data) noexcept;
std::uint64_t load_be64(const std::uint8_t* data) noexcept;

void store_le16(std::uint8_t* data, std::uint16_t value) noexcept;
void store_le32(std::uint8_t* data, std::uint32_t value) noexcept;
void store_le64(std::uint8_t* data, std::uint64_t value) noexcept;
void store_be16(std::uint8_t* data, std::uint16_t value) noexcept;
void store_be24(std::uint8_t* data, std::uint32_t value) noexcept;
void store_be32(std::uint8_t* data, std::uint32_t value) noexcept;
void store_be64(std::uint8_t* data, std::uint64_t value) noexcept;

std::string to_hex(ByteSpan bytes);

}  // namespace smb311

#endif
