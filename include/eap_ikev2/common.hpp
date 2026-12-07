#pragma once

#include <cstddef>
#include <cstdint>
#include <stdexcept>
#include <string>
#include <vector>

namespace eap_ikev2 {

using Bytes = std::vector<std::uint8_t>;

enum class ErrorCode {
    Ok = 0,
    InvalidEapFrame,
    UnsupportedEapCode,
    UnsupportedEapType,
    IdentifierMismatch,
    FragmentProtocol,
    LengthOverflow,
    TruncatedFrame,
    InvalidIkeHeader,
    UnsupportedSaProfile,
    CryptoFailure,
    AuthenticationFailed,
    IdentityMismatch,
    ResultNotVerified,
    PlaintextResultDowngrade,
    ReplayDetected,
    InvalidState,
    ConfigurationError
};

struct ErrorInfo {
    ErrorCode code = ErrorCode::Ok;
    std::string message;
};

class EngineError : public std::runtime_error {
public:
    EngineError(ErrorCode code, std::string message)
        : std::runtime_error(message), code_(code), info_{code, std::move(message)} {}

    ErrorCode code() const noexcept { return code_; }
    const ErrorInfo& info() const noexcept { return info_; }

private:
    ErrorCode code_;
    ErrorInfo info_;
};

std::string errorCodeName(ErrorCode code);

std::uint16_t loadBe16(const std::uint8_t* data);
std::uint32_t loadBe32(const std::uint8_t* data);
void storeBe16(std::uint8_t* data, std::uint16_t value);
void storeBe32(std::uint8_t* data, std::uint32_t value);

Bytes concatBytes(std::initializer_list<Bytes> parts);
Bytes concatBytes(const Bytes& a, const Bytes& b);

std::string toHex(const std::uint8_t* data, std::size_t length);
std::string toHex(const Bytes& data);
Bytes fromHex(const std::string& text);
Bytes bytesFromText(const std::string& text);

bool constantTimeEqual(const std::uint8_t* left, const std::uint8_t* right, std::size_t length);
bool constantTimeEqual(const Bytes& left, const Bytes& right);

void secureWipe(Bytes& data);

class Reader {
public:
    Reader(const std::uint8_t* data, std::size_t size) : data_(data), size_(size) {}
    explicit Reader(const Bytes& bytes) : data_(bytes.data()), size_(bytes.size()) {}

    std::size_t position() const noexcept { return position_; }
    std::size_t remaining() const noexcept { return size_ - position_; }
    bool eof() const noexcept { return position_ >= size_; }
    const std::uint8_t* current() const noexcept { return data_ + position_; }

    std::uint8_t readU8();
    std::uint16_t readBe16();
    std::uint32_t readBe32();
    Bytes readBytes(std::size_t length);
    void skip(std::size_t length);
    const std::uint8_t* peek(std::size_t length);

private:
    const std::uint8_t* data_;
    std::size_t size_;
    std::size_t position_ = 0;
};

class Writer {
public:
    Writer() = default;
    explicit Writer(std::size_t reserved) { bytes_.reserve(reserved); }

    const Bytes& bytes() const noexcept { return bytes_; }
    Bytes take() noexcept { return std::move(bytes_); }
    std::size_t size() const noexcept { return bytes_.size(); }

    void writeU8(std::uint8_t value);
    void writeBe16(std::uint16_t value);
    void writeBe32(std::uint32_t value);
    void writeBytes(const std::uint8_t* data, std::size_t length);
    void writeBytes(const Bytes& bytes);
    void writeZero(std::size_t length);

private:
    Bytes bytes_;
};

} // namespace eap_ikev2
