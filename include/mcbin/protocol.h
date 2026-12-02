#pragma once

#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

namespace mcbin {

constexpr std::size_t kHeaderSize = 24;
constexpr uint32_t kRelativeTtlThreshold = 60 * 60 * 24 * 30; // 30 days in seconds

enum class Magic : uint8_t {
    Request = 0x80,
    Response = 0x81,
};

enum class Opcode : uint8_t {
    Get = 0x00,
    Set = 0x01,
    Add = 0x02,
    Replace = 0x03,
    Delete = 0x04,
    Increment = 0x05,
    Decrement = 0x06,
    Quit = 0x07,
    Flush = 0x08,
    GetQ = 0x09,
    Noop = 0x0A,
    Version = 0x0B,
    GetK = 0x0C,
    GetKQ = 0x0D,
    Append = 0x0E,
    Prepend = 0x0F,
    Stat = 0x10,
    SetQ = 0x11,
    AddQ = 0x12,
    ReplaceQ = 0x13,
    DeleteQ = 0x14,
    IncrementQ = 0x15,
    DecrementQ = 0x16,
    QuitQ = 0x17,
    FlushQ = 0x18,
    AppendQ = 0x19,
    PrependQ = 0x1A,
    Touch = 0x1C,
    GAT = 0x1E,
    GATQ = 0x1F,
};

enum class Status : uint16_t {
    NoError = 0x0000,
    KeyNotFound = 0x0001,
    KeyExists = 0x0002,
    ValueTooLarge = 0x0003,
    InvalidArguments = 0x0004,
    ItemNotStored = 0x0005,
    NonNumericValue = 0x0006,
    UnknownCommand = 0x0081,
    OutOfMemory = 0x0082,
    NotSupported = 0x0083,
    InternalError = 0x0084,
    Busy = 0x0085,
    TemporaryFailure = 0x0086,
};

// Decoded view over one binary request frame. All string_views point into
// the decoder's reassembly buffer and are only valid until the next feed().
struct Request {
    Opcode opcode = Opcode::Get;
    uint16_t key_length = 0;
    uint8_t extras_length = 0;
    uint8_t data_type = 0;
    uint16_t vbucket = 0;
    uint32_t body_length = 0;
    uint32_t opaque = 0;
    uint64_t cas = 0;
    std::string_view extras;
    std::string_view key;
    std::string_view value;
};

// State machine that reassembles binary frames from an arbitrary byte stream
// (any split / sticky-packet boundary). Holds no protocol semantics beyond
// framing; invalid magic is surfaced as a fatal protocol error.
class RequestDecoder {
public:
    // Append newly received bytes.
    void feed(const uint8_t* data, std::size_t length);
    void feed(std::string_view bytes);
    void feed(const std::vector<uint8_t>& bytes);

    // Returns true and fills `out` when one complete frame is available.
    // Returns false when more bytes are needed. Throws std::runtime_error on
    // a framing violation (bad magic or body larger than max_frame_size).
    bool next(Request& out);

    bool has_frame() const;
    std::size_t buffered_bytes() const { return buffer_.size() - consumed_; }
    void reset();

    // Reject obviously corrupt frames to avoid unbounded buffering.
    std::size_t max_frame_size = 64u * 1024u * 1024u;

private:
    std::vector<uint8_t> buffer_;
    std::size_t consumed_ = 0;
};

// Big-endian fixed-width readers/writers.
uint16_t read_be16(const uint8_t* p);
uint32_t read_be32(const uint8_t* p);
uint64_t read_be64(const uint8_t* p);
void write_be16(uint8_t* p, uint16_t v);
void write_be32(uint8_t* p, uint32_t v);
void write_be64(uint8_t* p, uint64_t v);

// Encode a complete binary request (client side helper, also used in tests).
void encode_request(std::vector<uint8_t>& out, Opcode opcode, std::string_view key,
                    std::string_view extras, std::string_view value, uint64_t cas,
                    uint32_t opaque, uint16_t vbucket = 0, uint8_t data_type = 0);

// Encode one binary response header + body into `out`.
void encode_response(std::vector<uint8_t>& out, Opcode opcode, Status status,
                     std::string_view extras, std::string_view key,
                     std::string_view value, uint64_t cas, uint32_t opaque,
                     uint16_t vbucket = 0, uint8_t data_type = 0);

const char* opcode_name(Opcode opcode);
const char* status_name(Status status);

} // namespace mcbin
