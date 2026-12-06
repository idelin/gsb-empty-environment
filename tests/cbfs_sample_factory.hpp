// Constructs the legal minimal CBFS image and every targeted malformed sample.
// Shared by the unit tests and the cbfs-make-samples tool so that the samples
// exercised by the test suite are exactly the ones a reviewer can audit on disk.
#pragma once

#include "cbfs_audit/cbfs_audit.hpp"
#include "cbfs_format.hpp"

#include <algorithm>
#include <array>
#include <cstdint>
#include <cstring>
#include <map>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

namespace cbfs_samples {

constexpr std::size_t kImageSize = 4096;
constexpr std::uint32_t kAlign = 64;

inline std::vector<std::uint8_t> bytesOf(const std::string& text) {
    return std::vector<std::uint8_t>(text.data(), text.data() + text.size());
}

inline std::vector<std::uint8_t> be32Bytes(std::uint32_t value) {
    std::vector<std::uint8_t> out(4);
    cbfs_audit::detail::writeBe32(out.data(), value);
    return out;
}

inline std::vector<std::uint8_t> concatBytes(std::vector<std::uint8_t> first,
                                              const std::vector<std::uint8_t>& second) {
    first.insert(first.end(), second.begin(), second.end());
    return first;
}

// Serialize a cbfs_stage (all big-endian, packed, 28 bytes).
inline void writeStageHeader(std::uint8_t* p, std::uint32_t compression,
                             std::uint64_t entry, std::uint64_t load,
                             std::uint32_t length, std::uint32_t memlen) {
    using cbfs_audit::detail::writeBe32;
    using cbfs_audit::detail::writeBe64;
    writeBe32(p + 0, compression);
    writeBe64(p + 4, entry);
    writeBe64(p + 12, load);
    writeBe32(p + 20, length);
    writeBe32(p + 24, memlen);
}

class ImageWriter {
public:
    explicit ImageWriter(std::size_t size = kImageSize, std::uint8_t fill = 0xFF)
        : image_(size, fill) {}
    explicit ImageWriter(std::vector<std::uint8_t> initial) : image_(std::move(initial)) {}

    std::vector<std::uint8_t>& bytes() { return image_; }
    const std::vector<std::uint8_t>& bytes() const { return image_; }
    std::size_t size() const { return image_.size(); }

    static std::size_t alignUp(std::size_t value, std::size_t alignment) {
        return (value + alignment - 1) / alignment * alignment;
    }

    void putByte(std::size_t offset, std::uint8_t value) {
        check(offset + 1);
        image_[offset] = value;
    }
    void putBe32(std::size_t offset, std::uint32_t value) {
        check(offset + 4);
        cbfs_audit::detail::writeBe32(image_.data() + offset, value);
    }
    void putBe64(std::size_t offset, std::uint64_t value) {
        check(offset + 8);
        cbfs_audit::detail::writeBe64(image_.data() + offset, value);
    }
    void writeRaw(std::size_t offset, const void* source, std::size_t length) {
        check(offset + length);
        std::memcpy(image_.data() + offset, source, length);
    }
    void fillRange(std::size_t offset, std::size_t length, std::uint8_t value) {
        check(offset + length);
        std::fill(image_.begin() + static_cast<std::ptrdiff_t>(offset),
                  image_.begin() + static_cast<std::ptrdiff_t>(offset + length), value);
    }

    void writeMasterHeader(std::size_t offset, std::uint32_t magic,
                           std::uint32_t version, std::uint32_t rom_size,
                           std::uint32_t bootblock_size, std::uint32_t align,
                           std::uint32_t first_file_offset) {
        check(offset + cbfs_audit::detail::kMasterHeaderSize);
        putBe32(offset + 0, magic);
        putBe32(offset + 4, version);
        putBe32(offset + 8, rom_size);
        putBe32(offset + 12, bootblock_size);
        putBe32(offset + 16, align);
        putBe32(offset + 20, first_file_offset);
        putBe32(offset + 24, 0);
        putBe32(offset + 28, 0);
    }

    void writeTrailingPointer(std::uint32_t value) {
        putBe32(image_.size() - 4, value);
    }

    struct AttrSpec {
        std::uint32_t tag = cbfs_audit::detail::kAttrTagCompression;
        std::vector<std::uint8_t> payload;
        // -1 = derive length from payload (aligned to 4); >= 0 overrides the
        // declared length on the wire (0 builds a zero-stride cycle sample).
        std::int64_t declared_length = -1;
    };

    struct FileSpec {
        std::string name;
        std::uint32_t type = cbfs_audit::detail::kFileTypeRaw;
        std::vector<std::uint8_t> data;
        std::vector<AttrSpec> attrs;
        std::uint32_t data_length_override = 0;  // cbfs_file.len
        std::uint32_t data_offset_override = 0; // cbfs_file.offset (rel. header)
        bool raw_name_area = false;
        std::vector<std::uint8_t> name_bytes;   // Exact name region (no NUL added).
        std::array<std::uint8_t, 8> magic = {'L', 'A', 'R', 'C', 'H', 'I', 'V', 'E'};
    };

    struct WrittenFile {
        std::size_t header_offset;
        std::size_t data_abs;
        std::uint32_t data_offset;
        std::uint32_t data_length;
        std::uint32_t attribute_offset;
    };

    WrittenFile writeFile(std::size_t offset, const FileSpec& spec) {
        check(offset + cbfs_audit::detail::kFileHeaderSize);

        std::vector<std::uint8_t> name_region;
        if (spec.raw_name_area) {
            name_region = spec.name_bytes;
        } else {
            name_region.assign(spec.name.data(), spec.name.data() + spec.name.size());
            name_region.push_back(0);
        }

        std::size_t layout_cursor = cbfs_audit::detail::kFileHeaderSize + name_region.size();
        std::uint32_t attribute_offset = 0;

        if (!spec.attrs.empty()) {
            attribute_offset = static_cast<std::uint32_t>(alignUp(layout_cursor, 4));
            std::size_t relative = attribute_offset;
            for (const AttrSpec& attr : spec.attrs) {
                const std::size_t attr_offset_abs = offset + relative;
                const std::uint32_t declared =
                    attr.declared_length >= 0
                        ? static_cast<std::uint32_t>(attr.declared_length)
                        : static_cast<std::uint32_t>(
                              alignUp(cbfs_audit::detail::kAttributeHeaderSize +
                                          attr.payload.size(),
                                      cbfs_audit::detail::kAttributeAlign));
                putBe32(attr_offset_abs + 0, attr.tag);
                putBe32(attr_offset_abs + 4, declared);
                if (!attr.payload.empty()) {
                    writeRaw(attr_offset_abs + 8, attr.payload.data(), attr.payload.size());
                }
                // Packing stride follows the physical bytes (rounded to 4); a
                // lying declared length is what the auditor must catch.
                relative += alignUp(cbfs_audit::detail::kAttributeHeaderSize +
                                        attr.payload.size(),
                                    cbfs_audit::detail::kAttributeAlign);
            }
            layout_cursor = relative;
        }

        const std::uint32_t data_offset =
            spec.data_offset_override != 0
                ? spec.data_offset_override
                : static_cast<std::uint32_t>(alignUp(layout_cursor, 4));
        const std::uint32_t data_length =
            spec.data_length_override != 0 ? spec.data_length_override
                                            : static_cast<std::uint32_t>(spec.data.size());

        writeRaw(offset, spec.magic.data(), spec.magic.size());
        putBe32(offset + 8, data_length);
        putBe32(offset + 12, spec.type);
        putBe32(offset + 16, attribute_offset);
        putBe32(offset + 20, data_offset);
        writeRaw(offset + cbfs_audit::detail::kFileHeaderSize, name_region.data(),
                 name_region.size());
        if (!spec.data.empty()) {
            writeRaw(offset + data_offset, spec.data.data(), spec.data.size());
        }

        WrittenFile written;
        written.header_offset = offset;
        written.data_abs = offset + data_offset;
        written.data_offset = data_offset;
        written.data_length = data_length;
        written.attribute_offset = attribute_offset;
        check(written.data_abs + data_length);
        return written;
    }

private:
    void check(std::size_t end) const {
        if (end > image_.size()) {
            throw std::runtime_error("sample builder write out of bounds");
        }
    }

    std::vector<std::uint8_t> image_;
};

// ---------------------------------------------------------------------------
// Legal minimal CBFS image: modern LARA master header at region base, four
// files (plain raw, compressed raw with a sane COMPRESSION attribute, a stage
// with inline cbfs_stage, and an (empty) filler). Must audit with zero findings.
// ---------------------------------------------------------------------------
inline std::vector<std::uint8_t> legalModern() {
    ImageWriter writer(kImageSize, 0xFF);
    writer.writeMasterHeader(0, cbfs_audit::detail::kMasterMagicModern,
                             cbfs_audit::detail::kModernHeaderVersionV2, kImageSize, 0,
                             kAlign, kAlign);

    std::size_t cursor = kAlign;

    ImageWriter::FileSpec hello;
    hello.name = "hello.txt";
    hello.type = cbfs_audit::detail::kFileTypeRaw;
    hello.data = bytesOf("Hello, CBFS audit!\n");
    const auto w1 = writer.writeFile(cursor, hello);
    cursor = ImageWriter::alignUp(w1.header_offset + w1.data_offset + w1.data_length,
                                  kAlign);

    ImageWriter::FileSpec config;
    config.name = "etc/cfg.bin"; // Ordinary '/' hierarchy separator is legal.
    config.type = cbfs_audit::detail::kFileTypeRaw;
    config.data = {0x10, 0x20, 0x30, 0x40, 0x50, 0x60, 0x70, 0x80};
    ImageWriter::AttrSpec compression;
    compression.tag = cbfs_audit::detail::kAttrTagCompression;
    compression.payload = be32Bytes(cbfs_audit::detail::kCompressionLz4);
    const auto declared_size = be32Bytes(64); // 64 / 8 = 8x, well under budget.
    compression.payload.insert(compression.payload.end(), declared_size.begin(),
                                declared_size.end());
    config.attrs.push_back(compression);
    const auto w2 = writer.writeFile(cursor, config);
    cursor = ImageWriter::alignUp(w2.header_offset + w2.data_offset + w2.data_length,
                                  kAlign);

    ImageWriter::FileSpec stage_file;
    stage_file.name = "fallback/romstage";
    stage_file.type = cbfs_audit::detail::kFileTypeStage;
    std::vector<std::uint8_t> stage_data(cbfs_audit::detail::kStageHeaderSize + 32, 0);
    writeStageHeader(stage_data.data(), cbfs_audit::detail::kCompressionNone,
                     0x00100000ULL, 0x00100000ULL, 32, 32);
    for (int i = 0; i < 32; ++i) {
        stage_data[cbfs_audit::detail::kStageHeaderSize + i] =
            static_cast<std::uint8_t>(0x5A + (i & 0x0F));
    }
    stage_file.data = std::move(stage_data);
    const auto w3 = writer.writeFile(cursor, stage_file);
    cursor = ImageWriter::alignUp(w3.header_offset + w3.data_offset + w3.data_length,
                                  kAlign);

    ImageWriter::FileSpec empty;
    empty.name = "(empty)";
    empty.type = cbfs_audit::detail::kFileTypeNull;
    const std::uint32_t empty_metadata = 32; // alignUp(24 + len("(empty)")+1, 4)
    empty.data_length_override =
        static_cast<std::uint32_t>(kImageSize - (cursor + empty_metadata));
    writer.writeFile(cursor, empty);

    return writer.bytes();
}

// Legal image whose master header is reached through a tail relative pointer.
inline std::vector<std::uint8_t> legalRelativePointer() {
    ImageWriter writer(kImageSize, 0xFF);
    constexpr std::size_t kHeaderOffset = 0x80;
    constexpr std::size_t kFirstFile = 0x100;
    writer.writeMasterHeader(kHeaderOffset, cbfs_audit::detail::kMasterMagicModern,
                             cbfs_audit::detail::kModernHeaderVersionV2, kImageSize, 0,
                             kAlign, static_cast<std::uint32_t>(kFirstFile));

    std::size_t cursor = kFirstFile;
    ImageWriter::FileSpec hello;
    hello.name = "ptr/hello.txt";
    hello.data = bytesOf("pointer-discovered CBFS\n");
    const auto w1 = writer.writeFile(cursor, hello);
    cursor = ImageWriter::alignUp(w1.header_offset + w1.data_offset + w1.data_length,
                                  kAlign);

    ImageWriter::FileSpec stage_file;
    stage_file.name = "ptr/romstage";
    stage_file.type = cbfs_audit::detail::kFileTypeStage;
    std::vector<std::uint8_t> stage_data(cbfs_audit::detail::kStageHeaderSize + 16, 0);
    writeStageHeader(stage_data.data(), cbfs_audit::detail::kCompressionNone,
                     0x200000, 0x200000, 16, 16);
    stage_file.data = std::move(stage_data);
    const auto w2 = writer.writeFile(cursor, stage_file);
    cursor = ImageWriter::alignUp(w2.header_offset + w2.data_offset + w2.data_length,
                                  kAlign);

    ImageWriter::FileSpec empty;
    empty.name = "(empty)";
    empty.type = cbfs_audit::detail::kFileTypeNull;
    const std::uint32_t empty_metadata = 32;
    empty.data_length_override =
        static_cast<std::uint32_t>((kImageSize - 4) - (cursor + empty_metadata));
    writer.writeFile(cursor, empty);

    writer.writeTrailingPointer(static_cast<std::uint32_t>(kHeaderOffset));
    return writer.bytes();
}

// Legal legacy ORBC image using the real x86 top-aligned tail pointer encoding.
inline std::vector<std::uint8_t> legalLegacyPointer() {
    ImageWriter writer(kImageSize, 0xFF);
    constexpr std::size_t kHeaderOffset = 0x100;
    constexpr std::size_t kFirstFile = 0x200;
    writer.writeMasterHeader(kHeaderOffset, cbfs_audit::detail::kMasterMagicLegacy,
                             cbfs_audit::detail::kLegacyHeaderVersion1, kImageSize,
                             0x100, kAlign, static_cast<std::uint32_t>(kFirstFile));

    std::size_t cursor = kFirstFile;
    ImageWriter::FileSpec hello;
    hello.name = "legacy/hello.bin";
    hello.data = bytesOf("legacy CBFS with ORBC header\n");
    const auto w1 = writer.writeFile(cursor, hello);
    cursor = ImageWriter::alignUp(w1.header_offset + w1.data_offset + w1.data_length,
                                  kAlign);

    ImageWriter::FileSpec empty;
    empty.name = "(empty)";
    empty.type = cbfs_audit::detail::kFileTypeNull;
    const std::uint32_t empty_metadata = 32;
    empty.data_length_override =
        static_cast<std::uint32_t>((kImageSize - 4) - (cursor + empty_metadata));
    writer.writeFile(cursor, empty);

    const std::uint32_t top_aligned_pointer =
        static_cast<std::uint32_t>((1ULL << 32) - kImageSize + kHeaderOffset);
    writer.writeTrailingPointer(top_aligned_pointer);
    return writer.bytes();
}

// --- Malformed samples (one per attack surface) -----------------------------

inline std::vector<std::uint8_t> badHeaderMagic() {
    ImageWriter writer(legalModern());
    writer.putBe32(0, 0xDEADBEEFu);
    return writer.bytes();
}

inline std::vector<std::uint8_t> badHeaderVersion() {
    ImageWriter writer(legalModern());
    writer.putBe32(4, 0xCAFEBABEu);
    return writer.bytes();
}

inline std::vector<std::uint8_t> truncatedHeader() {
    std::vector<std::uint8_t> image = legalModern();
    image.resize(20); // Only magic/version/rom_size/partial bootblock.
    return image;
}

inline std::vector<std::uint8_t> headerPointerOutOfBounds() {
    ImageWriter writer(legalModern());
    writer.writeTrailingPointer(0x00020000u); // 128 KiB pointer in a 4 KiB image.
    return writer.bytes();
}

inline std::vector<std::uint8_t> headerPointerSelfReference() {
    ImageWriter writer(legalModern());
    writer.writeTrailingPointer(static_cast<std::uint32_t>(kImageSize - 4));
    return writer.bytes();
}

inline std::vector<std::uint8_t> fileRangeWrap() {
    ImageWriter writer(kImageSize, 0xFF);
    writer.writeMasterHeader(0, cbfs_audit::detail::kMasterMagicModern,
                             cbfs_audit::detail::kModernHeaderVersionV2, kImageSize, 0,
                             kAlign, kAlign);
    constexpr std::size_t pos = 0x40;
    writer.writeRaw(pos, "LARCHIVE", 8);
    writer.putBe32(pos + 8, 0xFFFFFFFFu);  // len
    writer.putBe32(pos + 12, cbfs_audit::detail::kFileTypeRaw);
    writer.putBe32(pos + 16, 0);           // attributes_offset
    writer.putBe32(pos + 20, 0xFFFFFFFFu); // data offset
    writer.putByte(pos + 24, 'x');
    writer.putByte(pos + 25, 0);
    return writer.bytes();
}

inline std::vector<std::uint8_t> fileRangeOutOfBounds() {
    ImageWriter writer(kImageSize, 0xFF);
    writer.writeMasterHeader(0, cbfs_audit::detail::kMasterMagicModern,
                             cbfs_audit::detail::kModernHeaderVersionV2, kImageSize, 0,
                             kAlign, kAlign);
    constexpr std::size_t pos = 0x40;
    writer.writeRaw(pos, "LARCHIVE", 8);
    writer.putBe32(pos + 8, 0x00002000u); // 8 KiB data in a 4 KiB image.
    writer.putBe32(pos + 12, cbfs_audit::detail::kFileTypeRaw);
    writer.putBe32(pos + 16, 0);
    writer.putBe32(pos + 20, 40); // metadata size
    writer.putByte(pos + 24, 'x');
    writer.putByte(pos + 25, 0);
    return writer.bytes();
}

inline std::vector<std::uint8_t> walkZeroStep() {
    ImageWriter writer(kImageSize, 0xFF);
    writer.writeMasterHeader(0, cbfs_audit::detail::kMasterMagicModern,
                             cbfs_audit::detail::kModernHeaderVersionV2, kImageSize, 0,
                             kAlign, kAlign);
    constexpr std::size_t pos = 0x40; // Already 64-byte aligned.
    writer.writeRaw(pos, "LARCHIVE", 8);
    writer.putBe32(pos + 8, 0);  // len == 0
    writer.putBe32(pos + 12, cbfs_audit::detail::kFileTypeRaw);
    writer.putBe32(pos + 16, 0);
    writer.putBe32(pos + 20, 0); // data offset == 0 => aligned step is zero.
    writer.putByte(pos + 24, 'z');
    writer.putByte(pos + 25, 0);
    return writer.bytes();
}

inline std::vector<std::uint8_t> walkBackward() {
    ImageWriter writer(kImageSize, 0xFF);
    writer.writeMasterHeader(0, cbfs_audit::detail::kMasterMagicModern,
                             cbfs_audit::detail::kModernHeaderVersionV2, kImageSize, 0,
                             kAlign, 0x100); // First file at 0x100.
    constexpr std::size_t pos = 0x100;
    writer.writeRaw(pos, "LARCHIVE", 8);
    writer.putBe32(pos + 8, 0xFFFFFEFFu);          // len
    writer.putBe32(pos + 12, cbfs_audit::detail::kFileTypeRaw);
    writer.putBe32(pos + 16, 0);
    writer.putBe32(pos + 20, 0xFFFFFFFFu);        // data offset; span wraps u32 and
                                                    // the aligned u32 step regresses to 0.
    writer.putByte(pos + 24, 'b');
    writer.putByte(pos + 25, 0);
    return writer.bytes();
}

inline std::vector<std::uint8_t> filenameUnterminated() {
    ImageWriter writer(kImageSize, 0xFF);
    writer.writeMasterHeader(0, cbfs_audit::detail::kMasterMagicModern,
                             cbfs_audit::detail::kModernHeaderVersionV2, kImageSize, 0,
                             kAlign, kAlign);
    ImageWriter::FileSpec spec;
    spec.type = cbfs_audit::detail::kFileTypeRaw;
    spec.raw_name_area = true;
    spec.name_bytes = std::vector<std::uint8_t>(40, 0x41); // 40 'A', no NUL.
    spec.data = {0xDE, 0xAD, 0xBE, 0xEF};
    spec.data_offset_override = 64; // Metadata region exactly covers the name area.
    writer.writeFile(0x40, spec);
    return writer.bytes();
}

inline std::vector<std::uint8_t> filenamePathTraversal() {
    ImageWriter writer(kImageSize, 0xFF);
    writer.writeMasterHeader(0, cbfs_audit::detail::kMasterMagicModern,
                             cbfs_audit::detail::kModernHeaderVersionV2, kImageSize, 0,
                             kAlign, kAlign);
    ImageWriter::FileSpec spec;
    spec.name = "../../etc/passwd";
    spec.type = cbfs_audit::detail::kFileTypeRaw;
    spec.data = bytesOf("x");
    writer.writeFile(0x40, spec);
    return writer.bytes();
}

inline std::vector<std::uint8_t> attributeChainCycle() {
    ImageWriter writer(kImageSize, 0xFF);
    writer.writeMasterHeader(0, cbfs_audit::detail::kMasterMagicModern,
                             cbfs_audit::detail::kModernHeaderVersionV2, kImageSize, 0,
                             kAlign, kAlign);
    ImageWriter::FileSpec spec;
    spec.name = "attrc";
    spec.type = cbfs_audit::detail::kFileTypeRaw;
    spec.data = {1, 2, 3, 4};
    ImageWriter::AttrSpec cycle;
    cycle.tag = cbfs_audit::detail::kAttrTagCompression;
    cycle.declared_length = 0; // Zero stride: the chain self-loops.
    spec.attrs.push_back(cycle);
    writer.writeFile(0x40, spec);
    return writer.bytes();
}

inline std::vector<std::uint8_t> attributeLengthOutOfRange() {
    ImageWriter writer(kImageSize, 0xFF);
    writer.writeMasterHeader(0, cbfs_audit::detail::kMasterMagicModern,
                             cbfs_audit::detail::kModernHeaderVersionV2, kImageSize, 0,
                             kAlign, kAlign);
    ImageWriter::FileSpec spec;
    spec.name = "attlo";
    spec.type = cbfs_audit::detail::kFileTypeRaw;
    spec.data = {0xAA, 0xBB};
    ImageWriter::AttrSpec lying;
    lying.tag = cbfs_audit::detail::kAttrTagCompression;
    lying.payload = concatBytes(be32Bytes(cbfs_audit::detail::kCompressionLzma),
                                 be32Bytes(128));
    lying.declared_length = 64; // Claims 64 bytes but only 16 are physically packed.
    spec.attrs.push_back(lying);
    writer.writeFile(0x40, spec);
    return writer.bytes();
}

inline std::vector<std::uint8_t> payloadOverlap() {
    ImageWriter writer(kImageSize, 0xFF);
    writer.writeMasterHeader(0, cbfs_audit::detail::kMasterMagicModern,
                             cbfs_audit::detail::kModernHeaderVersionV2, kImageSize, 0,
                             kAlign, kAlign);

    // File A owns a large 512-byte data interval [0x64, 0x264).
    ImageWriter::FileSpec a;
    a.name = "alias/a.dat";
    a.type = cbfs_audit::detail::kFileTypeRaw;
    a.data = std::vector<std::uint8_t>(0x200, 0xCD);
    writer.writeFile(0x40, a);

    // File B header sits at aligned slot 0x100, physically inside A's data;
    // its stage payload also aliases A's interval.
    ImageWriter::FileSpec b;
    b.name = "alias/b.stage";
    b.type = cbfs_audit::detail::kFileTypeStage;
    std::vector<std::uint8_t> stage_data(cbfs_audit::detail::kStageHeaderSize + 32, 0);
    writeStageHeader(stage_data.data(), cbfs_audit::detail::kCompressionNone,
                     0x300000, 0x300000, 32, 32);
    b.data = std::move(stage_data);
    writer.writeFile(0x100, b);
    return writer.bytes();
}

inline std::vector<std::uint8_t> compressionBomb() {
    ImageWriter writer(kImageSize, 0xFF);
    writer.writeMasterHeader(0, cbfs_audit::detail::kMasterMagicModern,
                             cbfs_audit::detail::kModernHeaderVersionV2, kImageSize, 0,
                             kAlign, kAlign);
    ImageWriter::FileSpec spec;
    spec.name = "bomb.bin";
    spec.type = cbfs_audit::detail::kFileTypeRaw;
    spec.data = std::vector<std::uint8_t>(16, 0x00); // Only 16 physical bytes.
    ImageWriter::AttrSpec bomb;
    bomb.tag = cbfs_audit::detail::kAttrTagCompression;
    bomb.payload = concatBytes(be32Bytes(cbfs_audit::detail::kCompressionLzma),
                               be32Bytes(0xFFFFFFFFu)); // Declares 4 GiB output.
    spec.attrs.push_back(bomb);
    writer.writeFile(0x40, spec);
    return writer.bytes();
}

inline std::vector<std::uint8_t> stageCompressionBomb() {
    ImageWriter writer(kImageSize, 0xFF);
    writer.writeMasterHeader(0, cbfs_audit::detail::kMasterMagicModern,
                             cbfs_audit::detail::kModernHeaderVersionV2, kImageSize, 0,
                             kAlign, kAlign);
    ImageWriter::FileSpec spec;
    spec.name = "bomb.stage";
    spec.type = cbfs_audit::detail::kFileTypeStage;
    std::vector<std::uint8_t> stage_data(cbfs_audit::detail::kStageHeaderSize + 4, 0);
    writeStageHeader(stage_data.data(), cbfs_audit::detail::kCompressionLzma,
                     0x400000, 0x400000, 4, 0xFFFFFFFFu);
    spec.data = std::move(stage_data);
    writer.writeFile(0x40, spec);
    return writer.bytes();
}

inline std::vector<std::uint8_t> randomImage() {
    std::vector<std::uint8_t> image(256);
    std::uint32_t state = 0x12345678u;
    for (std::size_t i = 0; i < image.size(); ++i) {
        state = state * 1664525u + 1013904223u;
        image[i] = static_cast<std::uint8_t>((state >> 16) & 0xFF);
    }
    return image;
}

// File name -> sample bytes for the standalone generator tool.
inline std::map<std::string, std::vector<std::uint8_t>> buildAllSamples() {
    return {
        {"legal.cbfs", legalModern()},
        {"legal_relative_pointer.cbfs", legalRelativePointer()},
        {"legal_legacy_pointer.cbfs", legalLegacyPointer()},
        {"bad_header_magic.cbfs", badHeaderMagic()},
        {"bad_header_version.cbfs", badHeaderVersion()},
        {"truncated_header.cbfs", truncatedHeader()},
        {"header_pointer_oob.cbfs", headerPointerOutOfBounds()},
        {"header_pointer_self.cbfs", headerPointerSelfReference()},
        {"file_range_wrap.cbfs", fileRangeWrap()},
        {"file_range_oob.cbfs", fileRangeOutOfBounds()},
        {"walk_zero_step.cbfs", walkZeroStep()},
        {"walk_backward.cbfs", walkBackward()},
        {"filename_unterminated.cbfs", filenameUnterminated()},
        {"filename_traversal.cbfs", filenamePathTraversal()},
        {"attr_cycle.cbfs", attributeChainCycle()},
        {"attr_length_oob.cbfs", attributeLengthOutOfRange()},
        {"payload_overlap.cbfs", payloadOverlap()},
        {"compression_bomb.cbfs", compressionBomb()},
        {"stage_compression_bomb.cbfs", stageCompressionBomb()},
        {"random_no_cbfs.cbfs", randomImage()},
    };
}

} // namespace cbfs_samples
