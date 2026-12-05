#pragma once

#include "crc32.hpp"
#include "szguard/real_uint64.hpp"
#include "szguard/sevenzip_guard.hpp"

#include <cstdint>
#include <cstring>
#include <utility>
#include <vector>

namespace fix {

using szguard::IssueCode;
using szguard::Report;
using szguard::encodeRealU64;
using szguard::detail::crc32;

class Writer {
public:
    std::vector<uint8_t> out;

    void u8(uint8_t value) { out.push_back(value); }

    void u32le(uint32_t value) {
        for (int i = 0; i < 4; ++i) {
            out.push_back(static_cast<uint8_t>((value >> (8 * i)) & 0xFFu));
        }
    }

    void u64le(uint64_t value) {
        for (int i = 0; i < 8; ++i) {
            out.push_back(static_cast<uint8_t>((value >> (8 * i)) & 0xFFull));
        }
    }

    void number(uint64_t value) {
        uint8_t buffer[9];
        const size_t length = encodeRealU64(value, buffer);
        out.insert(out.end(), buffer, buffer + length);
    }

    void raw(const uint8_t* data, size_t length) {
        out.insert(out.end(), data, data + length);
    }

    void bytes(const std::vector<uint8_t>& data) {
        raw(data.data(), data.size());
    }

    size_t size() const { return out.size(); }

    std::vector<uint8_t> take() { return std::move(out); }
};

inline void putLe32(std::vector<uint8_t>& file, size_t offset,
                    uint32_t value) {
    for (int i = 0; i < 4; ++i) {
        file[offset + i] =
            static_cast<uint8_t>((value >> (8 * i)) & 0xFFu);
    }
}

inline void putLe64(std::vector<uint8_t>& file, size_t offset,
                    uint64_t value) {
    for (int i = 0; i < 8; ++i) {
        file[offset + i] =
            static_cast<uint8_t>((value >> (8 * i)) & 0xFFull);
    }
}

// (Re)write the 32-byte SignatureHeader fields and its StartHeaderCRC.
// nextHeaderCrc is the CRC32 of the NextHeader blob.
inline void writeSignature(std::vector<uint8_t>& file, uint64_t nextHeaderOffset,
                           uint64_t nextHeaderSize, uint32_t nextHeaderCrc,
                           uint8_t minor = 4) {
    static const uint8_t magic[6] = {0x37, 0x7A, 0xBC, 0xAF, 0x27, 0x1C};
    if (file.size() < 32) file.resize(32, 0);
    std::memcpy(file.data(), magic, sizeof(magic));
    file[6] = 0;
    file[7] = minor;
    putLe32(file, 28, nextHeaderCrc);
    putLe64(file, 20, nextHeaderSize);
    putLe64(file, 12, nextHeaderOffset);
    putLe32(file, 8, crc32(file.data() + 12, 20));
}

struct CoderSpec {
    std::vector<uint8_t> id = {0x00};  // Default: COPY codec.
    uint64_t numIn = 1;
    uint64_t numOut = 1;
    bool complex = false;
    std::vector<uint8_t> properties;
};

struct BindSpec {
    uint64_t inIndex = 0;
    uint64_t outIndex = 0;
};

struct FolderSpec {
    std::vector<CoderSpec> coders = {CoderSpec{}};
    // Must contain exactly totalOutStreams - 1 records (the format-derived
    // BindPair count).
    std::vector<BindSpec> binds;
    // Explicit PackedStream global-input indices; only emitted when the
    // derived packed-stream count is > 1.
    std::vector<uint64_t> packed;
    // One UnpackSize per coder output, in coder/output order.
    std::vector<uint64_t> unpackSizes = {0};
    bool emitUnpackSizes = true;
};

inline uint64_t folderTotalIn(const FolderSpec& folder) {
    uint64_t total = 0;
    for (const CoderSpec& coder : folder.coders) total += coder.numIn;
    return total;
}

inline uint64_t folderTotalOut(const FolderSpec& folder) {
    uint64_t total = 0;
    for (const CoderSpec& coder : folder.coders) total += coder.numOut;
    return total;
}

// Encode one Folder record (coders, bind pairs, packed indices).
inline std::vector<uint8_t> buildFolder(const FolderSpec& folder) {
    Writer writer;
    writer.number(folder.coders.size());
    for (const CoderSpec& coder : folder.coders) {
        uint8_t flags = static_cast<uint8_t>(coder.id.size() & 0x0Fu);
        if (coder.complex) flags |= 0x10u;
        if (!coder.properties.empty()) flags |= 0x20u;
        writer.u8(flags);
        writer.bytes(coder.id);
        if (coder.complex) {
            writer.number(coder.numIn);
            writer.number(coder.numOut);
        }
        if (!coder.properties.empty()) {
            writer.number(coder.properties.size());
            writer.bytes(coder.properties);
        }
    }
    for (const BindSpec& bind : folder.binds) {
        writer.number(bind.inIndex);
        writer.number(bind.outIndex);
    }
    const uint64_t bindCount = folderTotalOut(folder) - 1;
    const uint64_t packedCount = folderTotalIn(folder) - bindCount;
    if (packedCount > 1) {
        for (uint64_t index : folder.packed) writer.number(index);
    }
    return writer.take();
}

// Full UnpackInfo block: 0x07 ... 0x00.
inline std::vector<uint8_t> buildUnpackInfo(
    const std::vector<FolderSpec>& folders,
    const std::vector<uint32_t>& folderCrcs = {}) {
    Writer writer;
    writer.u8(0x07);  // kUnPackInfo
    writer.u8(0x0B);  // kFolder
    writer.number(folders.size());
    writer.u8(0x00);  // External = inline folders
    for (const FolderSpec& folder : folders) {
        writer.bytes(buildFolder(folder));
    }
    bool anySizes = false;
    for (const FolderSpec& folder : folders) {
        if (folder.emitUnpackSizes) anySizes = true;
    }
    if (anySizes) {
        writer.u8(0x0C);  // kCodersUnPackSize
        for (const FolderSpec& folder : folders) {
            if (!folder.emitUnpackSizes) continue;
            for (uint64_t size : folder.unpackSizes) writer.number(size);
        }
    }
    if (!folderCrcs.empty()) {
        writer.u8(0x0A);  // kCRC for folder main unpack streams.
        writer.u8(0x01);  // All digests defined.
        for (uint32_t crc : folderCrcs) writer.u32le(crc);
    }
    writer.u8(0x00);  // End of UnpackInfo
    return writer.take();
}

// Full PackInfo block: 0x06 PackPos NumStreams 0x09 sizes 0x00.
inline std::vector<uint8_t> buildPackInfo(
    uint64_t packPosRelativeToSignatureEnd,
    const std::vector<uint64_t>& packSizes,
    bool emitSizeBlock = true,
    const std::vector<uint32_t>& crcs = {}) {
    Writer writer;
    writer.u8(0x06);  // kPackInfo
    writer.number(packPosRelativeToSignatureEnd);
    writer.number(packSizes.size());
    if (emitSizeBlock) {
        writer.u8(0x09);  // kSize
        for (uint64_t size : packSizes) writer.number(size);
    }
    if (!crcs.empty()) {
        writer.u8(0x0A);  // kCRC: all-defined flag + uint32 digests.
        writer.u8(0x01);
        for (uint32_t crc : crcs) writer.u32le(crc);
    }
    writer.u8(0x00);  // End of PackInfo
    return writer.take();
}

// Encode a kCRC sub-block with a sparse presence bit vector
// (allDefined flag = 0, packed LSB-first mask, then present digests).
inline std::vector<uint8_t> buildSparseCrcBlock(
    const std::vector<uint32_t>& crcs,
    const std::vector<bool>& defined) {
    Writer writer;
    writer.u8(0x0A);
    writer.u8(0x00);  // Not all defined.
    const size_t count = defined.size();
    const size_t maskBytes = (count + 7) / 8;
    for (size_t byte = 0; byte < maskBytes; ++byte) {
        uint8_t mask = 0;
        for (size_t bit = 0; bit < 8; ++bit) {
            const size_t index = byte * 8 + bit;
            if (index < count && defined[index]) {
                mask |= static_cast<uint8_t>(1u << bit);
            }
        }
        writer.u8(mask);
    }
    for (size_t i = 0; i < count; ++i) {
        if (defined[i]) writer.u32le(crcs[i]);
    }
    return writer.take();
}

// Full SubStreamsInfo block.
inline std::vector<uint8_t> buildSubStreams(
    const std::vector<uint64_t>& countsPerFolder,
    const std::vector<uint64_t>& explicitSizes) {
    Writer writer;
    writer.u8(0x08);  // kSubStreamsInfo
    if (!countsPerFolder.empty()) {
        writer.u8(0x0D);  // kNumUnPackStream
        for (uint64_t count : countsPerFolder) writer.number(count);
    }
    if (!explicitSizes.empty()) {
        writer.u8(0x09);  // kSize
        for (uint64_t size : explicitSizes) writer.number(size);
    }
    writer.u8(0x00);
    return writer.take();
}

// Concatenate self-terminated stream blocks and append the outer
// StreamsInfo terminator (0x00).
inline std::vector<uint8_t> buildSequence(
    const std::vector<std::vector<uint8_t>>& blocks) {
    Writer writer;
    for (const std::vector<uint8_t>& block : blocks) writer.bytes(block);
    writer.u8(0x00);
    return writer.take();
}

// Plain Header blob: 0x01 0x04 <main streams sequence> [FilesInfo] 0x00.
inline std::vector<uint8_t> buildHeader(
    const std::vector<uint8_t>& mainSequence,
    const std::vector<uint8_t>& filesInfo = {}) {
    Writer writer;
    writer.u8(0x01);  // kHeader
    writer.u8(0x04);  // kMainStreamsInfo
    writer.bytes(mainSequence);
    if (!filesInfo.empty()) writer.bytes(filesInfo);
    writer.u8(0x00);  // End of Header
    return writer.take();
}

// EncodedHeader blob: 0x17 <streams sequence>.
inline std::vector<uint8_t> buildEncodedHeader(
    const std::vector<uint8_t>& sequence) {
    Writer writer;
    writer.u8(0x17);  // kEncodedHeader
    writer.bytes(sequence);
    return writer.take();
}

// FilesInfo block with generic (id, size, data) properties.
inline std::vector<uint8_t> buildFilesInfo(
    uint64_t numFiles,
    const std::vector<std::pair<uint8_t, std::vector<uint8_t>>>& properties) {
    Writer writer;
    writer.u8(0x05);  // kFilesInfo
    writer.number(numFiles);
    for (const auto& property : properties) {
        writer.u8(property.first);
        writer.number(property.second.size());
        writer.bytes(property.second);
    }
    writer.u8(0x00);
    return writer.take();
}

struct BuiltArchive {
    std::vector<uint8_t> bytes;
    uint64_t nextHeaderRel = 0;  // Offset relative to byte 32.
    uint64_t nextHeaderAbs = 0;  // Absolute file offset.
};

// Assembles a file: 32-byte signature placeholder, appended regions, then
// the NextHeader blob; finalize() fills the signature with valid CRCs.
class Archive {
public:
    Archive() : file_(32, 0) {}

    uint64_t addRegion(const std::vector<uint8_t>& data) {
        const uint64_t relative = static_cast<uint64_t>(file_.size()) - 32;
        file_.insert(file_.end(), data.begin(), data.end());
        return relative;
    }

    uint64_t currentRel() const {
        return static_cast<uint64_t>(file_.size()) - 32;
    }

    std::vector<uint8_t>& raw() { return file_; }
    const std::vector<uint8_t>& raw() const { return file_; }

    BuiltArchive finalize(const std::vector<uint8_t>& nextHeader,
                         uint8_t minor = 4) {
        const uint64_t nextHeaderRel =
            static_cast<uint64_t>(file_.size()) - 32;
        file_.insert(file_.end(), nextHeader.begin(), nextHeader.end());
        const uint32_t nextHeaderCrc =
            crc32(nextHeader.data(), nextHeader.size());
        writeSignature(file_, nextHeaderRel, nextHeader.size(),
                      nextHeaderCrc, minor);
        BuiltArchive result;
        result.bytes = file_;
        result.nextHeaderRel = nextHeaderRel;
        result.nextHeaderAbs = 32 + nextHeaderRel;
        return result;
    }

private:
    std::vector<uint8_t> file_;
};

inline std::vector<uint8_t> simplePayload(const std::string& text) {
    return std::vector<uint8_t>(text.begin(), text.end());
}

// A known-good archive: one COPY folder, one pack stream, one tiny payload.
inline BuiltArchive buildStoreArchive(const std::vector<uint8_t>& payload) {
    Archive archive;
    const uint64_t payloadRel = archive.addRegion(payload);

    FolderSpec folder;
    folder.coders = {CoderSpec{{0x00}}};
    folder.unpackSizes = {payload.size()};

    const std::vector<uint8_t> pack =
        buildPackInfo(payloadRel, {payload.size()});
    const std::vector<uint8_t> unpack = buildUnpackInfo({folder});
    const std::vector<uint8_t> sequence = buildSequence({pack, unpack});
    const std::vector<uint8_t> header = buildHeader(sequence);
    return archive.finalize(header);
}

// Build a chain of `layers` COPY-wrapped EncodedHeader blobs ending in
// `finalHeader` (a plain kHeader blob).  `prefixRegions` are placed at
// the start of the file (usable as the final header's pack payload).
inline BuiltArchive buildCopyChain(
    const std::vector<uint8_t>& finalHeader, int layers,
    const std::vector<std::vector<uint8_t>>& prefixRegions = {}) {
    Archive archive;
    for (const std::vector<uint8_t>& region : prefixRegions) {
        archive.addRegion(region);
    }
    const uint64_t finalRel = archive.addRegion(finalHeader);

    std::vector<uint8_t> innerBlob = finalHeader;
    uint64_t innerRel = finalRel;
    std::vector<uint8_t> outerBlob;

    for (int layer = 0; layer < layers; ++layer) {
        FolderSpec folder;
        folder.coders = {CoderSpec{{0x00}}};
        folder.unpackSizes = {innerBlob.size()};

        const std::vector<uint8_t> pack =
            buildPackInfo(innerRel, {innerBlob.size()});
        const std::vector<uint8_t> unpack = buildUnpackInfo({folder});
        const std::vector<uint8_t> sequence = buildSequence({pack, unpack});
        std::vector<uint8_t> encoded = buildEncodedHeader(sequence);

        if (layer == layers - 1) {
            outerBlob = std::move(encoded);
        } else {
            const uint64_t encodedRel = archive.addRegion(encoded);
            innerBlob = std::move(encoded);
            innerRel = encodedRel;
        }
    }
    return archive.finalize(outerBlob);
}

inline const szguard::Issue* findIssue(const Report& report,
                                       IssueCode code) {
    for (const szguard::Issue& issue : report.issues) {
        if (issue.code == code) return &issue;
    }
    return nullptr;
}

inline bool hasCode(const Report& report, IssueCode code) {
    return findIssue(report, code) != nullptr;
}

inline Report scanBuilt(const BuiltArchive& archive,
                        const szguard::Limits& limits = szguard::Limits{}) {
    return szguard::scanSpan(archive.bytes, limits);
}

}  // namespace fix
