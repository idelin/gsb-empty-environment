#include "nac/der.hpp"

#include <algorithm>
#include <cctype>
#include <cstdint>
#include <limits>
#include <sstream>

namespace nac::der {

ByteSpan ByteSpan::subspan(std::size_t offset, std::size_t count) const {
    if (offset > size_) {
        throw DerError("DER span offset is outside input");
    }
    std::size_t available = size_ - offset;
    if (count == npos || count > available) {
        count = available;
    }
    return ByteSpan(data_ + offset, count);
}

std::vector<std::uint8_t> ByteSpan::to_vector() const {
    return std::vector<std::uint8_t>(data_, data_ + size_);
}

bool ByteSpan::equals(const ByteSpan& other) const {
    return size_ == other.size_ &&
           (size_ == 0 || std::equal(data_, data_ + size_, other.data_));
}

Tag parse_tag(ByteSpan input, std::size_t& position) {
    if (position >= input.size()) {
        throw DerError("truncated DER tag");
    }

    Tag tag;
    tag.first_byte = input[position++];
    tag.tag_class = static_cast<TagClass>(tag.first_byte >> 6);
    tag.constructed = (tag.first_byte & 0x20U) != 0;
    tag.number = static_cast<std::uint32_t>(tag.first_byte & 0x1FU);

    if (tag.number != 0x1FU) {
        return tag;
    }

    std::uint32_t number = 0;
    bool first_continuation_byte = true;
    while (true) {
        if (position >= input.size()) {
            throw DerError("truncated high-tag-number encoding");
        }

        std::uint8_t byte = input[position++];
        if (first_continuation_byte && (byte & 0x80U) != 0 &&
            (byte & 0x7FU) == 0) {
            throw DerError("non-minimal DER tag encoding");
        }
        first_continuation_byte = false;

        std::uint32_t payload = static_cast<std::uint32_t>(byte & 0x7FU);
        if (number > (std::numeric_limits<std::uint32_t>::max() >> 7) ||
            (number << 7) > std::numeric_limits<std::uint32_t>::max() - payload) {
            throw DerError("DER tag number is too large");
        }
        number = (number << 7) | payload;

        if ((byte & 0x80U) == 0) {
            break;
        }
    }

    tag.number = number;
    return tag;
}

std::size_t parse_length(ByteSpan input, std::size_t& position) {
    if (position >= input.size()) {
        throw DerError("truncated DER length");
    }

    std::uint8_t first = input[position++];

    if (first < 0x80U) {
        std::size_t length = first;
        if (length > input.size() - position) {
            throw DerError("DER length exceeds remaining input");
        }
        return length;
    }

    if (first == 0x80U) {
        throw DerError("indefinite DER length is not permitted by DER");
    }

    std::size_t length_octets = static_cast<std::size_t>(first & 0x7FU);
    if (length_octets == 0 || length_octets > sizeof(std::size_t)) {
        throw DerError("unsupported DER length field size");
    }
    if (length_octets > input.size() - position) {
        throw DerError("truncated DER length field");
    }

    std::size_t length = 0;
    for (std::size_t i = 0; i < length_octets; ++i) {
        std::uint8_t byte = input[position++];
        if (i == 0 && byte == 0) {
            throw DerError("non-minimal DER length encoding");
        }
        if (length > (std::numeric_limits<std::size_t>::max() >> 8)) {
            throw DerError("DER length overflow");
        }
        length = (length << 8) | static_cast<std::size_t>(byte);
    }

    if (length < 0x80U) {
        throw DerError("non-minimal DER length encoding");
    }
    if (length > input.size() - position) {
        throw DerError("DER length exceeds remaining input");
    }
    return length;
}

Tlv Reader::next() {
    std::size_t start = position_;
    Tag tag = parse_tag(input_, position_);
    std::size_t length = parse_length(input_, position_);

    Tlv tlv;
    tlv.tag = tag;
    tlv.value = input_.subspan(position_, length);
    tlv.header_size = position_ - start;
    tlv.total_size = tlv.header_size + length;
    tlv.encoded = input_.subspan(start, tlv.total_size);
    position_ += length;
    return tlv;
}

void Reader::expect_end() const {
    if (position_ != input_.size()) {
        throw DerError("trailing bytes after DER value");
    }
}

std::vector<std::uint64_t> decode_oid_arcs(ByteSpan content) {
    if (content.empty()) {
        throw DerError("empty OBJECT IDENTIFIER content");
    }

    std::vector<std::uint64_t> arcs;
    std::uint8_t first = content[0];
    if (first < 40U) {
        arcs.push_back(0);
        arcs.push_back(first);
    } else if (first < 80U) {
        arcs.push_back(1);
        arcs.push_back(static_cast<std::uint64_t>(first) - 40U);
    } else {
        arcs.push_back(2);
        arcs.push_back(static_cast<std::uint64_t>(first) - 80U);
    }

    std::uint64_t arc = 0;
    bool arc_has_bytes = false;
    bool first_byte_of_arc = true;
    for (std::size_t i = 1; i < content.size(); ++i) {
        std::uint8_t byte = content[i];
        if (first_byte_of_arc && (byte & 0x80U) != 0 &&
            (byte & 0x7FU) == 0) {
            throw DerError("non-minimal OBJECT IDENTIFIER encoding");
        }
        first_byte_of_arc = false;
        arc_has_bytes = true;

        std::uint64_t payload = byte & 0x7FU;
        if (arc > (std::numeric_limits<std::uint64_t>::max() >> 7)) {
            throw DerError("OBJECT IDENTIFIER arc is too large");
        }
        arc = (arc << 7) | payload;

        if ((byte & 0x80U) == 0) {
            arcs.push_back(arc);
            arc = 0;
            arc_has_bytes = false;
            first_byte_of_arc = true;
        }
    }

    if (arc_has_bytes) {
        throw DerError("truncated OBJECT IDENTIFIER arc");
    }
    return arcs;
}

std::string oid_to_dotted(const std::vector<std::uint64_t>& arcs) {
    if (arcs.empty()) {
        throw DerError("cannot format empty OBJECT IDENTIFIER");
    }
    std::ostringstream output;
    output << arcs[0];
    for (std::size_t i = 1; i < arcs.size(); ++i) {
        output << '.' << arcs[i];
    }
    return output.str();
}

std::string encode_oid(const std::string& dotted_oid) {
    std::vector<std::uint64_t> arcs;
    std::size_t begin = 0;
    while (begin <= dotted_oid.size()) {
        std::size_t dot = dotted_oid.find('.', begin);
        std::string part = dotted_oid.substr(
            begin, dot == std::string::npos ? std::string::npos : dot - begin);
        if (part.empty() || !std::all_of(part.begin(), part.end(),
                                         [](char c) { return std::isdigit(static_cast<unsigned char>(c)); })) {
            throw DerError("invalid dotted OBJECT IDENTIFIER");
        }
        std::uint64_t value = 0;
        for (char c : part) {
            value = value * 10U + static_cast<std::uint64_t>(c - '0');
        }
        arcs.push_back(value);
        if (dot == std::string::npos) {
            break;
        }
        begin = dot + 1;
    }

    if (arcs.size() < 2 || arcs[0] > 2 ||
        (arcs[0] < 2 && arcs[1] > 39) ||
        (arcs[0] == 2 && arcs[1] > 175)) {
        throw DerError("invalid leading OBJECT IDENTIFIER arcs");
    }

    std::vector<std::uint8_t> content;
    std::uint64_t first_value = arcs[0] * 40U + arcs[1];
    if (first_value > 255U) {
        throw DerError("OBJECT IDENTIFIER leading byte overflow");
    }
    content.push_back(static_cast<std::uint8_t>(first_value));

    for (std::size_t i = 2; i < arcs.size(); ++i) {
        std::vector<std::uint8_t> encoded_arc;
        std::uint64_t value = arcs[i];
        do {
            encoded_arc.push_back(static_cast<std::uint8_t>(value & 0x7FU));
            value >>= 7;
        } while (value != 0);
        std::reverse(encoded_arc.begin(), encoded_arc.end());
        for (std::size_t j = 0; j < encoded_arc.size(); ++j) {
            std::uint8_t byte = encoded_arc[j];
            if (j + 1 < encoded_arc.size()) {
                byte |= 0x80U;
            }
            content.push_back(byte);
        }
    }

    return std::string(reinterpret_cast<const char*>(content.data()), content.size());
}

bool oid_equals(ByteSpan content, const char* dotted_oid) {
    try {
        return oid_to_dotted(decode_oid_arcs(content)) == dotted_oid;
    } catch (const DerError&) {
        return false;
    }
}

} // namespace nac::der
