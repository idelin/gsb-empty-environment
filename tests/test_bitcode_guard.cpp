#include "bitcode_guard/bitcode_guard.hpp"

#include <cstdint>
#include <fstream>
#include <functional>
#include <iostream>
#include <iterator>
#include <limits>
#include <random>
#include <string>
#include <vector>

#ifndef BITCODE_FIXTURE_DIR
#define BITCODE_FIXTURE_DIR ""
#endif

namespace {

int g_totalChecks = 0;
int g_failedChecks = 0;

#define CHECK(condition)                                                         \
    do {                                                                         \
        ++g_totalChecks;                                                         \
        if (!(condition)) {                                                      \
            ++g_failedChecks;                                                    \
            std::cerr << "CHECK failed at " << __FILE__ << ':' << __LINE__        \
                      << ": " << #condition << '\n';                            \
        }                                                                        \
    } while (0)

#define CHECK_EQ(actual, expected)                                               \
    do {                                                                         \
        ++g_totalChecks;                                                         \
        const auto checkActual = (actual);                                       \
        const auto checkExpected = (expected);                                   \
        if (!(checkActual == checkExpected)) {                                   \
            ++g_failedChecks;                                                    \
            std::cerr << "CHECK_EQ failed at " << __FILE__ << ':' << __LINE__     \
                      << ": " << #actual << " != " << #expected << '\n';         \
        }                                                                        \
    } while (0)

std::uint8_t char6Value(char value) {
    if (value >= 'a' && value <= 'z') {
        return static_cast<std::uint8_t>(value - 'a');
    }
    if (value >= 'A' && value <= 'Z') {
        return static_cast<std::uint8_t>(26 + value - 'A');
    }
    if (value >= '0' && value <= '9') {
        return static_cast<std::uint8_t>(52 + value - '0');
    }
    if (value == '.') {
        return 62;
    }
    return 63;
}

void writeLittleEndian32(std::vector<std::uint8_t>& bytes, std::size_t offset,
                         std::uint32_t value) {
    bytes[offset] = static_cast<std::uint8_t>(value & 0xFFU);
    bytes[offset + 1] = static_cast<std::uint8_t>((value >> 8) & 0xFFU);
    bytes[offset + 2] = static_cast<std::uint8_t>((value >> 16) & 0xFFU);
    bytes[offset + 3] = static_cast<std::uint8_t>((value >> 24) & 0xFFU);
}

class BitWriter {
public:
    BitWriter() = default;
    explicit BitWriter(std::vector<std::uint8_t> initial)
        : bytes_(std::move(initial)), bits_(bytes_.size() * 8U) {}

    const std::vector<std::uint8_t>& data() const { return bytes_; }
    std::vector<std::uint8_t>& mutableData() { return bytes_; }
    std::uint64_t bitPosition() const { return bits_; }
    std::size_t byteSize() const {
        return static_cast<std::size_t>((bits_ + 7U) / 8U);
    }

    void emitBit(std::uint64_t bit) {
        const std::size_t byteIndex = static_cast<std::size_t>(bits_ >> 3);
        if ((bits_ & 7ULL) == 0) {
            bytes_.push_back(0);
        }
        if ((bit & 1ULL) != 0) {
            bytes_[byteIndex] |=
                static_cast<std::uint8_t>(1U << (bits_ & 7ULL));
        }
        ++bits_;
    }

    void emitBits(std::uint64_t value, unsigned width) {
        for (unsigned i = 0; i < width; ++i) {
            emitBit((value >> i) & 1ULL);
        }
    }

    void emitFixed(std::uint64_t value, unsigned width) {
        emitBits(value, width);
    }

    void emitVbr(std::uint64_t value, unsigned width) {
        const std::uint64_t payloadMask = (1ULL << (width - 1U)) - 1ULL;
        while (value > payloadMask) {
            emitBits((value & payloadMask) | (1ULL << (width - 1U)), width);
            value >>= width - 1U;
        }
        emitBits(value, width);
    }

    void emitChar6(char value) {
        emitFixed(char6Value(value), 6U);
    }

    void alignTo32() {
        while ((bits_ & 31ULL) != 0) {
            emitBit(0);
        }
    }

    void appendBytes(const std::vector<std::uint8_t>& bytes) {
        bytes_.insert(bytes_.end(), bytes.begin(), bytes.end());
        bits_ += static_cast<std::uint64_t>(bytes.size()) * 8ULL;
    }

    void patchLittleEndian32(std::size_t offset, std::uint32_t value) {
        writeLittleEndian32(bytes_, offset, value);
    }

private:
    std::vector<std::uint8_t> bytes_;
    std::uint64_t bits_ = 0;
};

std::vector<std::uint8_t> rawMagic() {
    return {0x42U, 0x43U, 0xC0U, 0xDEU};
}

BitWriter rawStreamWriter() {
    return BitWriter(rawMagic());
}

std::vector<std::uint8_t> wrapBitcode(const std::vector<std::uint8_t>& raw,
                                      std::uint32_t offset = 20U,
                                      std::uint32_t version = 0U,
                                      std::uint32_t cpuType = 0xFFFFFFFFU) {
    std::vector<std::uint8_t> wrapper(static_cast<std::size_t>(offset) +
                                           raw.size(),
                                       0);
    writeLittleEndian32(wrapper, 0, 0x0B17C0DEU);
    writeLittleEndian32(wrapper, 4, version);
    writeLittleEndian32(wrapper, 8, offset);
    writeLittleEndian32(wrapper, 12, static_cast<std::uint32_t>(raw.size()));
    writeLittleEndian32(wrapper, 16, cpuType);
    std::copy(raw.begin(), raw.end(), wrapper.begin() + offset);
    return wrapper;
}

class BlockWriter {
public:
    BlockWriter(BitWriter& parent, std::uint64_t blockId,
                unsigned codeWidth, unsigned parentCodeWidth)
        : parent_(parent), codeWidth_(codeWidth) {
        parent_.emitFixed(1, parentCodeWidth);
        parent_.emitVbr(blockId, 8U);
        parent_.emitVbr(codeWidth, 4U);
        parent_.alignTo32();
        sizeOffset_ = parent_.byteSize();
        parent_.emitFixed(0, 32U);
    }

    BitWriter& body() { return body_; }

    void finish() {
        body_.emitFixed(0, codeWidth_);
        body_.alignTo32();
        const std::uint32_t words =
            static_cast<std::uint32_t>(body_.bitPosition() / 32ULL);
        parent_.appendBytes(body_.data());
        parent_.patchLittleEndian32(sizeOffset_, words);
    }

private:
    BitWriter& parent_;
    unsigned codeWidth_;
    std::size_t sizeOffset_ = 0;
    BitWriter body_;
};

using BodyBuilder = std::function<void(BitWriter&)>;

std::vector<std::uint8_t> buildBlockStream(std::uint64_t blockId,
                                           unsigned codeWidth,
                                           const BodyBuilder& buildBody) {
    BitWriter stream = rawStreamWriter();
    BlockWriter block(stream, blockId, codeWidth, 2U);
    buildBody(block.body());
    block.finish();
    return stream.data();
}

void buildNestedChain(BitWriter& body, int levels, unsigned codeWidth) {
    if (levels == 0) {
        return;
    }
    BlockWriter child(body, static_cast<std::uint64_t>(levels), codeWidth,
                      codeWidth);
    buildNestedChain(child.body(), levels - 1, codeWidth);
    child.finish();
}

bitcode_guard::ParseResult expectReject(
    const std::vector<std::uint8_t>& bytes,
    bitcode_guard::ErrorCode expected,
    const char* label) {
    const bitcode_guard::ParseResult result =
        bitcode_guard::validateBitcode(bytes);
    CHECK(!result.ok);
    CHECK_EQ(result.error, expected);
    if (result.error != expected) {
        std::cerr << label << ": got "
                  << bitcode_guard::errorCodeName(result.error) << ": "
                  << result.errorMessage << '\n';
    }
    return result;
}

void testBitCursorPrimitives() {
    {
        BitWriter writer;
        writer.emitVbr(27, 4U);
        const std::vector<std::uint8_t> bytes = writer.data();
        bitcode_guard::BitCursor cursor(bytes);
        std::uint64_t value = 0;
        CHECK(cursor.readVbr(4U, value));
        CHECK_EQ(value, 27U);
    }

    {
        BitWriter writer;
        writer.emitFixed(std::numeric_limits<std::uint64_t>::max(), 64U);
        const std::vector<std::uint8_t> bytes = writer.data();
        bitcode_guard::BitCursor cursor(bytes);
        std::uint64_t value = 0;
        CHECK(cursor.readFixed(64U, value));
        CHECK_EQ(value, std::numeric_limits<std::uint64_t>::max());
    }

    for (std::uint8_t raw = 0; raw < 64; ++raw) {
        const std::vector<std::uint8_t> bytes = {raw};
        bitcode_guard::BitCursor cursor(bytes);
        char decoded = 0;
        std::uint8_t actualRaw = 0;
        CHECK(cursor.readChar6(decoded, actualRaw));
        CHECK_EQ(actualRaw, raw);
        CHECK_EQ(decoded, bitcode_guard::decodeChar6(raw));
    }
    CHECK_EQ(bitcode_guard::decodeChar6(0), 'a');
    CHECK_EQ(bitcode_guard::decodeChar6(25), 'z');
    CHECK_EQ(bitcode_guard::decodeChar6(26), 'A');
    CHECK_EQ(bitcode_guard::decodeChar6(51), 'Z');
    CHECK_EQ(bitcode_guard::decodeChar6(52), '0');
    CHECK_EQ(bitcode_guard::decodeChar6(61), '9');
    CHECK_EQ(bitcode_guard::decodeChar6(62), '.');
    CHECK_EQ(bitcode_guard::decodeChar6(63), '_');

    {
        const std::vector<std::uint8_t> overflowBytes(16, 0xFFU);
        bitcode_guard::BitCursor cursor(overflowBytes);
        std::uint64_t value = 0;
        CHECK(!cursor.readVbr(2U, value));
        CHECK_EQ(cursor.lastError(),
                 bitcode_guard::ErrorCode::VbrOverflow);
    }

    {
        const std::vector<std::uint8_t> bytes = {0};
        bitcode_guard::BitCursor cursor(bytes);
        std::uint64_t value = 0;
        CHECK(!cursor.readFixed(0U, value));
        CHECK_EQ(cursor.lastError(),
                 bitcode_guard::ErrorCode::BitWidthOutOfRange);
        CHECK(!cursor.readFixed(65U, value));
        CHECK_EQ(cursor.lastError(),
                 bitcode_guard::ErrorCode::BitWidthOutOfRange);
    }
}

void testValidLocalAbbrevAndWrapper() {
    const std::vector<std::uint8_t> raw = buildBlockStream(
        200, 4U, [](BitWriter& body) {
            body.emitFixed(2, 4U);
            body.emitVbr(2, 5U);
            body.emitFixed(1, 1U);
            body.emitVbr(7, 8U);
            body.emitFixed(0, 1U);
            body.emitFixed(1, 3U);
            body.emitVbr(8, 5U);
            body.emitFixed(4, 4U);
            body.emitFixed(0xA5U, 8U);
        });

    const bitcode_guard::ParseResult rawResult =
        bitcode_guard::validateBitcode(raw);
    CHECK(rawResult.ok);
    if (!rawResult.ok) {
        std::cerr << "valid local stream rejected: "
                  << bitcode_guard::errorCodeName(rawResult.error) << ' '
                  << rawResult.errorMessage << '\n';
    }
    CHECK_EQ(rawResult.source.container,
             bitcode_guard::SourceInfo::Container::RawBitstream);
    CHECK_EQ(rawResult.stats.blocksEntered, 1U);
    CHECK_EQ(rawResult.stats.topLevelBlocks, 1U);
    CHECK_EQ(rawResult.stats.maxDepth, 1U);
    CHECK_EQ(rawResult.stats.localAbbrevsDefined, 1U);
    CHECK_EQ(rawResult.stats.abbreviatedRecords, 1U);
    CHECK_EQ(rawResult.stats.scalarFieldsDecoded, 1U);

    const std::vector<std::uint8_t> wrapped = wrapBitcode(raw);
    const bitcode_guard::ParseResult wrappedResult =
        bitcode_guard::validateBitcode(wrapped);
    CHECK(wrappedResult.ok);
    if (!wrappedResult.ok) {
        std::cerr << "wrapper stream rejected: "
                  << bitcode_guard::errorCodeName(wrappedResult.error) << ' '
                  << wrappedResult.errorMessage << '\n';
    }
    CHECK_EQ(wrappedResult.source.container,
             bitcode_guard::SourceInfo::Container::BitcodeWrapper);
    CHECK_EQ(wrappedResult.source.inputOffset, 20U);
    CHECK_EQ(wrappedResult.source.bitstreamBytes, raw.size());
    CHECK_EQ(wrappedResult.stats.blocksEntered, 1U);

    const std::string asString(
        reinterpret_cast<const char*>(wrapped.data()), wrapped.size());
    const bitcode_guard::ParseResult stringResult =
        bitcode_guard::validateBitcode(asString);
    CHECK(stringResult.ok);
}

void testArrayChar6AndBlob() {
    const std::vector<std::uint8_t> char6Stream = buildBlockStream(
        201, 4U, [](BitWriter& body) {
            body.emitFixed(2, 4U);
            body.emitVbr(3, 5U);
            body.emitFixed(1, 1U);
            body.emitVbr(3, 8U);
            body.emitFixed(0, 1U);
            body.emitFixed(3, 3U);
            body.emitFixed(0, 1U);
            body.emitFixed(4, 3U);
            body.emitFixed(4, 4U);
            body.emitVbr(5, 6U);
            for (char c : {'a', 'b', 'c', '.', '_'}) {
                body.emitChar6(c);
            }
        });

    const auto char6Result = bitcode_guard::validateBitcode(char6Stream);
    CHECK(char6Result.ok);
    if (!char6Result.ok) {
        std::cerr << "Char6/Array stream rejected: "
                  << char6Result.errorMessage << '\n';
    }
    CHECK_EQ(char6Result.stats.arrayElementsDecoded, 5U);
    CHECK_EQ(char6Result.stats.scalarFieldsDecoded, 5U);

    const std::vector<std::uint8_t> blobStream = buildBlockStream(
        202, 4U, [](BitWriter& body) {
            body.emitFixed(2, 4U);
            body.emitVbr(2, 5U);
            body.emitFixed(1, 1U);
            body.emitVbr(9, 8U);
            body.emitFixed(0, 1U);
            body.emitFixed(5, 3U);
            body.emitFixed(4, 4U);
            body.emitVbr(5, 6U);
            body.alignTo32();
            const std::uint8_t blob[5] = {1, 2, 3, 4, 5};
            for (std::uint8_t byte : blob) {
                body.emitFixed(byte, 8U);
            }
            body.alignTo32();
        });

    const auto blobResult = bitcode_guard::validateBitcode(blobStream);
    CHECK(blobResult.ok);
    if (!blobResult.ok) {
        std::cerr << "Blob stream rejected: " << blobResult.errorMessage
                  << '\n';
    }
    CHECK_EQ(blobResult.stats.blobBytesDecoded, 5U);
}

void testBlockInfoInheritance() {
    BitWriter stream = rawStreamWriter();
    {
        BlockWriter info(stream, 0, 2U, 2U);
        BitWriter& body = info.body();
        body.emitFixed(3, 2U);
        body.emitVbr(1, 6U);
        body.emitVbr(1, 6U);
        body.emitVbr(42, 6U);

        body.emitFixed(2, 2U);
        body.emitVbr(1, 5U);
        body.emitFixed(0, 1U);
        body.emitFixed(1, 3U);
        body.emitVbr(8, 5U);
        info.finish();
    }
    {
        BlockWriter target(stream, 42, 4U, 2U);
        BitWriter& body = target.body();
        body.emitFixed(4, 4U);
        body.emitFixed(0x5AU, 8U);
        target.finish();
    }

    const auto result = bitcode_guard::validateBitcode(stream.data());
    CHECK(result.ok);
    if (!result.ok) {
        std::cerr << "BLOCKINFO stream rejected: "
                  << bitcode_guard::errorCodeName(result.error) << ' '
                  << result.errorMessage << '\n';
    }
    CHECK_EQ(result.stats.blockInfoSetBidRecords, 1U);
    CHECK_EQ(result.stats.blockInfoAbbrevsDefined, 1U);
    CHECK_EQ(result.stats.localAbbrevsDefined, 0U);
    CHECK_EQ(result.stats.abbreviatedRecords, 1U);
    CHECK_EQ(result.blockInfoTables.size(), 1U);
    if (result.blockInfoTables.size() == 1U) {
        CHECK_EQ(result.blockInfoTables[0].blockId, 42U);
        CHECK_EQ(result.blockInfoTables[0].abbrevCount, 1U);
    }
}

void testUndefinedAbbrevReferences() {
    const std::vector<std::uint8_t> missingTable = buildBlockStream(
        7, 4U, [](BitWriter& body) {
            body.emitFixed(4, 4U);
            body.emitFixed(1, 8U);
        });
    expectReject(missingTable,
                 bitcode_guard::ErrorCode::UndefinedAbbrev,
                 "code without table");

    const std::vector<std::uint8_t> missingIndex = buildBlockStream(
        8, 4U, [](BitWriter& body) {
            body.emitFixed(2, 4U);
            body.emitVbr(1, 5U);
            body.emitFixed(0, 1U);
            body.emitFixed(1, 3U);
            body.emitVbr(8, 5U);
            body.emitFixed(5, 4U);
            body.emitFixed(1, 8U);
        });
    expectReject(missingIndex,
                 bitcode_guard::ErrorCode::UndefinedAbbrev,
                 "code beyond table");
}

void testDepthLimitAndConfigurableBoundary() {
    BitWriter stream = rawStreamWriter();
    BlockWriter root(stream, 100, 2U, 2U);
    buildNestedChain(root.body(), 40, 2U);
    root.finish();
    const std::vector<std::uint8_t> deep = stream.data();

    bitcode_guard::Config strictConfig;
    strictConfig.maxBlockDepth = 24;
    const auto strictResult =
        bitcode_guard::validateBitcode(deep, strictConfig);
    CHECK(!strictResult.ok);
    CHECK_EQ(strictResult.error,
             bitcode_guard::ErrorCode::BlockDepthExceeded);

    bitcode_guard::Config deepConfig;
    deepConfig.maxBlockDepth = 64;
    const auto deepResult = bitcode_guard::validateBitcode(deep, deepConfig);
    CHECK(deepResult.ok);
    if (!deepResult.ok) {
        std::cerr << "deep valid chain rejected: "
                  << bitcode_guard::errorCodeName(deepResult.error) << ' '
                  << deepResult.errorMessage << '\n';
    }
    CHECK_EQ(deepResult.stats.maxDepth, 41U);
    CHECK_EQ(deepResult.stats.blocksEntered, 41U);
}

void testCodeWidthAndBlockBoundary() {
    for (unsigned badWidth : {0U, 1U, 33U}) {
        BitWriter stream = rawStreamWriter();
        stream.emitFixed(1, 2U);
        stream.emitVbr(1, 8U);
        stream.emitVbr(badWidth, 4U);
        const auto result = bitcode_guard::validateBitcode(stream.data());
        CHECK(!result.ok);
        CHECK_EQ(result.error, bitcode_guard::ErrorCode::CodeWidthInvalid);
    }

    const std::vector<std::uint8_t> width32 = buildBlockStream(
        9, 32U, [](BitWriter& body) {
            body.emitFixed(2, 32U);
            body.emitVbr(0, 5U);
            body.emitFixed(4, 32U);
        });
    const auto width32Result = bitcode_guard::validateBitcode(width32);
    CHECK(width32Result.ok);
    if (!width32Result.ok) {
        std::cerr << "code width 32 rejected: " << width32Result.errorMessage
                  << '\n';
    }

    {
        BitWriter stream = rawStreamWriter();
        stream.emitFixed(1, 2U);
        stream.emitVbr(8, 8U);
        stream.emitVbr(2, 4U);
        stream.alignTo32();
        stream.emitFixed(0xFFFFFFFFU, 32U);
        expectReject(stream.data(),
                     bitcode_guard::ErrorCode::BlockBoundaryExceeded,
                     "huge block length");
    }

    {
        BitWriter stream = rawStreamWriter();
        stream.emitFixed(1, 2U);
        stream.emitVbr(8, 8U);
        stream.emitVbr(2, 4U);
        stream.alignTo32();
        stream.emitFixed(0, 32U);
        expectReject(stream.data(),
                     bitcode_guard::ErrorCode::BlockSizeInvalid,
                     "zero block length");
    }

    {
        BitWriter stream = rawStreamWriter();
        stream.emitFixed(1, 2U);
        stream.emitVbr(8, 8U);
        stream.emitVbr(2, 4U);
        while ((stream.bitPosition() & 31ULL) != 0) {
            stream.emitBit(1);
        }
        stream.emitFixed(1, 32U);
        expectReject(stream.data(),
                     bitcode_guard::ErrorCode::PaddingNotEmpty,
                     "nonzero alignment padding");
    }
}

void testMalformedAbbrevDefinitions() {
    const std::vector<std::uint8_t> tooManyOperands = buildBlockStream(
        300, 4U, [](BitWriter& body) {
            body.emitFixed(2, 4U);
            body.emitVbr(257, 5U);
        });
    expectReject(tooManyOperands,
                 bitcode_guard::ErrorCode::InvalidAbbrevCount,
                 "operand count limit");

    const std::vector<std::uint8_t> badEncoding = buildBlockStream(
        301, 4U, [](BitWriter& body) {
            body.emitFixed(2, 4U);
            body.emitVbr(1, 5U);
            body.emitFixed(0, 1U);
            body.emitFixed(6, 3U);
        });
    expectReject(badEncoding,
                 bitcode_guard::ErrorCode::InvalidAbbrevEncoding,
                 "encoding code 6");

    const std::vector<std::uint8_t> fixedWidthZero = buildBlockStream(
        302, 4U, [](BitWriter& body) {
            body.emitFixed(2, 4U);
            body.emitVbr(1, 5U);
            body.emitFixed(0, 1U);
            body.emitFixed(1, 3U);
            body.emitVbr(0, 5U);
        });
    expectReject(fixedWidthZero,
                 bitcode_guard::ErrorCode::AbbrevWidthInvalid,
                 "Fixed width zero");

    const std::vector<std::uint8_t> vbrWidthOne = buildBlockStream(
        303, 4U, [](BitWriter& body) {
            body.emitFixed(2, 4U);
            body.emitVbr(1, 5U);
            body.emitFixed(0, 1U);
            body.emitFixed(2, 3U);
            body.emitVbr(1, 5U);
        });
    expectReject(vbrWidthOne,
                 bitcode_guard::ErrorCode::AbbrevWidthInvalid,
                 "VBR width one");

    const std::vector<std::uint8_t> vbrWidth33 = buildBlockStream(
        304, 4U, [](BitWriter& body) {
            body.emitFixed(2, 4U);
            body.emitVbr(1, 5U);
            body.emitFixed(0, 1U);
            body.emitFixed(2, 3U);
            body.emitVbr(33, 5U);
        });
    expectReject(vbrWidth33,
                 bitcode_guard::ErrorCode::AbbrevWidthInvalid,
                 "VBR width 33");

    const std::vector<std::uint8_t> arrayWithoutElement = buildBlockStream(
        305, 4U, [](BitWriter& body) {
            body.emitFixed(2, 4U);
            body.emitVbr(1, 5U);
            body.emitFixed(0, 1U);
            body.emitFixed(3, 3U);
        });
    expectReject(arrayWithoutElement,
                 bitcode_guard::ErrorCode::AbbrevStructureInvalid,
                 "Array without element");

    const std::vector<std::uint8_t> blobNotLast = buildBlockStream(
        306, 4U, [](BitWriter& body) {
            body.emitFixed(2, 4U);
            body.emitVbr(2, 5U);
            body.emitFixed(0, 1U);
            body.emitFixed(5, 3U);
            body.emitFixed(0, 1U);
            body.emitFixed(4, 3U);
        });
    expectReject(blobNotLast,
                 bitcode_guard::ErrorCode::AbbrevStructureInvalid,
                 "Blob not last");
}

void testContainerValidation() {
    expectReject(std::vector<std::uint8_t>{},
                 bitcode_guard::ErrorCode::EmptyInput, "empty");
    expectReject(std::vector<std::uint8_t>{1, 2, 3},
                 bitcode_guard::ErrorCode::InvalidBitcodeMagic,
                 "short magic");
    expectReject(std::vector<std::uint8_t>{0, 0, 0, 0, 0, 0, 0, 0},
                 bitcode_guard::ErrorCode::InvalidBitcodeMagic,
                 "bad raw magic");

    std::vector<std::uint8_t> shortWrapper(10, 0);
    writeLittleEndian32(shortWrapper, 0, 0x0B17C0DEU);
    expectReject(shortWrapper,
                 bitcode_guard::ErrorCode::InvalidWrapperHeader,
                 "short wrapper");

    const std::vector<std::uint8_t> raw = buildBlockStream(
        500, 2U, [](BitWriter& body) {
            body.emitFixed(2, 2U);
            body.emitVbr(0, 5U);
        });
    {
        const std::vector<std::uint8_t> withoutMagic(raw.begin() + 4,
                                                    raw.end());
        bitcode_guard::Config genericConfig;
        genericConfig.requireLlvmMagic = false;
        const auto genericResult =
            bitcode_guard::validateBitcode(withoutMagic, genericConfig);
        CHECK(genericResult.ok);
        if (!genericResult.ok) {
            std::cerr << "generic no-magic stream rejected: "
                      << genericResult.errorMessage << '\n';
        }
        CHECK_EQ(genericResult.stats.blocksEntered, 1U);
    }
    std::vector<std::uint8_t> badVersion = wrapBitcode(raw, 20U, 1U);
    expectReject(badVersion,
                 bitcode_guard::ErrorCode::UnsupportedWrapperVersion,
                 "wrapper version");

    std::vector<std::uint8_t> outOfRange(20, 0);
    writeLittleEndian32(outOfRange, 0, 0x0B17C0DEU);
    writeLittleEndian32(outOfRange, 8, 20U);
    writeLittleEndian32(outOfRange, 12, 100U);
    expectReject(outOfRange, bitcode_guard::ErrorCode::WrapperRange,
                 "wrapper range");

    std::vector<std::uint8_t> misalignedOffset(24, 0);
    writeLittleEndian32(misalignedOffset, 0, 0x0B17C0DEU);
    writeLittleEndian32(misalignedOffset, 8, 21U);
    writeLittleEndian32(misalignedOffset, 12, 0U);
    expectReject(misalignedOffset, bitcode_guard::ErrorCode::WrapperRange,
                 "misaligned wrapper offset");
}

void testTruncationAndMutation() {
    const std::vector<std::uint8_t> valid = buildBlockStream(
        600, 4U, [](BitWriter& body) {
            body.emitFixed(2, 4U);
            body.emitVbr(2, 5U);
            body.emitFixed(1, 1U);
            body.emitVbr(1, 8U);
            body.emitFixed(0, 1U);
            body.emitFixed(2, 3U);
            body.emitVbr(6, 5U);
            body.emitFixed(4, 4U);
            body.emitVbr(123, 6U);
        });

    for (std::size_t cut = 1; cut < valid.size(); ++cut) {
        std::vector<std::uint8_t> prefix(valid.begin(),
                                          valid.begin() +
                                              static_cast<std::ptrdiff_t>(cut));
        const auto result = bitcode_guard::validateBitcode(prefix);
        if (result.ok) {
            ++g_failedChecks;
            std::cerr << "truncated prefix accepted at cut " << cut << '\n';
            return;
        }
        ++g_totalChecks;
    }

    std::mt19937 rng(0x5EED1234U);
    for (int iteration = 0; iteration < 500; ++iteration) {
        std::vector<std::uint8_t> mutated = valid;
        const int changes = 1 + static_cast<int>(rng() % 4U);
        for (int change = 0; change < changes; ++change) {
            const std::size_t index = rng() % mutated.size();
            const unsigned mode = rng() % 3U;
            if (mode == 0) {
                mutated[index] = static_cast<std::uint8_t>(rng() % 256U);
            } else if (mode == 1) {
                mutated[index] ^= static_cast<std::uint8_t>(1U << (rng() % 8U));
            } else if (mutated.size() > 4U) {
                mutated.erase(mutated.begin() +
                              static_cast<std::ptrdiff_t>(index % mutated.size()));
            }
        }
        const auto result = bitcode_guard::validateBitcode(mutated);
        ++g_totalChecks;
        if (!result.ok && result.error == bitcode_guard::ErrorCode::Ok) {
            ++g_failedChecks;
            std::cerr << "mutation returned Ok error code\n";
        }
    }
}

void testRealClangFixture() {
    const std::string fixtureDirectory = BITCODE_FIXTURE_DIR;
    if (fixtureDirectory.empty()) {
        std::cout << "SKIP real Clang fixture (BITCODE_FIXTURE_DIR not set)\n";
        return;
    }

    const std::string path =
        fixtureDirectory + "/apple_clang_hello.bc";
    std::ifstream input(path, std::ios::binary);
    if (!input) {
        std::cerr << "SKIP real Clang fixture: cannot open " << path << '\n';
        return;
    }
    const std::vector<std::uint8_t> bytes(
        (std::istreambuf_iterator<char>(input)),
        std::istreambuf_iterator<char>());

    const auto result = bitcode_guard::validateBitcode(bytes);
    CHECK(result.ok);
    if (!result.ok) {
        std::cerr << "real Clang fixture rejected: "
                  << bitcode_guard::errorCodeName(result.error) << ' '
                  << result.errorMessage << " bit="
                  << result.diagnostic.bitOffset << '\n';
        return;
    }
    CHECK_EQ(result.source.container,
             bitcode_guard::SourceInfo::Container::BitcodeWrapper);
    CHECK_EQ(result.stats.blocksEntered, 12U);
    CHECK_EQ(result.stats.maxDepth, 2U);
    CHECK_EQ(result.stats.blockInfoAbbrevsDefined, 26U);
    CHECK_EQ(result.stats.localAbbrevsDefined, 23U);
    CHECK_EQ(result.blockInfoTables.size(), 3U);
}

} // namespace

int main() {
    testBitCursorPrimitives();
    testValidLocalAbbrevAndWrapper();
    testArrayChar6AndBlob();
    testBlockInfoInheritance();
    testUndefinedAbbrevReferences();
    testDepthLimitAndConfigurableBoundary();
    testCodeWidthAndBlockBoundary();
    testMalformedAbbrevDefinitions();
    testContainerValidation();
    testTruncationAndMutation();
    testRealClangFixture();

    std::cout << "bitcode guard checks: " << g_totalChecks
              << ", failures: " << g_failedChecks << '\n';
    return g_failedChecks == 0 ? 0 : 1;
}
