#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

namespace felica {

using Byte = std::uint8_t;
using Block = std::array<Byte, 16>;
using Idm = std::array<Byte, 8>;
using Pmm = std::array<Byte, 8>;
using Key = std::array<Byte, 16>;
using Mac = std::array<Byte, 8>;
using Challenge = std::array<Byte, 16>;

constexpr std::size_t kBlockSize = 16;
constexpr std::size_t kIdmSize = 8;
constexpr std::size_t kMacSize = 8;
constexpr std::uint32_t kWcntMask = 0x00FFFFFFu;
constexpr std::uint32_t kWcntExhausted = 0x00FFFFFFu;

enum class ErrorCode {
    Ok = 0,
    InvalidArgument,
    InvalidState,
    AlreadyAuthenticated,
    NotAuthenticated,
    IdmMismatch,
    ServiceNotAuthorized,
    ServiceReadOnly,
    ServiceNotWritable,
    ServiceNotReadable,
    DecrementOnly,
    InvalidServiceCode,
    DuplicateService,
    DuplicateNode,
    TooManyItems,
    MalformedFrame,
    AuthenticationFailed,
    ReflectionDetected,
    MacMismatch,
    WcntReplay,
    WcntSkip,
    WcntExhausted,
    BlockNotFound,
    PendingOperation,
    NoPendingOperation,
    Timeout,
    TooManyFailures
};

enum class CardStatus : Byte {
    Success = 0x00,
    AuthenticationRequired = 0x01,
    UnauthorizedService = 0x02,
    ServiceReadOnly = 0x03,
    InvalidBlock = 0x04,
    MacFailure = 0x05,
    WcntReplay = 0x06,
    WcntSkip = 0x07,
    WcntExhausted = 0x08,
    DecrementOnly = 0x09,
    IdmMismatch = 0x0A,
    InvalidFrame = 0x0B,
    UnsupportedOperation = 0x0C
};

constexpr Byte cardStatusByte(CardStatus status) noexcept {
    return static_cast<Byte>(status);
}

struct Status {
    ErrorCode code = ErrorCode::Ok;

    constexpr Status() noexcept = default;
    constexpr explicit Status(ErrorCode value) noexcept : code(value) {}

    constexpr bool ok() const noexcept { return code == ErrorCode::Ok; }
    constexpr explicit operator bool() const noexcept { return ok(); }
};

inline constexpr Status okStatus() noexcept { return Status{}; }
inline constexpr Status errorStatus(ErrorCode code) noexcept { return Status{code}; }

const char* errorText(ErrorCode code) noexcept;

template <typename T>
struct FrameResult {
    Status status;
    T frame{};

    bool ok() const noexcept { return status.ok(); }
};

bool constantTimeEqual(const Byte* lhs, const Byte* rhs, std::size_t size) noexcept;

template <std::size_t N>
bool constantTimeEqual(const std::array<Byte, N>& lhs,
                       const std::array<Byte, N>& rhs) noexcept {
    return constantTimeEqual(lhs.data(), rhs.data(), N);
}

template <typename Container>
void secureZero(Container& value) noexcept {
    volatile Byte* ptr = const_cast<volatile Byte*>(value.data());
    for (std::size_t i = 0; i < value.size(); ++i) {
        ptr[i] = 0;
    }
}

std::string toHex(const Byte* data, std::size_t size);

template <std::size_t N>
std::string toHex(const std::array<Byte, N>& value) {
    return toHex(value.data(), value.size());
}

std::string toHex(const std::vector<Byte>& value);

}  // namespace felica
