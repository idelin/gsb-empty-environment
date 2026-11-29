#include "evtx/evtx.h"

#include <fstream>
#include <iterator>
#include <limits>

#include "evtx_binxml.h"
#include "evtx_byte_reader.h"

namespace evtx {

namespace {

constexpr std::uint16_t kExpectedMinorVersion = 1;
constexpr std::uint16_t kExpectedMajorVersion = 3;
constexpr std::uint32_t kExpectedHeaderSize = 128;
constexpr std::uint16_t kExpectedHeaderBlockSize = 4096;
constexpr std::uint64_t kExpectedChunkHeaderSize = 128;

bool signatureEquals(const std::uint8_t* data, const std::uint8_t (&signature)[8]) {
    for (std::size_t index = 0; index < 8; ++index) {
        if (data[index] != signature[index]) {
            return false;
        }
    }
    return true;
}

std::uint32_t computeChunkHeaderChecksum(const std::uint8_t* chunk) {
    std::uint32_t crc = crc32Ieee(chunk, 120);
    crc = crc32Ieee(chunk + 128, 512 - 128, crc);
    return crc ^ 0xFFFFFFFFU;
}

EvtxError parseRecordChain(const std::uint8_t* chunk, std::size_t chunkSize,
                           std::uint32_t freeSpaceOffset,
                           const EvtxParseOptions& options,
                           EvtxChunkInfo& out,
                           const std::uint64_t* previousLastRecordId) {
    std::size_t offset = kChunkCommonStringOffset;
    std::uint64_t expectedFirstId = 0;
    std::uint64_t expectedLastId = 0;

    while (offset < freeSpaceOffset) {
        if (freeSpaceOffset - offset < 4U) {
            return EvtxError::RecordOutOfRange;
        }
        if (loadU32Le(chunk + offset) !=
            static_cast<std::uint32_t>(kRecordMagic)) {
            if (!out.records.empty()) {
                break;
            }
            return EvtxError::BadRecordMagic;
        }
        const std::size_t remaining = freeSpaceOffset - offset;
        if (remaining < kMinRecordSize) {
            return EvtxError::RecordOutOfRange;
        }
        const std::uint8_t* record = chunk + offset;

        const std::uint32_t magic = loadU32Le(record);
        if (magic != static_cast<std::uint32_t>(kRecordMagic)) {
            return EvtxError::BadRecordMagic;
        }
        const std::uint32_t size = loadU32Le(record + 4);
        if (size < kMinRecordSize) {
            return EvtxError::RecordSizeTooSmall;
        }
        if (static_cast<std::uint64_t>(size) > static_cast<std::uint64_t>(remaining)) {
            return EvtxError::RecordOutOfRange;
        }

        const std::uint64_t recordId = loadU64Le(record + 8);
        const std::uint64_t writtenTime = loadU64Le(record + 16);
        const std::uint32_t trailingSize = loadU32Le(record + size - 4);
        if (trailingSize != size) {
            return EvtxError::TrailingSizeMismatch;
        }

        EvtxRecordInfo info{};
        info.offsetInChunk = static_cast<std::uint64_t>(offset);
        info.size = size;
        info.eventRecordId = recordId;
        info.writtenTime = writtenTime;
        info.payloadOffsetInChunk =
            static_cast<std::uint32_t>(offset + 24);
        info.payloadSize = size - 28;

        if (out.records.empty()) {
            expectedFirstId = recordId;
            if (previousLastRecordId != nullptr) {
                if (recordId <= *previousLastRecordId) {
                    return EvtxError::RecordIdNotStrictlyIncreasing;
                }
                if (options.enforceConsecutiveRecordIds &&
                    recordId != *previousLastRecordId + 1U) {
                    return EvtxError::RecordIdJump;
                }
            }
        } else {
            const std::uint64_t previousId = out.records.back().eventRecordId;
            if (recordId <= previousId) {
                return EvtxError::RecordIdNotStrictlyIncreasing;
            }
            if (options.enforceConsecutiveRecordIds &&
                recordId != previousId + 1U) {
                return EvtxError::RecordIdJump;
            }
        }

        const EvtxError binxmlError = parseBinXmlPayload(
            record + 24, static_cast<std::size_t>(size) - 28U,
            chunk, chunkSize, options);
        if (binxmlError != EvtxError::Ok) {
            return binxmlError;
        }

        expectedLastId = recordId;
        out.records.push_back(info);
        offset += size;
    }

    if (offset > freeSpaceOffset) {
        return EvtxError::RecordOutOfRange;
    }

    if (out.records.empty()) {
        if (out.firstEventRecordId != 0U || out.lastEventRecordId != 0U ||
            out.firstEventRecordNumber != 0U || out.lastEventRecordNumber != 0U) {
            return EvtxError::RecordIdHeaderMismatch;
        }
    } else {
        if (out.firstEventRecordId != expectedFirstId ||
            out.lastEventRecordId != expectedLastId ||
            out.firstEventRecordNumber != expectedFirstId ||
            out.lastEventRecordNumber != expectedLastId) {
            return EvtxError::RecordIdHeaderMismatch;
        }
    }
    return EvtxError::Ok;
}

}  // namespace

const char* toString(EvtxError error) noexcept {
    switch (error) {
        case EvtxError::Ok:
            return "ok";
        case EvtxError::NullInput:
            return "null input buffer";
        case EvtxError::Truncated:
            return "buffer truncated";
        case EvtxError::SizeMismatch:
            return "file size does not match declared chunk count";
        case EvtxError::BadFileSignature:
            return "bad ElfFile signature";
        case EvtxError::UnsupportedVersion:
            return "unsupported EVTX format version";
        case EvtxError::BadHeaderSize:
            return "bad header size";
        case EvtxError::BadBlockSize:
            return "bad header block size";
        case EvtxError::BadChunkCount:
            return "invalid chunk count for file size";
        case EvtxError::BadChunkSignature:
            return "bad ElfChnk signature";
        case EvtxError::BadFreeSpaceOffset:
            return "free space offset outside [512, 65536]";
        case EvtxError::FileChecksumMismatch:
            return "ElfFile header CRC32 mismatch";
        case EvtxError::ChunkChecksumMismatch:
            return "ElfChnk header CRC32 mismatch";
        case EvtxError::EventRecordsChecksumMismatch:
            return "event records region CRC32 mismatch";
        case EvtxError::BadRecordMagic:
            return "bad event record magic 0x00002A2A";
        case EvtxError::RecordSizeTooSmall:
            return "event record size below 28 bytes";
        case EvtxError::TrailingSizeMismatch:
            return "trailing record size does not match leading size";
        case EvtxError::RecordOutOfRange:
            return "event record extends outside the declared event region";
        case EvtxError::RecordIdNotStrictlyIncreasing:
            return "event record identifiers are not strictly increasing";
        case EvtxError::RecordIdJump:
            return "event record identifier gap detected";
        case EvtxError::RecordIdHeaderMismatch:
            return "chunk header record identifiers do not match the record chain";
        case EvtxError::BinXmlMalformed:
            return "malformed BinXML token stream";
        case EvtxError::BinXmlDepthExceeded:
            return "BinXML nesting depth limit exceeded";
        case EvtxError::BinXmlTemplateOutOfBounds:
            return "BinXML template offset outside the chunk";
        case EvtxError::BinXmlTemplateCycle:
            return "BinXML template reference cycle detected";
        case EvtxError::BinXmlUnknownToken:
            return "unknown BinXML token";
        case EvtxError::BinXmlUnbalanced:
            return "unbalanced BinXML element structure";
        case EvtxError::SubstitutionCountTooLarge:
            return "substitution descriptor count exceeds the safety limit";
    }
    return "unknown EVTX error";
}

EvtxError parseFileHeader(const std::uint8_t* data, std::size_t size,
                          EvtxFileHeader& out) noexcept {
    if (data == nullptr) {
        return EvtxError::NullInput;
    }
    if (size < kFileHeaderSize) {
        return EvtxError::Truncated;
    }
    if (!signatureEquals(data, kElfFileSignature)) {
        return EvtxError::BadFileSignature;
    }

    const std::uint64_t firstChunkNumber = loadU64Le(data + 8);
    const std::uint64_t lastChunkNumber = loadU64Le(data + 16);
    const std::uint64_t nextRecordIdentifier = loadU64Le(data + 24);
    const std::uint32_t headerSize = loadU32Le(data + 32);
    const std::uint16_t minorVersion =
        static_cast<std::uint16_t>(data[36]) |
        static_cast<std::uint16_t>(static_cast<std::uint16_t>(data[37]) << 8);
    const std::uint16_t majorVersion =
        static_cast<std::uint16_t>(data[38]) |
        static_cast<std::uint16_t>(static_cast<std::uint16_t>(data[39]) << 8);
    const std::uint16_t headerBlockSize =
        static_cast<std::uint16_t>(data[40]) |
        static_cast<std::uint16_t>(static_cast<std::uint16_t>(data[41]) << 8);
    const std::uint32_t numberOfChunks = loadU32Le(data + 42);
    const std::uint32_t flags = loadU32Le(data + 116);
    const std::uint32_t storedChecksum = loadU32Le(data + 124);

    if (headerSize != kExpectedHeaderSize) {
        return EvtxError::BadHeaderSize;
    }
    if (minorVersion != kExpectedMinorVersion ||
        majorVersion != kExpectedMajorVersion) {
        return EvtxError::UnsupportedVersion;
    }
    if (headerBlockSize != kExpectedHeaderBlockSize) {
        return EvtxError::BadBlockSize;
    }
    if (numberOfChunks == 0U) {
        return EvtxError::BadChunkCount;
    }
    const std::uint64_t expectedSize =
        static_cast<std::uint64_t>(kFileHeaderSize) +
        static_cast<std::uint64_t>(numberOfChunks) * kChunkSize;
    if (expectedSize > std::numeric_limits<std::size_t>::max() ||
        size != static_cast<std::size_t>(expectedSize)) {
        return EvtxError::SizeMismatch;
    }

    const std::uint32_t computedChecksum =
        crc32Ieee(data, 120) ^ 0xFFFFFFFFU;
    if (computedChecksum != storedChecksum) {
        return EvtxError::FileChecksumMismatch;
    }

    out.firstChunkNumber = firstChunkNumber;
    out.lastChunkNumber = lastChunkNumber;
    out.nextRecordIdentifier = nextRecordIdentifier;
    out.headerSize = headerSize;
    out.minorVersion = minorVersion;
    out.majorVersion = majorVersion;
    out.headerBlockSize = headerBlockSize;
    out.numberOfChunks = numberOfChunks;
    out.flags = flags;
    out.storedChecksum = storedChecksum;
    out.computedChecksum = computedChecksum;
    out.dirty = (flags & kFlagDirty) != 0U;
    out.full = (flags & kFlagFull) != 0U;
    return EvtxError::Ok;
}

EvtxError parseChunk(const std::uint8_t* chunk, std::size_t chunkSize,
                     std::uint64_t chunkIndex,
                     const EvtxParseOptions& options, EvtxChunkInfo& out,
                     const std::uint64_t* previousLastRecordId) noexcept {
    if (chunk == nullptr) {
        return EvtxError::NullInput;
    }
    if (chunkSize != kChunkSize) {
        return EvtxError::Truncated;
    }
    if (!signatureEquals(chunk, kElfChunkSignature)) {
        return EvtxError::BadChunkSignature;
    }

    const std::uint64_t firstEventRecordNumber = loadU64Le(chunk + 8);
    const std::uint64_t lastEventRecordNumber = loadU64Le(chunk + 16);
    const std::uint64_t firstEventRecordId = loadU64Le(chunk + 24);
    const std::uint64_t lastEventRecordId = loadU64Le(chunk + 32);
    const std::uint32_t headerSize = loadU32Le(chunk + 40);
    const std::uint32_t lastEventRecordDataOffset = loadU32Le(chunk + 44);
    const std::uint32_t freeSpaceOffset = loadU32Le(chunk + 48);
    const std::uint32_t eventRecordsChecksum = loadU32Le(chunk + 120);
    const std::uint32_t storedHeaderChecksum = loadU32Le(chunk + 124);

    if (headerSize != kExpectedChunkHeaderSize) {
        return EvtxError::BadHeaderSize;
    }
    if (freeSpaceOffset < kChunkCommonStringOffset ||
        freeSpaceOffset > kChunkSize) {
        return EvtxError::BadFreeSpaceOffset;
    }

    const std::uint32_t computedHeaderChecksum = computeChunkHeaderChecksum(chunk);
    if (computedHeaderChecksum != storedHeaderChecksum) {
        return EvtxError::ChunkChecksumMismatch;
    }
    const std::uint32_t computedEventRecordsChecksum =
        crc32Ieee(chunk + kChunkCommonStringOffset,
                  static_cast<std::size_t>(freeSpaceOffset) -
                      kChunkCommonStringOffset) ^
        0xFFFFFFFFU;
    if (computedEventRecordsChecksum != eventRecordsChecksum) {
        return EvtxError::EventRecordsChecksumMismatch;
    }

    out.chunkIndex = chunkIndex;
    out.firstEventRecordNumber = firstEventRecordNumber;
    out.lastEventRecordNumber = lastEventRecordNumber;
    out.firstEventRecordId = firstEventRecordId;
    out.lastEventRecordId = lastEventRecordId;
    out.headerSize = headerSize;
    out.lastEventRecordDataOffset = lastEventRecordDataOffset;
    out.freeSpaceOffset = freeSpaceOffset;
    out.storedEventRecordsChecksum = eventRecordsChecksum;
    out.computedEventRecordsChecksum = computedEventRecordsChecksum;
    out.storedHeaderChecksum = storedHeaderChecksum;
    out.computedHeaderChecksum = computedHeaderChecksum;
    out.records.clear();

    return parseRecordChain(chunk, chunkSize, freeSpaceOffset, options, out,
                            previousLastRecordId);
}

EvtxParseResult parseEvtx(const std::uint8_t* data, std::size_t size,
                          const EvtxParseOptions& options) noexcept {
    EvtxParseResult result;
    if (data == nullptr) {
        result.error = EvtxError::NullInput;
        return result;
    }

    result.error = parseFileHeader(data, size, result.fileHeader);
    if (result.error != EvtxError::Ok) {
        result.errorOffset = 0;
        return result;
    }

    const std::uint32_t chunkCount = result.fileHeader.numberOfChunks;
    result.chunks.resize(chunkCount);

    const std::uint64_t* previousLastRecordId = nullptr;
    std::uint64_t previousLastRecordIdStorage = 0;
    for (std::uint32_t index = 0; index < chunkCount; ++index) {
        const std::size_t offset =
            kFileHeaderSize + static_cast<std::size_t>(index) * kChunkSize;
        result.error = parseChunk(data + offset, kChunkSize, index, options,
                                  result.chunks[index], previousLastRecordId);
        if (result.error != EvtxError::Ok) {
            result.errorChunkIndex = index;
            result.errorOffset = offset;
            return result;
        }
        if (!result.chunks[index].records.empty()) {
            previousLastRecordIdStorage =
                result.chunks[index].records.back().eventRecordId;
            previousLastRecordId = &previousLastRecordIdStorage;
        }
    }
    return result;
}

EvtxParseResult parseEvtxFile(const std::string& path,
                              const EvtxParseOptions& options) {
    EvtxParseResult result;
    std::ifstream stream(path, std::ios::binary);
    if (!stream) {
        result.error = EvtxError::NullInput;
        return result;
    }
    std::vector<std::uint8_t> buffer((std::istreambuf_iterator<char>(stream)),
                                     std::istreambuf_iterator<char>());
    if (stream.bad()) {
        result.error = EvtxError::Truncated;
        return result;
    }
    return parseEvtx(buffer.data(), buffer.size(), options);
}

}  // namespace evtx
