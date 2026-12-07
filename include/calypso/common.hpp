#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <stdexcept>
#include <string>
#include <vector>

namespace calypso {

using Byte = std::uint8_t;
using Bytes = std::vector<Byte>;
using Key16 = std::array<Byte, 16>;

enum class ErrorCode {
    Ok = 0,
    InvalidArgument,
    TruncatedApdu,
    InvalidApdu,
    InvalidPadding,
    CryptoError,
    BadStatusWord,
    AuthenticationFailed,
    KeyDowngrade,
    ReplayDetected,
    TranscriptMismatch,
    SessionNotOpen,
    SessionClosed,
    TransactionFailed,
    DirtyReadBlocked,
    TransportError,
    LengthMismatch,
    UnsupportedProtocol
};

class CalypsoError : public std::runtime_error {
public:
    CalypsoError(ErrorCode code, std::string message,
                 std::optional<std::uint16_t> status_word = std::nullopt)
        : std::runtime_error(std::move(message)), code_(code), status_word_(status_word) {}

    ErrorCode code() const noexcept { return code_; }
    std::optional<std::uint16_t> statusWord() const noexcept { return status_word_; }

private:
    ErrorCode code_;
    std::optional<std::uint16_t> status_word_;
};

[[noreturn]] inline void throwError(ErrorCode code, const std::string& message,
                                    std::optional<std::uint16_t> sw = std::nullopt) {
    throw CalypsoError(code, message, sw);
}

inline void require(bool condition, ErrorCode code, const std::string& message,
                   std::optional<std::uint16_t> sw = std::nullopt) {
    if (!condition) {
        throwError(code, message, sw);
    }
}

std::string hexEncode(const Byte* data, std::size_t size);
std::string hexEncode(const Bytes& data);
Bytes hexDecode(const std::string& text);

Bytes concatBytes(std::initializer_list<Bytes> parts);
Bytes concatBytes(const Byte* first, std::size_t first_size, const Bytes& second);

bool constantTimeEqual(const Byte* left, std::size_t left_size,
                      const Byte* right, std::size_t right_size);
bool constantTimeEqual(const Bytes& left, const Bytes& right);
bool constantTimeEqual(const Key16& left, const Key16& right);

void secureWipe(void* data, std::size_t size);
void secureWipe(Bytes& data);
void secureWipe(Key16& key);

Byte beU8(std::uint32_t value);
Bytes beU16(std::uint16_t value);
Bytes beU32(std::uint32_t value);
Bytes beU64(std::uint64_t value);

std::uint16_t readBeU16(const Byte* data);
std::uint32_t readBeU32(const Byte* data);
std::uint64_t readBeU64(const Byte* data);

}  // namespace calypso
