#pragma once

#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

namespace evtx {

constexpr std::size_t kFileHeaderSize = 4096;
constexpr std::size_t kChunkSize = 65536;
constexpr std::size_t kChunkHeaderSize = 128;
constexpr std::size_t kChunkCommonStringOffset = 512;
constexpr std::size_t kRecordMagic = 0x00002A2AU;
constexpr std::size_t kMinRecordSize = 28;
constexpr std::uint8_t kElfFileSignature[8] = {'E', 'l', 'f', 'F', 'i', 'l', 'e', 0};
constexpr std::uint8_t kElfChunkSignature[8] = {'E', 'l', 'f', 'C', 'h', 'n', 'k', 0};
constexpr std::uint32_t kFlagDirty = 0x00000001U;
constexpr std::uint32_t kFlagFull = 0x00000002U;
constexpr unsigned kDefaultMaxDepth = 32;
constexpr unsigned kMaxSubstitutionDescriptors = 4096;

enum class EvtxError {
    Ok = 0,
    NullInput,
    Truncated,
    SizeMismatch,
    BadFileSignature,
    UnsupportedVersion,
    BadHeaderSize,
    BadBlockSize,
    BadChunkCount,
    BadChunkSignature,
    BadFreeSpaceOffset,
    FileChecksumMismatch,
    ChunkChecksumMismatch,
    EventRecordsChecksumMismatch,
    BadRecordMagic,
    RecordSizeTooSmall,
    TrailingSizeMismatch,
    RecordOutOfRange,
    RecordIdNotStrictlyIncreasing,
    RecordIdJump,
    RecordIdHeaderMismatch,
    BinXmlMalformed,
    BinXmlDepthExceeded,
    BinXmlTemplateOutOfBounds,
    BinXmlTemplateCycle,
    BinXmlUnknownToken,
    BinXmlUnbalanced,
    SubstitutionCountTooLarge,
};

const char* toString(EvtxError error) noexcept;

struct EvtxFileHeader {
    std::uint64_t firstChunkNumber;
    std::uint64_t lastChunkNumber;
    std::uint64_t nextRecordIdentifier;
    std::uint32_t headerSize;
    std::uint16_t minorVersion;
    std::uint16_t majorVersion;
    std::uint16_t headerBlockSize;
    std::uint32_t numberOfChunks;
    std::uint32_t flags;
    std::uint32_t storedChecksum;
    std::uint32_t computedChecksum;
    bool dirty;
    bool full;
};

struct EvtxRecordInfo {
    std::uint64_t offsetInChunk;
    std::uint32_t size;
    std::uint64_t eventRecordId;
    std::uint64_t writtenTime;
    std::uint32_t payloadOffsetInChunk;
    std::uint32_t payloadSize;
};

struct EvtxChunkInfo {
    std::uint64_t chunkIndex;
    std::uint64_t firstEventRecordNumber;
    std::uint64_t lastEventRecordNumber;
    std::uint64_t firstEventRecordId;
    std::uint64_t lastEventRecordId;
    std::uint32_t headerSize;
    std::uint32_t lastEventRecordDataOffset;
    std::uint32_t freeSpaceOffset;
    std::uint32_t storedEventRecordsChecksum;
    std::uint32_t computedEventRecordsChecksum;
    std::uint32_t storedHeaderChecksum;
    std::uint32_t computedHeaderChecksum;
    std::vector<EvtxRecordInfo> records;
};

struct EvtxParseOptions {
    unsigned maxNestingDepth = kDefaultMaxDepth;
    bool enforceConsecutiveRecordIds = true;
};

struct EvtxParseResult {
    EvtxError error = EvtxError::Ok;
    std::size_t errorOffset = 0;
    std::uint64_t errorChunkIndex = 0;
    EvtxFileHeader fileHeader{};
    std::vector<EvtxChunkInfo> chunks;

    explicit operator bool() const noexcept { return error == EvtxError::Ok; }
};

std::uint32_t crc32Ieee(const std::uint8_t* data, std::size_t size,
                        std::uint32_t initial = 0xFFFFFFFFU) noexcept;

EvtxError parseFileHeader(const std::uint8_t* data, std::size_t size, EvtxFileHeader& out) noexcept;

EvtxError parseChunk(const std::uint8_t* chunk, std::size_t chunkSize, std::uint64_t chunkIndex,
                     const EvtxParseOptions& options, EvtxChunkInfo& out,
                     const std::uint64_t* previousLastRecordId = nullptr) noexcept;

EvtxParseResult parseEvtx(const std::uint8_t* data, std::size_t size,
                          const EvtxParseOptions& options = {}) noexcept;

EvtxParseResult parseEvtxFile(const std::string& path,
                              const EvtxParseOptions& options = {});

}  // namespace evtx
