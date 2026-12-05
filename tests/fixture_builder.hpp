// Test-only fixture builder: assembles structurally valid Apple UDIF-like
// images (DataFork payloads + XML plist with base64 blkx/mish tables +
// big-endian 512-byte koly trailer) and lets tests corrupt every field.
// Header-only; uses only the C++17 standard library plus the public header.

#ifndef UDIF_GUARD_TESTS_FIXTURE_BUILDER_HPP
#define UDIF_GUARD_TESTS_FIXTURE_BUILDER_HPP

#include "udif_guard/udif_guard.hpp"

#include <cstdint>
#include <cstring>
#include <string>
#include <vector>

namespace dmgtest {

using Bytes = std::vector<std::uint8_t>;

// Wire offsets inside the 512-byte koly trailer.
constexpr std::size_t kKolyOffMagic = 0;
constexpr std::size_t kKolyOffVersion = 4;
constexpr std::size_t kKolyOffHeaderSize = 8;
constexpr std::size_t kKolyOffDataForkOffset = 24;
constexpr std::size_t kKolyOffDataForkLength = 32;
constexpr std::size_t kKolyOffXmlOffset = 352;
constexpr std::size_t kKolyOffXmlLength = 360;
constexpr std::size_t kKolyOffReserved1 = 368;  // Contract SectorCount slot.

inline void put_be32(Bytes& buffer, std::size_t offset, std::uint32_t value) {
    buffer[offset + 0] = static_cast<std::uint8_t>((value >> 24) & 0xFFu);
    buffer[offset + 1] = static_cast<std::uint8_t>((value >> 16) & 0xFFu);
    buffer[offset + 2] = static_cast<std::uint8_t>((value >> 8) & 0xFFu);
    buffer[offset + 3] = static_cast<std::uint8_t>(value & 0xFFu);
}

inline void put_be64(Bytes& buffer, std::size_t offset, std::uint64_t value) {
    for (int i = 7; i >= 0; --i) {
        buffer[offset + static_cast<std::size_t>(7 - i)] =
            static_cast<std::uint8_t>((value >> (8 * i)) & 0xFFu);
    }
}

inline void push_be32(Bytes& buffer, std::uint32_t value) {
    const std::size_t at = buffer.size();
    buffer.resize(at + 4);
    put_be32(buffer, at, value);
}

inline void push_be64(Bytes& buffer, std::uint64_t value) {
    const std::size_t at = buffer.size();
    buffer.resize(at + 8);
    put_be64(buffer, at, value);
}

inline std::string base64_encode(const Bytes& input, bool wrap_lines = true) {
    static const char kAlphabet[] =
        "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    std::string output;
    std::size_t line_length = 0;
    auto emit = [&](char ch) {
        output.push_back(ch);
        if (wrap_lines && ++line_length == 76) {
            output.push_back('\n');
            line_length = 0;
        }
    };

    for (std::size_t i = 0; i < input.size(); i += 3) {
        std::uint32_t triple = static_cast<std::uint32_t>(input[i]) << 16;
        const std::size_t remaining = input.size() - i;
        if (remaining > 1) {
            triple |= static_cast<std::uint32_t>(input[i + 1]) << 8;
        }
        if (remaining > 2) {
            triple |= static_cast<std::uint32_t>(input[i + 2]);
        }
        emit(kAlphabet[(triple >> 18) & 0x3F]);
        emit(kAlphabet[(triple >> 12) & 0x3F]);
        emit(remaining > 1 ? kAlphabet[(triple >> 6) & 0x3F] : '=');
        emit(remaining > 2 ? kAlphabet[triple & 0x3F] : '=');
    }
    if (wrap_lines && !output.empty() && output.back() != '\n') {
        output.push_back('\n');
    }
    return output;
}

// One 40-byte mish block descriptor specification.
struct ChunkSpec {
    std::uint32_t type = udif_guard::kChunkRaw;
    std::uint64_t sector_offset = 0;
    std::uint64_t sector_count = 0;
    std::uint64_t compressed_offset = 0;
    std::uint64_t compressed_length = 0;
};

// Builds a binary mish blob (72-byte header + 40-byte entries).
inline Bytes build_mish(const std::vector<ChunkSpec>& chunks,
                        std::uint64_t first_sector = 0,
                        std::uint64_t table_sector_count = 0,
                        std::uint32_t declared_count = 0,
                        bool append_end_marker = true,
                        std::uint32_t end_type = udif_guard::kChunkEndMarker,
                        std::uint32_t data_start = 0,
                        std::size_t resize_to = static_cast<std::size_t>(-1)) {
    Bytes mish(udif_guard::kMishHeaderSize, 0);
    put_be32(mish, 0, udif_guard::kMishMagic);
    put_be32(mish, 4, 1);  // mish version
    put_be64(mish, 8, first_sector);

    std::uint64_t auto_table_count = table_sector_count;
    if (auto_table_count == 0) {
        for (const ChunkSpec& chunk : chunks) {
            std::uint64_t end = chunk.sector_offset + chunk.sector_count;
            if (end > auto_table_count) auto_table_count = end;
        }
    }
    put_be64(mish, 16, auto_table_count);
    put_be32(mish, 24, data_start);
    put_be32(mish, 28, 0);  // buffers_needed
    const std::uint32_t count =
        declared_count != 0
            ? declared_count
            : static_cast<std::uint32_t>(chunks.size() +
                                         (append_end_marker ? 1 : 0));
    put_be32(mish, 32, count);  // NumberOfBlockChunks
    put_be32(mish, 36, 0);     // reserved
    // checksum[32] stays zero.

    for (const ChunkSpec& chunk : chunks) {
        const std::size_t at = mish.size();
        mish.resize(at + udif_guard::kChunkEntrySize);
        put_be32(mish, at + 0, chunk.type);
        put_be32(mish, at + 4, 0);  // reserved
        put_be64(mish, at + 8, chunk.sector_offset);
        put_be64(mish, at + 16, chunk.sector_count);
        put_be64(mish, at + 24, chunk.compressed_offset);
        put_be64(mish, at + 32, chunk.compressed_length);
    }

    if (append_end_marker) {
        const std::size_t at = mish.size();
        mish.resize(at + udif_guard::kChunkEntrySize, 0);
        put_be32(mish, at + 0, end_type);
    }

    if (resize_to != static_cast<std::size_t>(-1) && resize_to < mish.size()) {
        mish.resize(resize_to);
    }
    return mish;
}

// Builds the Apple-style XML plist wrapper containing one <data> per blkx.
inline std::string build_plist(const std::vector<Bytes>& mish_blobs,
                               bool include_partition_plist = false) {
    std::string xml =
        "<?xml version=\"1.0\" encoding=\"UTF-8\"?>\n"
        "<!DOCTYPE plist PUBLIC \"-//Apple//DTD PLIST 1.0//EN\" "
        "\"http://www.apple.com/DTDs/PropertyList-1.0.dtd\">\n"
        "<plist version=\"1.0\">\n<dict>\n"
        "  <key>resource-fork</key>\n  <dict>\n"
        "    <key>blkx</key>\n    <array>\n";

    for (std::size_t i = 0; i < mish_blobs.size(); ++i) {
        xml += "      <dict>\n";
        xml += "        <key>Attributes</key>\n        <integer>0</integer>\n";
        xml += "        <key>CFName</key>\n        <string>UDIF Guard " +
               std::to_string(i) + "</string>\n";
        xml += "        <key>Data</key>\n        <data>\n";
        xml += base64_encode(mish_blobs[i]);
        xml += "        </data>\n";
        xml += "        <key>ID</key>\n        <integer>" +
               std::to_string(i) + "</integer>\n";
        xml += "        <key>Name</key>\n        <string>block-table-" +
               std::to_string(i) + "</string>\n";
        xml += "      </dict>\n";
    }

    xml += "    </array>\n";

    if (include_partition_plist) {
        const Bytes fake_plist = {'<', '?', 'x', 'm', 'l', ' ', 'v', 'e',
                                  'r', 's', 'i', 'o', 'n', '=', '"', '1',
                                  '.', '0', '"', '?'};
        xml += "    <key>plst</key>\n    <array>\n";
        xml += "      <dict>\n        <key>Data</key>\n        <data>\n";
        xml += base64_encode(fake_plist);
        xml += "        </data>\n      </dict>\n";
        xml += "    </array>\n";
    }

    xml += "  </dict>\n</dict>\n</plist>\n";
    return xml;
}

// Fluent image assembler. The default layout is:
//   [DataFork bytes][XML plist bytes][512-byte koly trailer]
// with the koly ranges pointing exactly at the first two regions.
class ImageBuilder {
public:
    Bytes data_fork;
    std::vector<Bytes> mish_blobs;
    std::string xml_override;  // When non-empty, used instead of build_plist().

    std::uint32_t koly_magic = udif_guard::kKolyMagic;
    std::uint32_t koly_version = udif_guard::kKolyVersion;
    std::uint32_t koly_header_size = udif_guard::kKolyTrailerSize;
    std::uint64_t data_fork_offset = 0;
    std::uint64_t data_fork_length_override = kLengthAuto;
    std::uint64_t xml_offset_override = kLengthAuto;
    std::uint64_t xml_length_override = kLengthAuto;
    std::uint64_t sector_count = 0;  // 0 => derive from mish table spans.
    bool include_partition_plist = false;

    static constexpr std::uint64_t kLengthAuto =
        static_cast<std::uint64_t>(-1);

    std::uint64_t add_payload(const Bytes& payload) {
        const std::uint64_t offset = static_cast<std::uint64_t>(
            data_fork.size());
        data_fork.insert(data_fork.end(), payload.begin(), payload.end());
        return offset;
    }

    std::uint64_t add_pattern_payload(std::uint64_t length,
                                      std::uint8_t seed) {
        Bytes payload(static_cast<std::size_t>(length));
        for (std::size_t i = 0; i < payload.size(); ++i) {
            payload[i] = static_cast<std::uint8_t>(
                seed + static_cast<std::uint8_t>(i & 0xFFu));
        }
        return add_payload(payload);
    }

    void add_mish(const Bytes& mish) { mish_blobs.push_back(mish); }

    Bytes build() const {
        const std::string xml =
            xml_override.empty()
                ? build_plist(mish_blobs, include_partition_plist)
                : xml_override;
        const Bytes xml_bytes(xml.begin(), xml.end());

        Bytes image;
        image.reserve(data_fork.size() + xml_bytes.size() +
                      udif_guard::kKolyTrailerSize);
        image.insert(image.end(), data_fork.begin(), data_fork.end());
        const std::uint64_t xml_offset = static_cast<std::uint64_t>(
            image.size());
        image.insert(image.end(), xml_bytes.begin(), xml_bytes.end());
        const std::uint64_t trailer_offset = static_cast<std::uint64_t>(
            image.size());

        Bytes koly(udif_guard::kKolyTrailerSize, 0);
        put_be32(koly, kKolyOffMagic, koly_magic);
        put_be32(koly, kKolyOffVersion, koly_version);
        put_be32(koly, kKolyOffHeaderSize, koly_header_size);
        put_be64(koly, kKolyOffDataForkOffset, data_fork_offset);
        put_be64(koly, kKolyOffDataForkLength,
                 data_fork_length_override == kLengthAuto
                     ? static_cast<std::uint64_t>(data_fork.size())
                     : data_fork_length_override);
        put_be64(koly, kKolyOffXmlOffset,
                 xml_offset_override == kLengthAuto ? xml_offset
                                                     : xml_offset_override);
        put_be64(koly, kKolyOffXmlLength,
                 xml_length_override == kLengthAuto
                     ? static_cast<std::uint64_t>(xml_bytes.size())
                     : xml_length_override);

        std::uint64_t sector_count_written = sector_count;
        if (sector_count_written == 0) {
            for (const Bytes& mish : mish_blobs) {
                if (mish.size() >= 24) {
                    const std::uint64_t first =
                        (static_cast<std::uint64_t>(mish[8]) << 56) |
                        (static_cast<std::uint64_t>(mish[9]) << 48) |
                        (static_cast<std::uint64_t>(mish[10]) << 40) |
                        (static_cast<std::uint64_t>(mish[11]) << 32) |
                        (static_cast<std::uint64_t>(mish[12]) << 24) |
                        (static_cast<std::uint64_t>(mish[13]) << 16) |
                        (static_cast<std::uint64_t>(mish[14]) << 8) |
                        static_cast<std::uint64_t>(mish[15]);
                    const std::uint64_t count =
                        (static_cast<std::uint64_t>(mish[16]) << 56) |
                        (static_cast<std::uint64_t>(mish[17]) << 48) |
                        (static_cast<std::uint64_t>(mish[18]) << 40) |
                        (static_cast<std::uint64_t>(mish[19]) << 32) |
                        (static_cast<std::uint64_t>(mish[20]) << 24) |
                        (static_cast<std::uint64_t>(mish[21]) << 16) |
                        (static_cast<std::uint64_t>(mish[22]) << 8) |
                        static_cast<std::uint64_t>(mish[23]);
                    if (first + count > sector_count_written) {
                        sector_count_written = first + count;
                    }
                }
            }
        }
        put_be64(koly, kKolyOffReserved1, sector_count_written);

        image.insert(image.end(), koly.begin(), koly.end());
        (void)trailer_offset;
        return image;
    }
};

// Patches a field inside the koly trailer of a built image.
inline void patch_koly32(Bytes& image, std::size_t field_offset,
                         std::uint32_t value) {
    const std::size_t at = image.size() - udif_guard::kKolyTrailerSize +
                           field_offset;
    put_be32(image, at, value);
}

inline void patch_koly64(Bytes& image, std::size_t field_offset,
                         std::uint64_t value) {
    const std::size_t at = image.size() - udif_guard::kKolyTrailerSize +
                           field_offset;
    put_be64(image, at, value);
}

}  // namespace dmgtest

#endif  // UDIF_GUARD_TESTS_FIXTURE_BUILDER_HPP
