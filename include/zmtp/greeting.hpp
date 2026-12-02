#pragma once

#include "zmtp/types.hpp"

#include <cstddef>
#include <cstdint>
#include <string>

namespace zmtp {

// ZMTP 3.1 greeting (RFC 37), always exactly 64 octets:
//
//   offset  size  field
//   0       10    signature: FF 00 00 00 00 00 00 00 00 01
//   10      1     major version (3)
//   11      1     minor version (1)
//   12      20    mechanism name, left justified, NUL padded ("NULL")
//   32      1     as-server flag
//   33      31    reserved filler, zero
struct Greeting {
    static constexpr std::size_t SIZE = 64;
    static constexpr std::size_t SIGNATURE_SIZE = 10;
    static constexpr std::size_t MECHANISM_SIZE = 20;
    static constexpr std::uint8_t MAJOR_VERSION = 3;
    static constexpr std::uint8_t MINOR_VERSION = 1;

    std::uint8_t major = MAJOR_VERSION;
    std::uint8_t minor = MINOR_VERSION;
    std::string mechanism = "NULL";
    bool asServer = false;

    static const Byte SIGNATURE[SIGNATURE_SIZE];

    // Serialize to exactly SIZE bytes.
    Bytes encode() const;

    // Validate and parse a 64-octet greeting. `length` must be >= SIZE; only
    // the first SIZE bytes are inspected.
    static bool parse(const Byte* data, std::size_t length, Greeting& out,
                      std::string& error);
    static bool parse(const Bytes& bytes, Greeting& out, std::string& error) {
        return parse(bytes.data(), bytes.size(), out, error);
    }
};

// Incremental greeting reader: accepts bytes across arbitrary feed boundaries
// and reports readiness once the full 64-octet greeting has been gathered and
// validated.
class GreetingReader {
public:
    void feed(const Byte* data, std::size_t length);
    void feed(const Bytes& chunk) { feed(chunk.data(), chunk.size()); }

    bool ready() const { return ready_; }
    bool failed() const { return failed_; }
    const Greeting& greeting() const { return greeting_; }
    const std::string& error() const { return error_; }
    std::size_t bytesBuffered() const { return buffer_.size(); }
    void reset();

private:
    Bytes buffer_;
    Greeting greeting_;
    bool ready_ = false;
    bool failed_ = false;
    std::string error_;
};

}  // namespace zmtp
