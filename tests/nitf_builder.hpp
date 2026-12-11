#pragma once

#include <nitf/decoder.hpp>

#include <cstdint>
#include <cstring>
#include <stdexcept>
#include <string>
#include <string_view>
#include <vector>

namespace nitf_test {

using Bytes = std::vector<std::byte>;

class BinaryWriter {
public:
    const Bytes& data() const noexcept { return bytes_; }
    std::size_t size() const noexcept { return bytes_.size(); }

    void append_raw(const void* pointer, std::size_t length) {
        const auto* bytes = static_cast<const std::byte*>(pointer);
        bytes_.insert(bytes_.end(), bytes, bytes + length);
    }

    void append_bytes(const Bytes& value) {
        bytes_.insert(bytes_.end(), value.begin(), value.end());
    }

    void append_ascii(std::size_t width, std::string_view value, char padding = ' ') {
        if (value.size() > width) {
            throw std::invalid_argument("fixed ASCII field too long: width=" +
                                        std::to_string(width) + " value='" +
                                        std::string(value) + "'");
        }
        append_raw(value.data(), value.size());
        bytes_.insert(bytes_.end(), width - value.size(),
                      static_cast<std::byte>(static_cast<unsigned char>(padding)));
    }

    void append_decimal(std::size_t width, std::uint64_t value) {
        std::string text = std::to_string(value);
        if (text.size() > width) {
            throw std::invalid_argument("decimal field too wide");
        }
        bytes_.insert(bytes_.end(), width - text.size(), std::byte{'0'});
        append_raw(text.data(), text.size());
    }

    void patch_decimal(std::size_t offset, std::size_t width, std::uint64_t value) {
        std::string text = std::to_string(value);
        if (offset + width > bytes_.size() || text.size() > width) {
            throw std::invalid_argument("cannot patch decimal field");
        }
        for (std::size_t i = 0; i < width - text.size(); ++i) {
            bytes_[offset + i] = std::byte{'0'};
        }
        std::memcpy(bytes_.data() + offset + width - text.size(), text.data(), text.size());
    }

private:
    Bytes bytes_;
};

inline Bytes make_tre(std::string tag, std::string payload) {
    if (tag.size() != 6U) {
        throw std::invalid_argument("TRE tag must be six bytes");
    }
    BinaryWriter writer;
    writer.append_raw(tag.data(), tag.size());
    writer.append_decimal(5U, payload.size());
    writer.append_raw(payload.data(), payload.size());
    return writer.data();
}

inline Bytes make_tre_stream(const std::vector<Bytes>& records) {
    Bytes result;
    for (const Bytes& record : records) {
        result.insert(result.end(), record.begin(), record.end());
    }
    return result;
}

inline Bytes make_header_tre_container(const std::vector<Bytes>& records) {
    if (records.empty()) {
        return Bytes(5U, std::byte{'0'});
    }
    const Bytes body = make_tre_stream(records);
    BinaryWriter writer;
    writer.append_decimal(5U, static_cast<std::uint64_t>(body.size() + 3U));
    writer.append_decimal(3U, 0U);
    writer.append_bytes(body);
    return writer.data();
}

inline void append_security_block(BinaryWriter& writer) {
    writer.append_ascii(1U, "U");
    writer.append_ascii(2U, "US");
    writer.append_ascii(11U, "");
    writer.append_ascii(2U, "");
    writer.append_ascii(20U, "");
    writer.append_ascii(2U, "");
    writer.append_ascii(8U, "");
    writer.append_ascii(4U, "");
    writer.append_ascii(1U, "");
    writer.append_ascii(8U, "");
    writer.append_ascii(43U, "");
    writer.append_ascii(1U, "");
    writer.append_ascii(26U, "");
    writer.append_ascii(1U, "");
    writer.append_ascii(20U, "");
    writer.append_ascii(1U, "");
    writer.append_ascii(8U, "");
    writer.append_ascii(15U, "");
}

struct TestSegment {
    nitf::SegmentKind kind = nitf::SegmentKind::Image;
    std::string identifier;
    Bytes data;
    std::vector<Bytes> user_tres;
    std::vector<Bytes> extended_tres;
    bool des_overflow = false;
};

struct TestFile {
    std::vector<TestSegment> segments;
    std::vector<Bytes> file_user_tres;
    std::vector<Bytes> file_extended_tres;
};

inline Bytes build_segment_subheader(const TestSegment& segment) {
    BinaryWriter writer;

    switch (segment.kind) {
    case nitf::SegmentKind::Image:
        writer.append_ascii(2U, "IM");
        writer.append_ascii(10U, segment.identifier);
        writer.append_ascii(14U, "20261212000000");
        writer.append_ascii(17U, "TARGET000000000CC");
        writer.append_ascii(80U, "IMAGE-ID2");
        append_security_block(writer);
        writer.append_ascii(1U, "0");
        writer.append_ascii(42U, "TEST-SOURCE");
        writer.append_ascii(8U, "00000064");
        writer.append_ascii(8U, "00000064");
        writer.append_ascii(3U, "U8");
        writer.append_ascii(8U, "MONO    ");
        writer.append_ascii(8U, "MS      ");
        writer.append_ascii(2U, "08");
        writer.append_ascii(1U, "1");
        writer.append_ascii(1U, " ");
        writer.append_ascii(3U, "000");
        writer.append_ascii(80U, "test image comment");
        writer.append_ascii(1U, "3");
        writer.append_ascii(8U, "R       ");
        writer.append_ascii(6U, "      ");
        writer.append_ascii(1U, "N");
        writer.append_ascii(3U, "   ");
        writer.append_ascii(1U, "0");
        writer.append_ascii(1U, "0");
        writer.append_ascii(1U, "P");
        writer.append_ascii(4U, "0001");
        writer.append_ascii(4U, "0001");
        writer.append_ascii(4U, "0064");
        writer.append_ascii(4U, "0064");
        writer.append_ascii(2U, "08");
        writer.append_ascii(3U, "001");
        writer.append_ascii(3U, "000");
        writer.append_ascii(10U, "0000000000");
        writer.append_ascii(4U, "1.00");
        writer.append_ascii(2U, "NC");
        if (!segment.user_tres.empty()) {
            writer.append_bytes(make_header_tre_container(segment.user_tres));
        }
        if (!segment.extended_tres.empty()) {
            writer.append_bytes(make_header_tre_container(segment.extended_tres));
        }
        break;

    case nitf::SegmentKind::Graphic:
        writer.append_ascii(2U, "SY");
        writer.append_ascii(10U, segment.identifier);
        writer.append_ascii(20U, "TEST-GRAPHIC");
        append_security_block(writer);
        writer.append_ascii(1U, "0");
        writer.append_ascii(4U, "0000");
        writer.append_ascii(3U, "001");
        writer.append_ascii(3U, "000");
        writer.append_ascii(10U, "0000000000");
        writer.append_ascii(14U, "20261212000000");
        writer.append_ascii(3U, "CGM");
        if (!segment.extended_tres.empty()) {
            writer.append_bytes(make_header_tre_container(segment.extended_tres));
        }
        break;

    case nitf::SegmentKind::Text:
        writer.append_ascii(2U, "TE");
        writer.append_ascii(7U, segment.identifier);
        writer.append_decimal(3U, 1U);
        writer.append_ascii(14U, "20261212000000");
        writer.append_ascii(80U, "TEST-TEXT-TITLE");
        append_security_block(writer);
        writer.append_ascii(1U, "0");
        writer.append_ascii(3U, "TX");
        if (!segment.extended_tres.empty()) {
            writer.append_bytes(make_header_tre_container(segment.extended_tres));
        }
        break;

    case nitf::SegmentKind::DataExtension:
        writer.append_ascii(2U, "DE");
        writer.append_ascii(25U, segment.identifier.empty() ? "TEST_DES" : segment.identifier);
        writer.append_decimal(2U, 1U);
        append_security_block(writer);
        writer.append_ascii(5U, "00000");
        writer.append_ascii(40U, "DES user padding");
        break;

    case nitf::SegmentKind::ReservedExtension:
        writer.append_ascii(2U, "RE");
        writer.append_ascii(25U, segment.identifier.empty() ? "TEST_RES" : segment.identifier);
        writer.append_decimal(2U, 1U);
        append_security_block(writer);
        writer.append_ascii(40U, "RES user padding");
        break;
    }

    return writer.data();
}

inline Bytes build_nitf(const TestFile& file) {
    std::vector<const TestSegment*> groups[5];
    for (const TestSegment& segment : file.segments) {
        groups[static_cast<std::size_t>(segment.kind)].push_back(&segment);
    }

    BinaryWriter header;
    header.append_ascii(4U, "NITF");
    header.append_ascii(5U, "02.10");
    header.append_decimal(2U, 6U);
    header.append_ascii(4U, "BF01");
    header.append_ascii(10U, "STATION01");
    header.append_ascii(14U, "20261212000000");
    header.append_ascii(80U, "PAIR-WISE NITF TEST");
    append_security_block(header);
    header.append_decimal(5U, 0U);
    header.append_decimal(5U, 0U);
    header.append_ascii(1U, "0");
    header.append_bytes(Bytes{std::byte{0}, std::byte{0}, std::byte{0}});
    header.append_ascii(24U, "NITF TEST ORG");
    header.append_ascii(18U, "555-0100");

    if (header.size() != 349U) {
        throw std::runtime_error("NITF fixed prefix has unexpected size");
    }
    header.append_decimal(12U, 0U); // FL patched later.
    header.append_decimal(6U, 0U);  // HL patched later.

    header.append_decimal(3U, groups[0].size());
    for (std::size_t i = 0; i < groups[0].size(); ++i) {
        const Bytes subheader = build_segment_subheader(*groups[0][i]);
        const Bytes payload = groups[0][i]->data;
        header.append_decimal(6U, subheader.size());
        header.append_decimal(10U, payload.size());
    }

    header.append_decimal(3U, groups[1].size());
    for (std::size_t i = 0; i < groups[1].size(); ++i) {
        const Bytes subheader = build_segment_subheader(*groups[1][i]);
        header.append_decimal(4U, subheader.size());
        header.append_decimal(6U, groups[1][i]->data.size());
    }

    header.append_decimal(3U, 0U); // NUMX reserved.

    header.append_decimal(3U, groups[2].size());
    for (std::size_t i = 0; i < groups[2].size(); ++i) {
        const Bytes subheader = build_segment_subheader(*groups[2][i]);
        header.append_decimal(4U, subheader.size());
        header.append_decimal(5U, groups[2][i]->data.size());
    }

    header.append_decimal(3U, groups[3].size());
    for (std::size_t i = 0; i < groups[3].size(); ++i) {
        const TestSegment& segment = *groups[3][i];
        const Bytes subheader = build_segment_subheader(segment);
        Bytes payload = segment.data;
        if (segment.des_overflow && !segment.extended_tres.empty()) {
            payload = make_tre_stream(segment.extended_tres);
        }
        header.append_decimal(4U, subheader.size());
        header.append_decimal(9U, payload.size());
    }

    header.append_decimal(3U, groups[4].size());
    for (std::size_t i = 0; i < groups[4].size(); ++i) {
        const Bytes subheader = build_segment_subheader(*groups[4][i]);
        header.append_decimal(4U, subheader.size());
        header.append_decimal(7U, groups[4][i]->data.size());
    }

    header.append_bytes(make_header_tre_container(file.file_user_tres));
    header.append_bytes(make_header_tre_container(file.file_extended_tres));

    const std::uint64_t header_length = header.size();
    std::uint64_t file_length = header_length;
    for (std::size_t kind = 0; kind < 5; ++kind) {
        for (std::size_t i = 0; i < groups[kind].size(); ++i) {
            const TestSegment& segment = *groups[kind][i];
            const Bytes subheader = build_segment_subheader(segment);
            Bytes payload = segment.data;
            if (kind == 3 && segment.des_overflow && !segment.extended_tres.empty()) {
                payload = make_tre_stream(segment.extended_tres);
            }
            file_length += static_cast<std::uint64_t>(subheader.size() + payload.size());
        }
    }

    header.patch_decimal(349U, 12U, file_length);
    header.patch_decimal(361U, 6U, header_length);

    Bytes result = header.data();
    for (std::size_t kind = 0; kind < 5; ++kind) {
        for (const TestSegment* segment : groups[kind]) {
            Bytes subheader = build_segment_subheader(*segment);
            Bytes payload = segment->data;
            if (kind == 3 && segment->des_overflow && !segment->extended_tres.empty()) {
                payload = make_tre_stream(segment->extended_tres);
            }
            result.insert(result.end(), subheader.begin(), subheader.end());
            result.insert(result.end(), payload.begin(), payload.end());
        }
    }
    return result;
}

inline Bytes repeating_bytes(std::size_t length, std::byte value) {
    return Bytes(length, value);
}

} // namespace nitf_test
