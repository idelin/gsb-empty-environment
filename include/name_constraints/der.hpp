// Minimal, strict DER reader/writer used by the RFC 5280 Name Constraints
// library.  Header-only, C++17, no external dependencies.
#pragma once

#include <cstdint>
#include <stdexcept>
#include <string>
#include <vector>

namespace ncv::der {

using Bytes = std::vector<std::uint8_t>;

class DerError : public std::runtime_error {
public:
    explicit DerError(const std::string& message) : std::runtime_error(message) {}
};

struct Tlv {
    std::uint8_t tag = 0;
    const std::uint8_t* content = nullptr;
    std::size_t length = 0;
};

std::string hex_byte(std::uint8_t value);
std::string bytes_to_hex(const Bytes& bytes);
std::string bytes_to_string(const std::uint8_t* data, std::size_t length);

// A cursor over a DER encoding.  Every access is bounds checked and a
// malformed encoding raises DerError instead of returning partial data.
class Reader {
public:
    Reader(const std::uint8_t* data, std::size_t size)
        : data_(data), size_(size), pos_(0) {}
    explicit Reader(const Bytes& bytes)
        : data_(bytes.data()), size_(bytes.size()), pos_(0) {}

    std::size_t remaining() const { return size_ - pos_; }
    bool eof() const { return pos_ >= size_; }

    std::uint8_t peek_tag() {
        if (eof()) {
            throw DerError("DER: unexpected end of data while reading tag");
        }
        return data_[pos_];
    }

    std::uint8_t read_byte() {
        if (eof()) {
            throw DerError("DER: unexpected end of data while reading byte");
        }
        return data_[pos_++];
    }

    std::uint8_t read_tag() { return read_byte(); }

    std::size_t read_length() {
        const std::uint8_t first = read_byte();
        if ((first & 0x80U) == 0) {
            return static_cast<std::size_t>(first);
        }
        const std::size_t count = static_cast<std::size_t>(first & 0x7FU);
        if (count == 0 || count > sizeof(std::size_t)) {
            throw DerError("DER: invalid length octets");
        }
        std::size_t length = 0;
        for (std::size_t i = 0; i < count; ++i) {
            length = (length << 8) | static_cast<std::size_t>(read_byte());
        }
        if (length > remaining()) {
            throw DerError("DER: TLV length exceeds remaining data");
        }
        return length;
    }

    Tlv read_tlv() {
        Tlv tlv;
        tlv.tag = read_tag();
        tlv.length = read_length();
        if (tlv.length > remaining()) {
            throw DerError("DER: TLV content exceeds buffer");
        }
        tlv.content = data_ + pos_;
        pos_ += tlv.length;
        return tlv;
    }

    Tlv expect_tag(std::uint8_t expected) {
        Tlv tlv = read_tlv();
        if (tlv.tag != expected) {
            throw DerError(std::string("DER: expected tag 0x") + hex_byte(expected) +
                           " but found 0x" + hex_byte(tlv.tag));
        }
        return tlv;
    }

private:
    const std::uint8_t* data_;
    std::size_t size_;
    std::size_t pos_;
};

// Decode a DER OBJECT IDENTIFIER content into dotted decimal form.
inline std::string decode_oid(const std::uint8_t* data, std::size_t length) {
    if (length == 0) {
        throw DerError("OID: empty content");
    }
    std::string result;
    const auto append_arc = [&](unsigned long long value) {
        result += std::to_string(value);
    };

    const std::uint8_t first = data[0];
    unsigned long long first_arc;
    unsigned long long second_arc;
    if (first < 40U) {
        first_arc = 0;
        second_arc = static_cast<unsigned long long>(first);
    } else if (first < 80U) {
        first_arc = 1;
        second_arc = static_cast<unsigned long long>(first) - 40ULL;
    } else {
        first_arc = 2;
        second_arc = static_cast<unsigned long long>(first) - 80ULL;
    }
    append_arc(first_arc);
    result.push_back('.');
    append_arc(second_arc);

    std::size_t index = 1;
    while (index < length) {
        unsigned long long arc = 0;
        bool continuation;
        do {
            if (index >= length) {
                throw DerError("OID: truncated base-128 arc");
            }
            const std::uint8_t octet = data[index++];
            continuation = (octet & 0x80U) != 0;
            arc = (arc << 7) | static_cast<unsigned long long>(octet & 0x7FU);
            if (arc > (1ULL << 56)) {
                throw DerError("OID: arc value too large");
            }
        } while (continuation);
        result.push_back('.');
        append_arc(arc);
    }
    return result;
}

// Encode a dotted decimal OID (e.g. "2.5.29.30") as DER content octets.
inline Bytes encode_oid(const std::string& dotted) {
    std::vector<unsigned long long> arcs;
    std::size_t start = 0;
    while (start <= dotted.size()) {
        const std::size_t dot = dotted.find('.', start);
        const std::string part = dotted.substr(
            start, dot == std::string::npos ? std::string::npos : dot - start);
        if (part.empty()) {
            throw DerError("OID encode: empty arc");
        }
        arcs.push_back(std::stoull(part));
        if (dot == std::string::npos) {
            break;
        }
        start = dot + 1;
    }
    if (arcs.size() < 2) {
        throw DerError("OID encode: OID needs at least two arcs");
    }

    Bytes encoded;
    const auto write_arc = [&](unsigned long long value) {
        if (value < 128ULL) {
            encoded.push_back(static_cast<std::uint8_t>(value));
            return;
        }
        Bytes stack;
        stack.push_back(static_cast<std::uint8_t>(value & 0x7ULL));
        value >>= 7;
        while (value > 0) {
            stack.push_back(static_cast<std::uint8_t>((value & 0x7ULL) | 0x80ULL));
            value >>= 7;
        }
        for (auto it = stack.rbegin(); it != stack.rend(); ++it) {
            encoded.push_back(*it);
        }
    };
    write_arc(arcs[0] * 40ULL + arcs[1]);
    for (std::size_t i = 2; i < arcs.size(); ++i) {
        write_arc(arcs[i]);
    }
    return encoded;
}

// Minimal DER writer used by tests and by the structured construction API
// tests.  Not part of the validation hot path.
class Writer {
public:
    void write_byte(std::uint8_t value) { out_.push_back(value); }

    void write_bytes(const Bytes& value) {
        out_.insert(out_.end(), value.begin(), value.end());
    }

    void write_string_bytes(const std::string& value) {
        out_.insert(out_.end(), value.data(), value.data() + value.size());
    }

    static Bytes encode_length(std::size_t length) {
        Bytes encoded;
        if (length < 0x80U) {
            encoded.push_back(static_cast<std::uint8_t>(length));
            return encoded;
        }
        Bytes stack;
        std::size_t value = length;
        while (value > 0) {
            stack.push_back(static_cast<std::uint8_t>(value & 0xFFU));
            value >>= 8;
        }
        encoded.push_back(static_cast<std::uint8_t>(0x80U | stack.size()));
        for (auto it = stack.rbegin(); it != stack.rend(); ++it) {
            encoded.push_back(*it);
        }
        return encoded;
    }

    void write_tlv(std::uint8_t tag, const Bytes& content) {
        write_byte(tag);
        write_bytes(encode_length(content.size()));
        write_bytes(content);
    }

    void write_tlv(std::uint8_t tag, const std::string& content) {
        write_tlv(tag, Bytes(content.begin(), content.end()));
    }

    void write_sequence(const Bytes& content) { write_tlv(0x30, content); }
    void write_set(const Bytes& content) { write_tlv(0x31, content); }

    void write_context_constructed(std::uint8_t tag_number, const Bytes& content) {
        write_tlv(static_cast<std::uint8_t>(0xA0U | (tag_number & 0x1FU)), content);
    }

    void write_context_primitive(std::uint8_t tag_number, const Bytes& content) {
        write_tlv(static_cast<std::uint8_t>(0x80U | (tag_number & 0x1FU)), content);
    }

    void write_octet_string(const Bytes& content) { write_tlv(0x04, content); }
    void write_ia5_string(const std::string& value) {
        write_tlv(0x16, Bytes(value.begin(), value.end()));
    }
    void write_utf8_string(const std::string& value) {
        write_tlv(0x0C, Bytes(value.begin(), value.end()));
    }
    void write_printable_string(const std::string& value) {
        write_tlv(0x13, Bytes(value.begin(), value.end()));
    }
    void write_oid(const std::string& dotted) { write_tlv(0x06, encode_oid(dotted)); }

    void write_integer(std::uint64_t value) {
        Bytes content;
        if (value == 0) {
            content.push_back(0x00);
        } else {
            while (value > 0) {
                content.insert(content.begin(),
                               static_cast<std::uint8_t>(value & 0xFFU));
                value >>= 8;
            }
            if ((content[0] & 0x80U) != 0) {
                content.insert(content.begin(), 0x00);
            }
        }
        write_tlv(0x02, content);
    }

    const Bytes& data() const noexcept { return out_; }
    Bytes take() {
        Bytes result;
        result.swap(out_);
        return result;
    }

private:
    Bytes out_;
};

inline std::string hex_byte(std::uint8_t value) {
    static const char* kDigits = "0123456789abcdef";
    std::string result;
    result.push_back(kDigits[(value >> 4) & 0x0FU]);
    result.push_back(kDigits[value & 0x0FU]);
    return result;
}

inline std::string bytes_to_hex(const Bytes& bytes) {
    std::string result;
    result.reserve(bytes.size() * 2U);
    for (std::uint8_t byte : bytes) {
        result += hex_byte(byte);
    }
    return result;
}

inline std::string bytes_to_string(const std::uint8_t* data, std::size_t length) {
    return std::string(reinterpret_cast<const char*>(data), length);
}

} // namespace ncv::der
