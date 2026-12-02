#include "mcbin/protocol.h"

#include <stdexcept>

namespace mcbin {

uint16_t read_be16(const uint8_t* p) {
    return static_cast<uint16_t>((static_cast<uint16_t>(p[0]) << 8) | p[1]);
}

uint32_t read_be32(const uint8_t* p) {
    return (static_cast<uint32_t>(p[0]) << 24) | (static_cast<uint32_t>(p[1]) << 16) |
           (static_cast<uint32_t>(p[2]) << 8) | static_cast<uint32_t>(p[3]);
}

uint64_t read_be64(const uint8_t* p) {
    uint64_t hi = read_be32(p);
    uint64_t lo = read_be32(p + 4);
    return (hi << 32) | lo;
}

void write_be16(uint8_t* p, uint16_t v) {
    p[0] = static_cast<uint8_t>(v >> 8);
    p[1] = static_cast<uint8_t>(v);
}

void write_be32(uint8_t* p, uint32_t v) {
    p[0] = static_cast<uint8_t>(v >> 24);
    p[1] = static_cast<uint8_t>(v >> 16);
    p[2] = static_cast<uint8_t>(v >> 8);
    p[3] = static_cast<uint8_t>(v);
}

void write_be64(uint8_t* p, uint64_t v) {
    write_be32(p, static_cast<uint32_t>(v >> 32));
    write_be32(p + 4, static_cast<uint32_t>(v));
}

namespace {

void put_header(std::vector<uint8_t>& out, Magic magic, Opcode opcode,
                uint16_t key_length, uint8_t extras_length, uint8_t data_type,
                uint16_t vbucket, uint32_t body_length, uint32_t opaque,
                uint64_t cas) {
    const std::size_t start = out.size();
    out.resize(start + kHeaderSize);
    uint8_t* h = out.data() + start;
    h[0] = static_cast<uint8_t>(magic);
    h[1] = static_cast<uint8_t>(opcode);
    write_be16(h + 2, key_length);
    h[4] = extras_length;
    h[5] = data_type;
    write_be16(h + 6, vbucket);
    write_be32(h + 8, body_length);
    write_be32(h + 12, opaque);
    write_be64(h + 16, cas);
}

} // namespace

void encode_request(std::vector<uint8_t>& out, Opcode opcode, std::string_view key,
                    std::string_view extras, std::string_view value, uint64_t cas,
                    uint32_t opaque, uint16_t vbucket, uint8_t data_type) {
    if (key.size() > 0xFFFF || extras.size() > 0xFF) {
        throw std::length_error("mcbin: request field too large");
    }
    const uint32_t body = static_cast<uint32_t>(extras.size() + key.size() + value.size());
    put_header(out, Magic::Request, opcode, static_cast<uint16_t>(key.size()),
               static_cast<uint8_t>(extras.size()), data_type, vbucket, body,
               opaque, cas);
    out.insert(out.end(), extras.begin(), extras.end());
    out.insert(out.end(), key.begin(), key.end());
    out.insert(out.end(), value.begin(), value.end());
}

void encode_response(std::vector<uint8_t>& out, Opcode opcode, Status status,
                     std::string_view extras, std::string_view key,
                     std::string_view value, uint64_t cas, uint32_t opaque,
                     uint16_t vbucket, uint8_t data_type) {
    if (key.size() > 0xFFFF || extras.size() > 0xFF) {
        throw std::length_error("mcbin: response field too large");
    }
    (void)vbucket; // offset 6 of a response holds the status code, not vbucket
    const uint32_t body = static_cast<uint32_t>(extras.size() + key.size() + value.size());
    put_header(out, Magic::Response, opcode, static_cast<uint16_t>(key.size()),
               static_cast<uint8_t>(extras.size()), data_type,
               static_cast<uint16_t>(status), body, opaque, cas);
    out.insert(out.end(), extras.begin(), extras.end());
    out.insert(out.end(), key.begin(), key.end());
    out.insert(out.end(), value.begin(), value.end());
}

void RequestDecoder::feed(const uint8_t* data, std::size_t length) {
    if (consumed_ > 0) {
        buffer_.erase(buffer_.begin(), buffer_.begin() + static_cast<long>(consumed_));
        consumed_ = 0;
    }
    buffer_.insert(buffer_.end(), data, data + length);
}

void RequestDecoder::feed(std::string_view bytes) {
    feed(reinterpret_cast<const uint8_t*>(bytes.data()), bytes.size());
}

void RequestDecoder::feed(const std::vector<uint8_t>& bytes) {
    feed(bytes.data(), bytes.size());
}

void RequestDecoder::reset() {
    buffer_.clear();
    consumed_ = 0;
}

bool RequestDecoder::has_frame() const {
    const std::size_t avail = buffer_.size() - consumed_;
    if (avail < kHeaderSize) return false;
    const uint32_t body = read_be32(buffer_.data() + consumed_ + 8);
    return avail >= kHeaderSize + body;
}

bool RequestDecoder::next(Request& out) {
    const std::size_t avail = buffer_.size() - consumed_;
    if (avail < kHeaderSize) return false;
    const uint8_t* h = buffer_.data() + consumed_;
    if (h[0] != static_cast<uint8_t>(Magic::Request)) {
        throw std::runtime_error("mcbin: bad request magic byte");
    }
    const uint32_t frame_body = read_be32(h + 8);
    if (frame_body > max_frame_size) {
        throw std::runtime_error("mcbin: frame exceeds max_frame_size");
    }
    if (avail < kHeaderSize + frame_body) return false;

    h = buffer_.data() + consumed_;
    out.opcode = static_cast<Opcode>(h[1]);
    out.key_length = read_be16(h + 2);
    out.extras_length = h[4];
    out.data_type = h[5];
    out.vbucket = read_be16(h + 6);
    out.body_length = frame_body;
    out.opaque = read_be32(h + 12);
    out.cas = read_be64(h + 16);

    const uint8_t* body = h + kHeaderSize;
    const std::size_t klen = out.key_length;
    const std::size_t elen = out.extras_length;
    if (elen + klen > frame_body) {
        throw std::runtime_error("mcbin: extras+key exceed body length");
    }
    out.extras = std::string_view(reinterpret_cast<const char*>(body), elen);
    out.key = std::string_view(reinterpret_cast<const char*>(body + elen), klen);
    out.value = std::string_view(
        reinterpret_cast<const char*>(body + elen + klen),
        frame_body - static_cast<uint32_t>(elen + klen));

    consumed_ += kHeaderSize + frame_body;
    return true;
}

const char* opcode_name(Opcode opcode) {
    switch (opcode) {
    case Opcode::Get: return "Get";
    case Opcode::Set: return "Set";
    case Opcode::Add: return "Add";
    case Opcode::Replace: return "Replace";
    case Opcode::Delete: return "Delete";
    case Opcode::Increment: return "Increment";
    case Opcode::Decrement: return "Decrement";
    case Opcode::Quit: return "Quit";
    case Opcode::Flush: return "Flush";
    case Opcode::GetQ: return "GetQ";
    case Opcode::Noop: return "Noop";
    case Opcode::Version: return "Version";
    case Opcode::GetK: return "GetK";
    case Opcode::GetKQ: return "GetKQ";
    case Opcode::Append: return "Append";
    case Opcode::Prepend: return "Prepend";
    case Opcode::Stat: return "Stat";
    case Opcode::SetQ: return "SetQ";
    case Opcode::AddQ: return "AddQ";
    case Opcode::ReplaceQ: return "ReplaceQ";
    case Opcode::DeleteQ: return "DeleteQ";
    case Opcode::IncrementQ: return "IncrementQ";
    case Opcode::DecrementQ: return "DecrementQ";
    case Opcode::QuitQ: return "QuitQ";
    case Opcode::FlushQ: return "FlushQ";
    case Opcode::AppendQ: return "AppendQ";
    case Opcode::PrependQ: return "PrependQ";
    case Opcode::Touch: return "Touch";
    case Opcode::GAT: return "GAT";
    case Opcode::GATQ: return "GATQ";
    }
    return "Unknown";
}

const char* status_name(Status status) {
    switch (status) {
    case Status::NoError: return "No error";
    case Status::KeyNotFound: return "Key not found";
    case Status::KeyExists: return "Key exists";
    case Status::ValueTooLarge: return "Value too large";
    case Status::InvalidArguments: return "Invalid arguments";
    case Status::ItemNotStored: return "Item not stored";
    case Status::NonNumericValue: return "Non-numeric value";
    case Status::UnknownCommand: return "Unknown command";
    case Status::OutOfMemory: return "Out of memory";
    case Status::NotSupported: return "Not supported";
    case Status::InternalError: return "Internal error";
    case Status::Busy: return "Busy";
    case Status::TemporaryFailure: return "Temporary failure";
    }
    return "Unknown status";
}

} // namespace mcbin
