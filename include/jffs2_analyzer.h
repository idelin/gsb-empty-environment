#pragma once

#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

namespace jffs2_audit {

enum class Endianness {
    Unknown,
    Little,
    Big,
};

enum class Severity {
    Info,
    Warning,
    Error,
};

enum class FindingCode {
    NoJffs2Node,
    UnexpectedData,
    MixedEndianness,
    NodeStartUnaligned,
    NodeTruncated,
    NodeLengthTooSmall,
    NodeLengthUnaligned,
    NodeCrossesEraseBlock,
    NodeOverlap,
    UnknownNodeType,
    HeaderCrcMismatch,
    InodeDataOutOfBounds,
    InodeDataCrcMismatch,
    DirentNodeCrcMismatch,
    DirentNameCrcMismatch,
    DirentNameOutOfBounds,
    DirentNameTooLong,
    DirentEmptyName,
    DirentIllegalPathCharacter,
    DirentDotMismatch,
    InodeOffsetOverflow,
    InodeFragmentOutsideIsize,
    InodeCompressionRatio,
    InodeDsizeTooLarge,
    InodeHoleTooLarge,
    InodeVersionSpan,
    InodeTooManyFragments,
    InodeTotalDecompressedTooLarge,
    DirentCycle,
    TooManyNodes,
    TooManyFindings,
};

struct Finding {
    FindingCode code = FindingCode::NoJffs2Node;
    Severity severity = Severity::Error;
    std::size_t offset = 0;
    std::uint32_t inode = 0;
    std::uint32_t version = 0;
    std::string detail;
};

struct Config {
    std::size_t eraseBlockSize = 128u * 1024u;
    bool requireNodeAlignment = true;
    bool strictTotlenAlignment = false;
    bool detectNestedNodes = true;
    bool checkHeaderCrc = true;
    bool checkDataCrc = true;
    bool checkDirentCrc = true;
    std::size_t maxNameLength = 254;
    std::uint32_t maxCompressionRatio = 1024;
    std::uint64_t maxDsizePerNode = 64ull * 1024ull * 1024ull;
    std::uint64_t maxHoleSize = 64ull * 1024ull * 1024ull;
    std::uint64_t maxTotalDsizePerInode = 256ull * 1024ull * 1024ull;
    std::size_t maxFragmentsPerInode = 65536;
    std::uint32_t maxVersionSpan = 1000000;
    std::size_t maxNodes = 1000000;
    std::size_t maxFindings = 10000;
};

struct Stats {
    std::size_t nodeCount = 0;
    std::size_t inodeNodeCount = 0;
    std::size_t direntNodeCount = 0;
    std::size_t cleanMarkerCount = 0;
    std::size_t obsoleteNodeCount = 0;
    std::size_t nestedNodeCount = 0;
    std::size_t unalignedTotlenCount = 0;
    std::size_t erasedBytes = 0;
    std::size_t garbageBytes = 0;
    std::size_t inodeCount = 0;
    std::size_t direntCount = 0;
};

struct Report {
    Endianness endianness = Endianness::Unknown;
    bool allErased = false;
    bool analysisComplete = true;
    std::size_t imageSize = 0;
    Stats stats;
    std::vector<Finding> findings;

    bool hasErrors() const noexcept;
    bool isSafe() const noexcept;
};

std::uint32_t crc32Jffs2(const std::uint8_t* data, std::size_t size) noexcept;

Report analyze(const std::uint8_t* data, std::size_t size, const Config& config = Config{});
Report analyze(const std::vector<std::uint8_t>& image, const Config& config = Config{});

std::string toString(FindingCode code);
std::string toString(Severity severity);
std::string toString(Endianness endianness);

}
