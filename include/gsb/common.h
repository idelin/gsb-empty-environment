#ifndef GSB_COMMON_H
#define GSB_COMMON_H

#include <cstddef>
#include <cstdint>
#include <string>

namespace gsb {

constexpr std::size_t kSha1DigestSize = 20;
constexpr std::size_t kHmacSha180TagSize = 10;
constexpr std::size_t kSrtpHeaderSize = 12;
constexpr std::size_t kSrtcpControlSize = 4;
constexpr std::size_t kInterleavedHeaderSize = 4;

enum class ErrorCode : std::uint8_t {
    Ok = 0,
    NeedMoreData,
    InvalidArgument,
    MalformedRtsp,
    HeaderTooLarge,
    DuplicateContentLength,
    HeaderInjection,
    PathTraversal,
    ChannelNotRegistered,
    FrameTooLarge,
    TruncatedFrame,
    BadRtpHeader,
    SrtpLayoutOutOfBounds,
    AuthTagTooShort,
    AuthMismatch,
    SrtpReplay,
    SrtpIndexStale,
    RocDesync,
    SrtcpPlaintext,
    SrtcpIndexReplay,
    SrtcpIndexStale,
    CryptoError
};

const char* error_code_name(ErrorCode code) noexcept;

struct Status {
    ErrorCode code = ErrorCode::Ok;
    std::string message;

    static Status success() { return Status{}; }
    static Status failure(ErrorCode code, std::string message = {}) {
        return Status{code, std::move(message)};
    }

    bool ok() const noexcept { return code == ErrorCode::Ok; }
    explicit operator bool() const noexcept { return ok(); }
};

inline std::uint16_t load_be16(const std::uint8_t* data) noexcept {
    return static_cast<std::uint16_t>(
        (static_cast<std::uint16_t>(data[0]) << 8) |
        static_cast<std::uint16_t>(data[1]));
}

inline std::uint32_t load_be32(const std::uint8_t* data) noexcept {
    return (static_cast<std::uint32_t>(data[0]) << 24) |
           (static_cast<std::uint32_t>(data[1]) << 16) |
           (static_cast<std::uint32_t>(data[2]) << 8) |
           static_cast<std::uint32_t>(data[3]);
}

inline void store_be16(std::uint8_t* data, std::uint16_t value) noexcept {
    data[0] = static_cast<std::uint8_t>(value >> 8);
    data[1] = static_cast<std::uint8_t>(value & 0x00FFU);
}

inline void store_be32(std::uint8_t* data, std::uint32_t value) noexcept {
    data[0] = static_cast<std::uint8_t>(value >> 24);
    data[1] = static_cast<std::uint8_t>((value >> 16) & 0x000000FFU);
    data[2] = static_cast<std::uint8_t>((value >> 8) & 0x000000FFU);
    data[3] = static_cast<std::uint8_t>(value & 0x000000FFU);
}

bool constant_time_equal(const std::uint8_t* left,
                        const std::uint8_t* right,
                        std::size_t length) noexcept;

}  // namespace gsb

#endif
