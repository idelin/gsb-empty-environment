#include "tcg_opal/token.hpp"

#include <cstdio>
#include <cstring>

namespace tcg::opal {

namespace {

constexpr Byte kTinySignedFlag = 0x40;
constexpr Byte kTinyDataMask = 0x3F;
constexpr Byte kShortId = 0x80;
constexpr Byte kShortBytesFlag = 0x20;
constexpr Byte kShortSignedFlag = 0x10;
constexpr Byte kShortLenMask = 0x0F;
constexpr Byte kMediumId = 0xC0;
constexpr Byte kMediumBytesFlag = 0x10;
constexpr Byte kMediumSignedFlag = 0x08;
constexpr Byte kMediumLenHighMask = 0x07;
constexpr Byte kLongId = 0xE0;
constexpr Byte kLongTypeMask = 0x03;
constexpr Byte kEmptyTag = 0xFF;

std::vector<Byte> copyBytes(const Byte* data, std::size_t length) {
    return std::vector<Byte>(data, data + length);
}

// Minimal big-endian representation of an unsigned value.
std::vector<Byte> minimalUnsignedBytes(std::uint64_t value) {
    std::vector<Byte> out;
    if (value == 0) {
        return out;
    }
    while (value != 0) {
        out.insert(out.begin(), static_cast<Byte>(value & 0xFFu));
        value >>= 8;
    }
    return out;
}

// Minimal two's-complement big-endian representation of a signed value.
std::vector<Byte> minimalSignedBytes(std::int64_t value) {
    std::vector<Byte> raw(8);
    beStore64(raw.data(), static_cast<std::uint64_t>(value));
    std::size_t start = 0;
    while (start + 1 < raw.size()) {
        const Byte current = raw[start];
        const Byte next = raw[start + 1];
        if (current == 0x00 && (next & 0x80u) == 0) {
            ++start;
        } else if (current == 0xFF && (next & 0x80u) != 0) {
            ++start;
        } else {
            break;
        }
    }
    return std::vector<Byte>(raw.begin() + static_cast<std::ptrdiff_t>(start), raw.end());
}

} // namespace

Token Token::tinyUint(std::uint8_t value6) {
    return Token(std::vector<Byte>{static_cast<Byte>(value6 & kTinyDataMask)});
}

Token Token::tinySInt(std::int8_t value) {
    const auto encoded = static_cast<Byte>(static_cast<std::uint8_t>(value) & kTinyDataMask);
    return Token(std::vector<Byte>{static_cast<Byte>(kTinySignedFlag | encoded)});
}

Token Token::integer(std::uint64_t value) {
    if (value <= kTinyDataMask) {
        return tinyUint(static_cast<std::uint8_t>(value));
    }
    std::vector<Byte> data = minimalUnsignedBytes(value);
    if (data.size() <= kShortLenMask) {
        Byte tag = static_cast<Byte>(kShortId | (data.size() & kShortLenMask));
        std::vector<Byte> wire;
        wire.reserve(1 + data.size());
        wire.push_back(tag);
        wire.insert(wire.end(), data.begin(), data.end());
        return Token(std::move(wire));
    }
    // A u64 never needs more than 8 data bytes, so medium/long are unreachable
    // for scalar integers; keep the encoder complete anyway.
    return bytes(data);
}

Token Token::integer(std::int64_t value) {
    if (value >= -32 && value <= 31) {
        return tinySInt(static_cast<std::int8_t>(value));
    }
    std::vector<Byte> data = minimalSignedBytes(value);
    if (data.size() <= kShortLenMask) {
        Byte tag = static_cast<Byte>(kShortId | kShortSignedFlag |
                                     (data.size() & kShortLenMask));
        std::vector<Byte> wire;
        wire.reserve(1 + data.size());
        wire.push_back(tag);
        wire.insert(wire.end(), data.begin(), data.end());
        return Token(std::move(wire));
    }
    // Fall back to a long signed atom for exotic widths.
    std::vector<Byte> wire;
    wire.push_back(static_cast<Byte>(kLongId | 0x01));
    Byte length[3];
    beStore24(length, static_cast<std::uint32_t>(data.size()));
    wire.insert(wire.end(), length, length + 3);
    wire.insert(wire.end(), data.begin(), data.end());
    return Token(std::move(wire));
}

Token Token::bytes(const Byte* data, std::size_t length) {
    std::vector<Byte> payload = copyBytes(data, length);
    return bytes(std::move(payload));
}

Token Token::bytes(const std::vector<Byte>& data) {
    return bytes(ByteView(data));
}

Token Token::bytes(ByteView view) {
    const std::size_t length = view.size();
    std::vector<Byte> wire;
    if (length <= kShortLenMask) {
        wire.reserve(1 + length);
        wire.push_back(static_cast<Byte>(kShortId | kShortBytesFlag |
                                        (length & kShortLenMask)));
    } else if (length <= 0x7FFu) {
        wire.reserve(2 + length);
        wire.push_back(static_cast<Byte>(kMediumId | kMediumBytesFlag |
                                          ((length >> 8) & kMediumLenHighMask)));
        wire.push_back(static_cast<Byte>(length & 0xFFu));
    } else {
        // Long atom length is a 24-bit big-endian field (TCG Core encoding).
        wire.reserve(4 + length);
        wire.push_back(static_cast<Byte>(kLongId | 0x02));
        Byte lengthBytes[3];
        beStore24(lengthBytes, static_cast<std::uint32_t>(length & 0xFFFFFFu));
        wire.insert(wire.end(), lengthBytes, lengthBytes + 3);
    }
    wire.insert(wire.end(), view.data(), view.data() + length);
    return Token(std::move(wire));
}

Token Token::text(const std::string& text) {
    return bytes(ByteView(reinterpret_cast<const Byte*>(text.data()), text.size()));
}

Token Token::uid(const std::array<Byte, 8>& uid) {
    return bytes(ByteView(uid));
}

Token Token::empty() {
    return Token(std::vector<Byte>{kEmptyTag});
}

TokenWidth Token::width() const {
    if (wire_.empty()) {
        return TokenWidth::Empty;
    }
    const Byte tag = wire_[0];
    if (tag <= 0x7F) {
        return TokenWidth::Tiny;
    }
    if (tag <= 0xBF) {
        return TokenWidth::Short;
    }
    if (tag <= 0xDF) {
        return TokenWidth::Medium;
    }
    if (tag <= 0xE3) {
        return TokenWidth::Long;
    }
    if (tag == kEmptyTag) {
        return TokenWidth::Empty;
    }
    return TokenWidth::Empty;
}

TokenKind Token::kind() const {
    if (wire_.empty()) {
        return TokenKind::Empty;
    }
    const Byte tag = wire_[0];
    switch (width()) {
        case TokenWidth::Tiny:
            return (tag & kTinySignedFlag) ? TokenKind::SInt : TokenKind::Uint;
        case TokenWidth::Short:
            if (tag & kShortBytesFlag) {
                return TokenKind::Bytes;
            }
            return (tag & kShortSignedFlag) ? TokenKind::SInt : TokenKind::Uint;
        case TokenWidth::Medium:
            if (tag & kMediumBytesFlag) {
                return TokenKind::Bytes;
            }
            return (tag & kMediumSignedFlag) ? TokenKind::SInt : TokenKind::Uint;
        case TokenWidth::Long: {
            switch (tag & kLongTypeMask) {
                case 0x01: return TokenKind::SInt;
                case 0x02: return TokenKind::Bytes;
                default: return TokenKind::Uint;
            }
        }
        case TokenWidth::Empty:
            return TokenKind::Empty;
    }
    return TokenKind::Empty;
}

Status Token::validate() const {
    if (wire_.empty()) {
        return Status::fail(OpalError::TokenHeaderOutOfBounds, "empty token");
    }
    std::size_t consumed = 0;
    Result<Token> parsed = parseToken(ByteView(wire_.data(), wire_.size()), consumed);
    if (!parsed.ok()) {
        return parsed.status();
    }
    if (consumed != wire_.size()) {
        return Status::fail(OpalError::TrailingTokenBytes,
                             "token wire has trailing bytes");
    }
    return Status::success();
}

Result<std::uint64_t> Token::asUint() const {
    Status valid = validate();
    if (!valid.ok()) {
        return Result<std::uint64_t>(valid);
    }
    if (kind() == TokenKind::SInt) {
        return Result<std::uint64_t>(Status(OpalError::TokenTypeMismatch, "token is signed"));
    }
    if (kind() == TokenKind::Bytes || kind() == TokenKind::Empty) {
        return Result<std::uint64_t>(Status(OpalError::TokenTypeMismatch, "token is not an integer"));
    }
    const Byte tag = wire_[0];
    if (width() == TokenWidth::Tiny) {
        return static_cast<std::uint64_t>(tag & kTinyDataMask);
    }
    std::size_t dataOffset = 1;
    std::size_t dataLength = static_cast<std::size_t>(tag & kShortLenMask);
    if (width() == TokenWidth::Medium) {
        dataOffset = 2;
        dataLength = (static_cast<std::size_t>(tag & kMediumLenHighMask) << 8) | wire_[1];
    } else if (width() == TokenWidth::Long) {
        dataOffset = 4;
        dataLength = beLoad24(wire_.data() + 1);
    }
    if (dataLength > 8) {
        return Result<std::uint64_t>(Status(OpalError::TokenLengthOverflow,
                                             "unsigned integer exceeds 64 bits"));
    }
    std::uint64_t value = 0;
    for (std::size_t i = 0; i < dataLength; ++i) {
        value = (value << 8) | wire_[dataOffset + i];
    }
    return value;
}

Result<std::int64_t> Token::asSInt() const {
    Status valid = validate();
    if (!valid.ok()) {
        return Result<std::int64_t>(valid);
    }
    if (kind() != TokenKind::SInt) {
        return Result<std::int64_t>(Status(OpalError::TokenTypeMismatch, "token is not signed"));
    }
    const Byte tag = wire_[0];
    if (width() == TokenWidth::Tiny) {
        std::int64_t value = static_cast<std::int64_t>(tag & kTinyDataMask);
        if ((value & 0x20) != 0) {
            value |= ~static_cast<std::int64_t>(0x3F);
        }
        return value;
    }
    std::size_t dataOffset = 1;
    std::size_t dataLength = static_cast<std::size_t>(tag & kShortLenMask);
    if (width() == TokenWidth::Medium) {
        dataOffset = 2;
        dataLength = (static_cast<std::size_t>(tag & kMediumLenHighMask) << 8) | wire_[1];
    } else if (width() == TokenWidth::Long) {
        dataOffset = 4;
        dataLength = beLoad24(wire_.data() + 1);
    }
    if (dataLength == 0) {
        return std::int64_t{0};
    }
    if (dataLength > 8) {
        return Result<std::int64_t>(Status(OpalError::TokenLengthOverflow,
                                           "signed integer exceeds 64 bits"));
    }
    std::uint64_t raw = 0;
    for (std::size_t i = 0; i < dataLength; ++i) {
        raw = (raw << 8) | wire_[dataOffset + i];
    }
    if (wire_[dataOffset] & 0x80u) {
        if (dataLength < 8) {
            raw |= (~std::uint64_t{0}) << (dataLength * 8);
        }
    }
    return static_cast<std::int64_t>(raw);
}

Result<std::vector<Byte>> Token::asBytes() const {
    Status valid = validate();
    if (!valid.ok()) {
        return Result<std::vector<Byte>>(valid);
    }
    if (kind() != TokenKind::Bytes) {
        return Result<std::vector<Byte>>(Status(OpalError::TokenTypeMismatch,
                                                  "token is not a byte string"));
    }
    const Byte tag = wire_[0];
    std::size_t dataOffset = 1;
    std::size_t dataLength = static_cast<std::size_t>(tag & kShortLenMask);
    if (width() == TokenWidth::Medium) {
        dataOffset = 2;
        dataLength = (static_cast<std::size_t>(tag & kMediumLenHighMask) << 8) | wire_[1];
    } else if (width() == TokenWidth::Long) {
        dataOffset = 4;
        dataLength = beLoad24(wire_.data() + 1);
    }
    return copyBytes(wire_.data() + dataOffset, dataLength);
}

Result<std::array<Byte, 8>> Token::asUid() const {
    Result<std::vector<Byte>> bytes = asBytes();
    if (!bytes.ok()) {
        return Result<std::array<Byte, 8>>(bytes.status());
    }
    if (bytes->size() != 8) {
        return Result<std::array<Byte, 8>>(Status(OpalError::TokenTypeMismatch,
                                                    "UID token must carry exactly 8 bytes"));
    }
    std::array<Byte, 8> uid{};
    std::memcpy(uid.data(), bytes->data(), 8);
    return uid;
}

Result<Token> parseToken(ByteView stream, std::size_t& consumed) {
    consumed = 0;
    if (stream.empty()) {
        return Result<Token>(OpalError::TokenStreamEmpty, "cannot parse token from empty stream");
    }
    const Byte tag = stream[0];

    if (tag <= 0x7F) {
        consumed = 1;
        return Token(copyBytes(stream.data(), 1));
    }
    if (tag <= 0xBF) {
        const std::size_t dataLength = static_cast<std::size_t>(tag & kShortLenMask);
        const std::size_t total = 1 + dataLength;
        if (stream.size() < total) {
            return Result<Token>(OpalError::TokenDataOutOfBounds,
                                 "short atom declared length exceeds buffer");
        }
        consumed = total;
        return Token(copyBytes(stream.data(), total));
    }
    if (tag <= 0xDF) {
        if (stream.size() < 2) {
            return Result<Token>(OpalError::TokenHeaderOutOfBounds,
                                  "medium atom length byte missing");
        }
        const std::size_t dataLength =
            (static_cast<std::size_t>(tag & kMediumLenHighMask) << 8) | stream[1];
        const std::size_t total = 2 + dataLength;
        if (stream.size() < total) {
            return Result<Token>(OpalError::TokenDataOutOfBounds,
                                 "medium atom declared length exceeds buffer");
        }
        consumed = total;
        return Token(copyBytes(stream.data(), total));
    }
    if (tag <= 0xE3) {
        if ((tag & kLongTypeMask) == 0x03) {
            return Result<Token>(OpalError::InvalidTokenTag,
                                 "long atom type selector 0x3 is reserved");
        }
        if (stream.size() < 4) {
            return Result<Token>(OpalError::TokenHeaderOutOfBounds,
                                 "long atom length field missing");
        }
        const std::size_t dataLength = beLoad24(stream.data() + 1);
        const std::size_t total = 4 + dataLength;
        if (stream.size() < total) {
            return Result<Token>(OpalError::TokenDataOutOfBounds,
                                 "long atom declared length exceeds buffer");
        }
        consumed = total;
        return Token(copyBytes(stream.data(), total));
    }
    if (tag == kEmptyTag) {
        consumed = 1;
        return Token(copyBytes(stream.data(), 1));
    }
    return Result<Token>(OpalError::InvalidTokenTag,
                          "tag 0x" + [tag] { char buf[4]; std::snprintf(buf, sizeof(buf), "%02x", tag); return std::string(buf); }() +
                          " is not a valid TCG token");
}

Result<std::vector<Token>> parseTokenStream(ByteView stream) {
    std::vector<Token> tokens;
    std::size_t offset = 0;
    while (offset < stream.size()) {
        std::size_t consumed = 0;
        Result<Token> token = parseToken(stream.subspan(offset), consumed);
        if (!token.ok()) {
            return Result<std::vector<Token>>(token.status());
        }
        tokens.push_back(std::move(token.value()));
        if (consumed == 0) {
            return Result<std::vector<Token>>(Status(OpalError::TokenLengthOverflow,
                                                      "parser made no progress"));
        }
        offset += consumed;
    }
    if (tokens.empty()) {
        return Result<std::vector<Token>>(OpalError::TokenStreamEmpty,
                                          "SubPacket carries no tokens");
    }
    return tokens;
}

std::vector<Byte> encodeTokenStream(const std::vector<Token>& tokens) {
    ByteWriter writer;
    for (const Token& token : tokens) {
        writer.writeBytes(token.wire());
    }
    return writer.takeBuffer();
}

std::vector<Byte> encodeTokens(std::initializer_list<Token> tokens) {
    return encodeTokenStream(std::vector<Token>(tokens));
}

} // namespace tcg::opal
