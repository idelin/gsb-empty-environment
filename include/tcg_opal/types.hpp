#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <string>
#include <utility>
#include <vector>

namespace tcg::opal {

using Byte = std::uint8_t;

// Non-owning byte view. The referenced buffer must outlive the view.
class ByteView {
public:
    static constexpr std::size_t npos = static_cast<std::size_t>(-1);

    ByteView() : data_(nullptr), size_(0) {}
    ByteView(const Byte* data, std::size_t size) : data_(data), size_(size) {}
    ByteView(const std::vector<Byte>& buffer) : data_(buffer.data()), size_(buffer.size()) {}
    template <std::size_t N>
    ByteView(const std::array<Byte, N>& buffer) : data_(buffer.data()), size_(N) {}

    const Byte* data() const { return data_; }
    std::size_t size() const { return size_; }
    bool empty() const { return size_ == 0; }

    Byte operator[](std::size_t index) const { return data_[index]; }
    const Byte* begin() const { return data_; }
    const Byte* end() const { return data_ + size_; }

    ByteView subspan(std::size_t offset, std::size_t count = npos) const {
        const std::size_t remaining = offset >= size_ ? 0 : size_ - offset;
        const std::size_t actual = count == npos || count > remaining ? remaining : count;
        return ByteView(data_ + offset, actual);
    }

    std::vector<Byte> toVector() const {
        return std::vector<Byte>(data_, data_ + size_);
    }

private:
    const Byte* data_;
    std::size_t size_;
};

inline std::uint16_t beLoad16(const Byte* p) {
    return static_cast<std::uint16_t>((static_cast<std::uint16_t>(p[0]) << 8) | p[1]);
}

inline std::uint32_t beLoad24(const Byte* p) {
    return (static_cast<std::uint32_t>(p[0]) << 16) |
           (static_cast<std::uint32_t>(p[1]) << 8) |
           static_cast<std::uint32_t>(p[2]);
}

inline std::uint32_t beLoad32(const Byte* p) {
    return (static_cast<std::uint32_t>(p[0]) << 24) |
           (static_cast<std::uint32_t>(p[1]) << 16) |
           (static_cast<std::uint32_t>(p[2]) << 8) |
           static_cast<std::uint32_t>(p[3]);
}

inline std::uint64_t beLoad64(const Byte* p) {
    std::uint64_t value = 0;
    for (int i = 0; i < 8; ++i) {
        value = (value << 8) | p[i];
    }
    return value;
}

inline void beStore16(Byte* p, std::uint16_t value) {
    p[0] = static_cast<Byte>(value >> 8);
    p[1] = static_cast<Byte>(value & 0xFFu);
}

inline void beStore24(Byte* p, std::uint32_t value) {
    p[0] = static_cast<Byte>((value >> 16) & 0xFFu);
    p[1] = static_cast<Byte>((value >> 8) & 0xFFu);
    p[2] = static_cast<Byte>(value & 0xFFu);
}

inline void beStore32(Byte* p, std::uint32_t value) {
    p[0] = static_cast<Byte>((value >> 24) & 0xFFu);
    p[1] = static_cast<Byte>((value >> 16) & 0xFFu);
    p[2] = static_cast<Byte>((value >> 8) & 0xFFu);
    p[3] = static_cast<Byte>(value & 0xFFu);
}

inline void beStore64(Byte* p, std::uint64_t value) {
    for (int i = 7; i >= 0; --i) {
        p[i] = static_cast<Byte>(value & 0xFFu);
        value >>= 8;
    }
}

inline std::size_t alignUp4(std::size_t value) {
    return (value + 3u) & ~static_cast<std::size_t>(3u);
}

// Big-endian byte accumulator used by every encoder in the library.
class ByteWriter {
public:
    ByteWriter() = default;
    explicit ByteWriter(std::vector<Byte> buffer) : buffer_(std::move(buffer)) {}

    const std::vector<Byte>& buffer() const { return buffer_; }
    std::vector<Byte> takeBuffer() { return std::move(buffer_); }
    std::size_t size() const { return buffer_.size(); }

    void writeU8(Byte value) { buffer_.push_back(value); }
    void writeU16Be(std::uint16_t value) {
        Byte tmp[2];
        beStore16(tmp, value);
        writeBytes(tmp, sizeof(tmp));
    }
    void writeU24Be(std::uint32_t value) {
        Byte tmp[3];
        beStore24(tmp, value);
        writeBytes(tmp, sizeof(tmp));
    }
    void writeU32Be(std::uint32_t value) {
        Byte tmp[4];
        beStore32(tmp, value);
        writeBytes(tmp, sizeof(tmp));
    }
    void writeU64Be(std::uint64_t value) {
        Byte tmp[8];
        beStore64(tmp, value);
        writeBytes(tmp, sizeof(tmp));
    }
    void writeBytes(const Byte* data, std::size_t length) {
        buffer_.insert(buffer_.end(), data, data + length);
    }
    void writeBytes(const std::vector<Byte>& bytes) {
        writeBytes(bytes.data(), bytes.size());
    }
    void writeView(ByteView view) { writeBytes(view.data(), view.size()); }
    void padTo4() {
        while (buffer_.size() % 4u != 0) {
            buffer_.push_back(0);
        }
    }

private:
    std::vector<Byte> buffer_;
};

// Stable error codes for the whole protocol stack. Values are part of the
// public control-plane contract (they are also carried as wire status tokens).
enum class OpalError : std::uint32_t {
    Ok = 0,

    // Token / data-stream layer (TCG Core 3.2).
    TokenStreamEmpty = 1,
    TokenHeaderOutOfBounds = 2,
    TokenDataOutOfBounds = 3,
    InvalidTokenTag = 4,
    TokenLengthOverflow = 5,
    TokenTypeMismatch = 6,
    TrailingTokenBytes = 7,

    // ComPacket / Packet / SubPacket framing layer.
    BufferTruncated = 10,
    InvalidComPacket = 11,
    UnsupportedComId = 12,
    ComPacketLengthMismatch = 13,
    InvalidPacket = 14,
    PacketLengthMismatch = 15,
    InvalidSubPacket = 16,
    SubPacketLengthMismatch = 17,
    FrameAlignment = 18,
    NonZeroPadding = 19,

    // Session / authentication layer.
    NoControlSessionCommand = 20,
    SessionNotFound = 21,
    SessionClosed = 22,
    SessionNotAuthenticated = 23,
    InvalidSequence = 24,
    SequenceReplay = 25,
    BadCredentials = 26,
    AuthorityDenied = 27,
    AuthLockedOut = 28,

    // Locking range policy engine.
    InvalidLbaRange = 30,
    RangeOverlap = 31,
    RangeNotFound = 32,
    RangeIdInUse = 33,
    GlobalRangeImmutableExtent = 34,
    RangeNotContained = 35,
    RangeLimitExceeded = 36,
    RangeLocked = 37,

    // MBR shadowing.
    MbrBounds = 40,
    MbrNotProvisioned = 41,
    MbrTampered = 42,
    MbrUnauthorized = 43,

    // Command dispatcher.
    UnknownCommand = 50,
    MalformedCommand = 51,
    InvalidArgument = 52,
    InternalError = 99,
};

const char* errorName(OpalError code);
std::string errorDescription(OpalError code);

// Void result of an operation.
class Status {
public:
    Status() : code_(OpalError::Ok) {}
    Status(OpalError code, std::string message = {}) : code_(code), message_(std::move(message)) {}

    static Status success() { return Status{}; }
    static Status fail(OpalError code, std::string message = {}) {
        return Status(code, std::move(message));
    }

    bool ok() const { return code_ == OpalError::Ok; }
    explicit operator bool() const { return ok(); }
    OpalError code() const { return code_; }
    const std::string& message() const { return message_; }
    std::string describe() const;

private:
    OpalError code_;
    std::string message_;
};

// Result carrying a value on success or a Status on failure.
template <typename T>
class Result {
public:
    Result(const T& value) : status_(Status::success()), value_(value) {}
    Result(T&& value) : status_(Status::success()), value_(std::move(value)) {}
    Result(Status status) : status_(std::move(status)) {}
    Result(OpalError code, std::string message = {}) : status_(code, std::move(message)) {}

    bool ok() const { return status_.ok(); }
    explicit operator bool() const { return ok(); }

    const Status& status() const { return status_; }
    OpalError code() const { return status_.code(); }
    const std::string& message() const { return status_.message(); }

    const T& value() const& { return value_; }
    T& value() & { return value_; }
    T&& value() && { return std::move(value_); }

    const T& operator*() const { return value_; }
    T& operator*() { return value_; }
    const T* operator->() const { return &value_; }
    T* operator->() { return &value_; }

    T valueOr(T fallback) const { return status_.ok() ? value_ : std::move(fallback); }

private:
    Status status_;
    T value_{};
};

} // namespace tcg::opal
