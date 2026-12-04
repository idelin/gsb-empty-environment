#pragma once

#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

namespace bitcode_guard {

enum class ErrorCode {
    Ok = 0,
    InputTooLarge,
    EmptyInput,
    InvalidWrapperMagic,
    InvalidWrapperHeader,
    UnsupportedWrapperVersion,
    WrapperRange,
    InvalidBitcodeMagic,
    TruncatedBitstream,
    BitWidthOutOfRange,
    VbrOverflow,
    AlignmentViolation,
    BlockDepthExceeded,
    CodeWidthInvalid,
    BlockSizeInvalid,
    BlockBoundaryExceeded,
    MissingEndBlock,
    PaddingNotEmpty,
    InvalidAbbrevCount,
    InvalidAbbrevEncoding,
    AbbrevWidthInvalid,
    AbbrevStructureInvalid,
    AbbrevTableLimit,
    UndefinedAbbrev,
    OperandCountLimit,
    ArrayLengthTooLarge,
    BlobLengthTooLarge,
    BlockInfoSequence,
    ConfigInvalid,
    InternalError
};

const char* errorCodeName(ErrorCode code);

struct Config {
    std::size_t maxInputBytes = 64U * 1024U * 1024U;

    // Maximum ENTER_SUBBLOCK nesting depth. A root-level block has depth 1.
    std::uint32_t maxBlockDepth = 24;

    // ENTER_SUBBLOCK's new abbreviation code width. LLVM reserves codes 0..3,
    // so a valid child width must be at least two bits and at most 32.
    std::uint32_t minCodeWidth = 2;
    std::uint32_t maxCodeWidth = 32;

    std::uint32_t maxFixedWidth = 64;
    std::uint32_t maxVbrWidth = 32;
    std::uint32_t maxAbbrevsPerBlock = 4096;
    std::uint32_t maxAbbrevOperands = 256;
    std::uint64_t maxUnabbrevOperands = 4096;
    std::uint64_t maxArrayLength = 1'000'000;
    std::uint64_t maxBlobBytes = 64U * 1024U * 1024U;

    // LLVM alignment padding is zero-filled. Strict gate rejects nonzero padding.
    bool requireZeroPadding = true;
    bool parseWrapper = true;
    bool requireLlvmMagic = true;
};

struct SourceInfo {
    enum class Container { RawBitstream, BitcodeWrapper };

    Container container = Container::RawBitstream;
    std::size_t inputOffset = 0;
    std::size_t bitstreamBytes = 0;
    std::uint32_t wrapperVersion = 0;
    std::uint32_t wrapperCpuType = 0;
};

struct BlockInfoTable {
    std::uint64_t blockId = 0;
    std::size_t abbrevCount = 0;
};

struct ParseStats {
    std::uint64_t inputBytes = 0;
    std::uint64_t bitstreamBytes = 0;
    std::uint64_t topLevelBlocks = 0;
    std::uint64_t blocksEntered = 0;
    std::uint32_t maxDepth = 0;
    std::uint64_t localAbbrevsDefined = 0;
    std::uint64_t blockInfoAbbrevsDefined = 0;
    std::uint64_t blockInfoSetBidRecords = 0;
    std::uint64_t recordsDecoded = 0;
    std::uint64_t abbreviatedRecords = 0;
    std::uint64_t unabbreviatedRecords = 0;
    std::uint64_t scalarFieldsDecoded = 0;
    std::uint64_t arrayElementsDecoded = 0;
    std::uint64_t blobBytesDecoded = 0;
    std::uint64_t finalBitPosition = 0;
};

struct Diagnostic {
    ErrorCode code = ErrorCode::Ok;
    std::string message;
    std::uint64_t bitOffset = 0;
    std::uint64_t byteOffset = 0;
    std::uint32_t depth = 0;
};

struct ParseResult {
    bool ok = false;
    ErrorCode error = ErrorCode::Ok;
    std::string errorMessage;
    Diagnostic diagnostic;
    SourceInfo source;
    ParseStats stats;
    std::vector<BlockInfoTable> blockInfoTables;
};

// Synchronous, allocation-bounded validation. The input buffer is not retained.
ParseResult validateBitcode(const std::uint8_t* data, std::size_t size,
                            const Config& config = Config{});
ParseResult validateBitcode(const std::vector<std::uint8_t>& bytes,
                            const Config& config = Config{});
ParseResult validateBitcode(const std::string& bytes,
                            const Config& config = Config{});

// Decode the LLVM Char6 alphabet: a..z = 0..25, A..Z = 26..51,
// 0..9 = 52..61, '.' = 62, '_' = 63.
char decodeChar6(std::uint8_t rawValue);

// Non-owning, LSB-first bit cursor matching LLVM's bit packing. All read
// methods are bounds-checked and never perform unchecked 64-bit shifts.
class BitCursor {
public:
    BitCursor(const std::uint8_t* data, std::size_t size);
    explicit BitCursor(const std::vector<std::uint8_t>& bytes);

    std::uint64_t positionBits() const noexcept;
    std::uint64_t totalBits() const noexcept;
    std::size_t sizeBytes() const noexcept;
    std::size_t bytePosition() const;
    bool atLimit() const;

    ErrorCode lastError() const noexcept;
    const std::string& lastErrorMessage() const;
    void clearError() noexcept;

    void setPositionBits(std::uint64_t position);
    void setBitLimit(std::uint64_t limit);
    std::uint64_t bitLimit() const noexcept;

    bool readFixed(unsigned width, std::uint64_t& value);
    bool readVbr(unsigned width, std::uint64_t& value);
    bool readChar6(char& decoded, std::uint8_t& rawValue);

    // Advance to the next 32-bit boundary. Fails if the boundary is past limit.
    bool alignTo32();

    // Return true iff every bit in [from, to) is zero.
    bool checkZeroPadding(std::uint64_t from, std::uint64_t to) const;

    // Advance over byteCount 8-bit fields after a 32-bit-aligned Blob header.
    bool skipBytes(std::uint64_t byteCount);

    // Decode a complete Blob: VBR6 length, pre-alignment, bytes, tail alignment.
    bool readBlob(std::uint64_t maxBytes, std::vector<std::uint8_t>& output);

private:
    bool readBits(unsigned width, std::uint64_t& value);
    void fail(ErrorCode code, std::string message);

    const std::uint8_t* data_;
    std::size_t size_;
    std::uint64_t position_ = 0;
    std::uint64_t limit_;
    ErrorCode error_ = ErrorCode::Ok;
    std::string error_message_;
};

} // namespace bitcode_guard
