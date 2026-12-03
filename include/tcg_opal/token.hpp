#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <vector>

#include "tcg_opal/types.hpp"

namespace tcg::opal {

// Logical data type carried by an atom token (TCG Core 3.2.2).
enum class TokenKind : std::uint8_t {
    Uint = 0,
    SInt = 1,
    Bytes = 2,
    Empty = 3,
};

// Wire width class selected by the tag prefix.
enum class TokenWidth : std::uint8_t {
    Tiny = 0,
    Short = 1,
    Medium = 2,
    Long = 3,
    Empty = 4,
};

// A single TCG token. The object owns its complete encoded wire representation
// (tag header plus data), so tokens can be spliced directly into SubPackets.
class Token {
public:
    Token() = default;
    explicit Token(std::vector<Byte> wire) : wire_(std::move(wire)) {}

    static Token fromWire(std::vector<Byte> wire) { return Token(std::move(wire)); }

    // Tiny atoms encode a 6-bit unsigned value directly in the tag byte.
    static Token tinyUint(std::uint8_t value6);
    // Tiny signed atom, valid range [-32, 31].
    static Token tinySInt(std::int8_t value);

    // Minimal-width unsigned / signed integer atoms (tiny/short as needed).
    static Token integer(std::uint64_t value);
    static Token integer(std::int64_t value);

    // Byte-string atom with automatic short/medium/long width.
    static Token bytes(const Byte* data, std::size_t length);
    static Token bytes(const std::vector<Byte>& data);
    static Token bytes(ByteView view);
    // Encode a text/name field as a byte-string atom (UTF-8 bytes).
    static Token text(const std::string& text);
    // A TCG UID is an 8-byte byte-string, conventionally a short atom 0xA8.
    static Token uid(const std::array<Byte, 8>& uid);

    // The single-byte empty atom (tag 0xFF).
    static Token empty();

    const std::vector<Byte>& wire() const { return wire_; }
    std::vector<Byte> takeWire() { return std::move(wire_); }
    std::size_t size() const { return wire_.size(); }
    bool emptyWire() const { return wire_.empty(); }

    TokenWidth width() const;
    TokenKind kind() const;
    bool isEmptyAtom() const { return width() == TokenWidth::Empty; }

    // Validate internal structural consistency of the owned encoding.
    Status validate() const;

    // Decode payload values. Each accessor verifies the token type.
    Result<std::uint64_t> asUint() const;
    Result<std::int64_t> asSInt() const;
    Result<std::vector<Byte>> asBytes() const;
    Result<std::array<Byte, 8>> asUid() const;

private:
    std::vector<Byte> wire_;
};

// Parse exactly one token at the start of `stream`. `consumed` receives the
// total encoded token length (header + data).
Result<Token> parseToken(ByteView stream, std::size_t& consumed);

// Parse a complete token stream; every byte must belong to a well-formed token.
Result<std::vector<Token>> parseTokenStream(ByteView stream);

// Concatenate token wire representations.
std::vector<Byte> encodeTokenStream(const std::vector<Token>& tokens);

// Convenience for building streams from plain values.
std::vector<Byte> encodeTokens(std::initializer_list<Token> tokens);

} // namespace tcg::opal
