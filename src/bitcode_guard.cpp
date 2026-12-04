#include "bitcode_guard/bitcode_guard.hpp"

#include <algorithm>
#include <cstring>
#include <exception>
#include <limits>
#include <string>
#include <unordered_map>
#include <utility>
#include <vector>

namespace bitcode_guard {

namespace {

constexpr std::uint32_t kWrapperMagic = 0x0B17C0DEU;
constexpr std::uint8_t kRawMagic[4] = {0x42U, 0x43U, 0xC0U, 0xDEU};
constexpr std::uint64_t kBitsPerWord = 32ULL;
constexpr std::uint64_t kMaxUint64 = std::numeric_limits<std::uint64_t>::max();

std::uint32_t readLittleEndian32(const std::uint8_t* bytes) {
    return static_cast<std::uint32_t>(bytes[0]) |
           (static_cast<std::uint32_t>(bytes[1]) << 8) |
           (static_cast<std::uint32_t>(bytes[2]) << 16) |
           (static_cast<std::uint32_t>(bytes[3]) << 24);
}

std::uint64_t totalBitsFor(std::size_t size) {
    if (size <= std::numeric_limits<std::size_t>::max() / 8U) {
        return static_cast<std::uint64_t>(size) * 8ULL;
    }
    return kMaxUint64;
}

struct ParseFailure : std::exception {
    ErrorCode code;
    std::string message;
    std::uint64_t bitOffset;
    std::uint32_t depth;

    ParseFailure(ErrorCode failureCode, std::string failureMessage,
                 std::uint64_t offset, std::uint32_t currentDepth)
        : code(failureCode),
          message(std::move(failureMessage)),
          bitOffset(offset),
          depth(currentDepth) {}

    const char* what() const noexcept override {
        return message.c_str();
    }
};

enum class AbbrevOperandKind {
    Literal,
    Fixed,
    Vbr,
    Array,
    Char6,
    Blob
};

struct AbbrevOperand {
    AbbrevOperandKind kind = AbbrevOperandKind::Literal;
    std::uint64_t literal = 0;
    unsigned width = 0;
};

struct Abbrev {
    std::vector<AbbrevOperand> operands;
};

struct Frame {
    std::uint64_t blockId = 0;
    unsigned codeWidth = 2;
    std::uint32_t depth = 0;
    std::uint64_t endBit = 0;
    std::vector<Abbrev> abbrevs;
    bool blockInfo = false;
    bool blockInfoTargetSet = false;
    std::uint64_t blockInfoTarget = 0;
};

bool validConfig(const Config& config) {
    return config.maxInputBytes > 0 &&
           config.maxBlockDepth > 0 &&
           config.maxBlockDepth <= 256 &&
           config.minCodeWidth >= 1 &&
           config.maxCodeWidth <= 32 &&
           config.minCodeWidth <= config.maxCodeWidth &&
           config.maxFixedWidth >= 1 &&
           config.maxFixedWidth <= 64 &&
           config.maxVbrWidth >= 2 &&
           config.maxVbrWidth <= 32 &&
           config.maxAbbrevsPerBlock > 0 &&
           config.maxAbbrevOperands > 0 &&
           config.maxUnabbrevOperands > 0 &&
           config.maxArrayLength > 0 &&
           config.maxBlobBytes > 0 &&
           config.maxBlobBytes <= static_cast<std::uint64_t>(
               std::numeric_limits<std::size_t>::max());
}

} // namespace

const char* errorCodeName(ErrorCode code) {
    switch (code) {
    case ErrorCode::Ok: return "Ok";
    case ErrorCode::InputTooLarge: return "InputTooLarge";
    case ErrorCode::EmptyInput: return "EmptyInput";
    case ErrorCode::InvalidWrapperMagic: return "InvalidWrapperMagic";
    case ErrorCode::InvalidWrapperHeader: return "InvalidWrapperHeader";
    case ErrorCode::UnsupportedWrapperVersion: return "UnsupportedWrapperVersion";
    case ErrorCode::WrapperRange: return "WrapperRange";
    case ErrorCode::InvalidBitcodeMagic: return "InvalidBitcodeMagic";
    case ErrorCode::TruncatedBitstream: return "TruncatedBitstream";
    case ErrorCode::BitWidthOutOfRange: return "BitWidthOutOfRange";
    case ErrorCode::VbrOverflow: return "VbrOverflow";
    case ErrorCode::AlignmentViolation: return "AlignmentViolation";
    case ErrorCode::BlockDepthExceeded: return "BlockDepthExceeded";
    case ErrorCode::CodeWidthInvalid: return "CodeWidthInvalid";
    case ErrorCode::BlockSizeInvalid: return "BlockSizeInvalid";
    case ErrorCode::BlockBoundaryExceeded: return "BlockBoundaryExceeded";
    case ErrorCode::MissingEndBlock: return "MissingEndBlock";
    case ErrorCode::PaddingNotEmpty: return "PaddingNotEmpty";
    case ErrorCode::InvalidAbbrevCount: return "InvalidAbbrevCount";
    case ErrorCode::InvalidAbbrevEncoding: return "InvalidAbbrevEncoding";
    case ErrorCode::AbbrevWidthInvalid: return "AbbrevWidthInvalid";
    case ErrorCode::AbbrevStructureInvalid: return "AbbrevStructureInvalid";
    case ErrorCode::AbbrevTableLimit: return "AbbrevTableLimit";
    case ErrorCode::UndefinedAbbrev: return "UndefinedAbbrev";
    case ErrorCode::OperandCountLimit: return "OperandCountLimit";
    case ErrorCode::ArrayLengthTooLarge: return "ArrayLengthTooLarge";
    case ErrorCode::BlobLengthTooLarge: return "BlobLengthTooLarge";
    case ErrorCode::BlockInfoSequence: return "BlockInfoSequence";
    case ErrorCode::ConfigInvalid: return "ConfigInvalid";
    case ErrorCode::InternalError: return "InternalError";
    }
    return "Unknown";
}

char decodeChar6(std::uint8_t rawValue) {
    static const char kAlphabet[] =
        "abcdefghijklmnopqrstuvwxyz"
        "ABCDEFGHIJKLMNOPQRSTUVWXYZ"
        "0123456789._";
    return kAlphabet[rawValue & 0x3FU];
}

BitCursor::BitCursor(const std::uint8_t* data, std::size_t size)
    : data_(data), size_(size), limit_(totalBitsFor(size)) {}

BitCursor::BitCursor(const std::vector<std::uint8_t>& bytes)
    : BitCursor(bytes.data(), bytes.size()) {}

std::uint64_t BitCursor::positionBits() const noexcept {
    return position_;
}

std::uint64_t BitCursor::totalBits() const noexcept {
    return totalBitsFor(size_);
}

std::size_t BitCursor::sizeBytes() const noexcept {
    return size_;
}

std::size_t BitCursor::bytePosition() const {
    return static_cast<std::size_t>(position_ / 8ULL);
}

bool BitCursor::atLimit() const {
    return position_ >= limit_;
}

ErrorCode BitCursor::lastError() const noexcept {
    return error_;
}

const std::string& BitCursor::lastErrorMessage() const {
    return error_message_;
}

void BitCursor::clearError() noexcept {
    error_ = ErrorCode::Ok;
    error_message_.clear();
}

void BitCursor::setPositionBits(std::uint64_t position) {
    position_ = position;
}

void BitCursor::setBitLimit(std::uint64_t limit) {
    limit_ = std::min(limit, totalBits());
}

std::uint64_t BitCursor::bitLimit() const noexcept {
    return limit_;
}

void BitCursor::fail(ErrorCode code, std::string message) {
    error_ = code;
    error_message_ = std::move(message);
}

bool BitCursor::readBits(unsigned width, std::uint64_t& value) {
    if (error_ != ErrorCode::Ok) {
        return false;
    }
    if (width == 0 || width > 64U) {
        fail(ErrorCode::BitWidthOutOfRange,
             "fixed field width must be in [1, 64]");
        return false;
    }

    const std::uint64_t total = totalBits();
    if (position_ > limit_ || width > limit_ - position_ ||
        position_ > total || width > total - position_) {
        fail(ErrorCode::TruncatedBitstream,
             "bit field exceeds the bounded bitstream");
        return false;
    }

    std::uint64_t result = 0;
    for (unsigned bitIndex = 0; bitIndex < width; ++bitIndex) {
        const std::uint64_t bitPosition = position_ + bitIndex;
        const std::uint8_t bit =
            static_cast<std::uint8_t>(
                (data_[static_cast<std::size_t>(bitPosition >> 3)] >>
                 (bitPosition & 7ULL)) & 1U);
        result |= static_cast<std::uint64_t>(bit) << bitIndex;
    }

    position_ += width;
    value = result;
    return true;
}

bool BitCursor::readFixed(unsigned width, std::uint64_t& value) {
    return readBits(width, value);
}

bool BitCursor::readVbr(unsigned width, std::uint64_t& value) {
    if (error_ != ErrorCode::Ok) {
        return false;
    }
    if (width < 2U || width > 32U) {
        fail(ErrorCode::BitWidthOutOfRange,
             "VBR chunk width must be in [2, 32]");
        return false;
    }

    const unsigned payloadBits = width - 1U;
    const std::uint64_t payloadMask = (1ULL << payloadBits) - 1ULL;
    std::uint64_t result = 0;
    unsigned shift = 0;

    for (;;) {
        if (shift >= 64U) {
            fail(ErrorCode::VbrOverflow,
                 "VBR value exceeds 64 bits or shift would wrap");
            return false;
        }
        std::uint64_t chunk = 0;
        if (!readBits(width, chunk)) {
            return false;
        }

        const std::uint64_t payload = chunk & payloadMask;
        const std::uint64_t continuation = (chunk >> payloadBits) & 1ULL;

        if (payload != 0) {
            unsigned highestPayloadBit = 0;
            std::uint64_t probe = payload;
            while (probe >>= 1) {
                ++highestPayloadBit;
            }
            if (shift + highestPayloadBit >= 64U) {
                fail(ErrorCode::VbrOverflow,
                     "VBR value exceeds 64 bits or shift would wrap");
                return false;
            }
        }
        result |= payload << shift;

        if (continuation == 0) {
            value = result;
            return true;
        }
        shift += payloadBits;
        if (shift > 64U) {
            fail(ErrorCode::VbrOverflow,
                 "VBR continuation count exceeds 64-bit shift budget");
            return false;
        }
    }
}

bool BitCursor::readChar6(char& decoded, std::uint8_t& rawValue) {
    std::uint64_t raw = 0;
    if (!readFixed(6U, raw)) {
        return false;
    }
    rawValue = static_cast<std::uint8_t>(raw);
    decoded = decodeChar6(rawValue);
    return true;
}

bool BitCursor::alignTo32() {
    if (error_ != ErrorCode::Ok) {
        return false;
    }
    if (position_ > kMaxUint64 - 31ULL) {
        fail(ErrorCode::AlignmentViolation, "32-bit alignment position overflow");
        return false;
    }

    const std::uint64_t aligned = (position_ + 31ULL) & ~31ULL;
    if (aligned > limit_) {
        fail(ErrorCode::AlignmentViolation,
             "32-bit alignment crosses the current block boundary");
        return false;
    }
    position_ = aligned;
    return true;
}

bool BitCursor::checkZeroPadding(std::uint64_t from, std::uint64_t to) const {
    if (from > to || to > totalBits()) {
        return false;
    }

    std::uint64_t bit = from;
    while (bit < to) {
        if ((bit & 7ULL) == 0) {
            const std::uint64_t wholeBytes = (to - bit) / 8ULL;
            const std::size_t byteIndex = static_cast<std::size_t>(bit >> 3);
            const std::size_t availableBytes = size_ - byteIndex;
            const std::size_t count = static_cast<std::size_t>(
                std::min<std::uint64_t>(wholeBytes, availableBytes));
            for (std::size_t i = 0; i < count; ++i) {
                if (data_[byteIndex + i] != 0) {
                    return false;
                }
            }
            bit += static_cast<std::uint64_t>(count) * 8ULL;
        }

        if (bit < to) {
            const std::size_t byteIndex = static_cast<std::size_t>(bit >> 3);
            const unsigned bitInByte = static_cast<unsigned>(bit & 7ULL);
            if (((data_[byteIndex] >> bitInByte) & 1U) != 0) {
                return false;
            }
            ++bit;
        }
    }
    return true;
}

bool BitCursor::skipBytes(std::uint64_t byteCount) {
    if (error_ != ErrorCode::Ok) {
        return false;
    }
    if (byteCount > kMaxUint64 / 8ULL) {
        fail(ErrorCode::TruncatedBitstream, "Blob byte count overflow");
        return false;
    }
    const std::uint64_t bitCount = byteCount * 8ULL;
    if (position_ > limit_ || bitCount > limit_ - position_) {
        fail(ErrorCode::TruncatedBitstream, "Blob exceeds block boundary");
        return false;
    }
    position_ += bitCount;
    return true;
}

bool BitCursor::readBlob(std::uint64_t maxBytes,
                         std::vector<std::uint8_t>& output) {
    std::uint64_t length = 0;
    if (!readVbr(6U, length)) {
        return false;
    }
    if (length > maxBytes) {
        fail(ErrorCode::BlobLengthTooLarge, "Blob length exceeds policy limit");
        return false;
    }
    if (!alignTo32()) {
        return false;
    }

    const std::size_t byteIndex = static_cast<std::size_t>(position_ / 8ULL);
    if (!skipBytes(length)) {
        return false;
    }
    if (length > static_cast<std::uint64_t>(size_ - byteIndex)) {
        fail(ErrorCode::TruncatedBitstream, "Blob bytes exceed input");
        return false;
    }

    output.clear();
    output.resize(static_cast<std::size_t>(length));
    if (length != 0) {
        std::memcpy(output.data(), data_ + byteIndex,
                    static_cast<std::size_t>(length));
    }
    return alignTo32();
}

namespace {

class Parser {
public:
    Parser(const std::uint8_t* data, std::size_t size, const Config& config,
           ParseResult& result)
        : cursor_(data, size), config_(config), result_(result) {
        cursor_.setBitLimit(cursor_.totalBits());
    }

    void run(std::uint64_t startBit) {
        cursor_.setPositionBits(startBit);
        parseRoot();
        result_.stats.finalBitPosition = cursor_.positionBits();
        if (result_.stats.blocksEntered == 0) {
            throw ParseFailure(ErrorCode::TruncatedBitstream,
                                "bitstream contains no ENTER_SUBBLOCK block",
                                cursor_.positionBits(), depth_);
        }

        for (const auto& entry : block_info_) {
            result_.blockInfoTables.push_back(
                {entry.first, entry.second.size()});
        }
        std::sort(result_.blockInfoTables.begin(),
                  result_.blockInfoTables.end(),
                  [](const BlockInfoTable& left, const BlockInfoTable& right) {
                      return left.blockId < right.blockId;
                  });
    }

private:
    enum class ReservedCode : unsigned {
        EndBlock = 0,
        EnterSubblock = 1,
        DefineAbbrev = 2,
        UnabbrevRecord = 3
    };

    [[noreturn]] void raise(ErrorCode code, const std::string& message) {
        throw ParseFailure(code, message, cursor_.positionBits(), depth_);
    }

    void requireCursor(bool succeeded) {
        if (!succeeded) {
            throw ParseFailure(cursor_.lastError(),
                              cursor_.lastErrorMessage(),
                              cursor_.positionBits(), depth_);
        }
    }

    std::uint64_t readCode(unsigned width) {
        std::uint64_t code = 0;
        requireCursor(cursor_.readFixed(width, code));
        return code;
    }

    void parseRoot() {
        Frame root;
        root.codeWidth = 2;
        root.depth = 0;
        root.endBit = cursor_.totalBits();
        depth_ = 0;

        while (cursor_.positionBits() < root.endBit) {
            const std::uint64_t code = readCode(root.codeWidth);
            if (code == static_cast<std::uint64_t>(ReservedCode::EndBlock)) {
                break;
            }
            dispatch(root, code);
        }
    }

    void parseFrame(Frame& frame) {
        depth_ = frame.depth;

        while (cursor_.positionBits() < frame.endBit) {
            const std::uint64_t code = readCode(frame.codeWidth);
            if (code == static_cast<std::uint64_t>(ReservedCode::EndBlock)) {
                const std::uint64_t afterEndCode = cursor_.positionBits();
                if (config_.requireZeroPadding &&
                    !cursor_.checkZeroPadding(afterEndCode, frame.endBit)) {
                    raise(ErrorCode::PaddingNotEmpty,
                          "non-zero padding before declared block boundary");
                }
                cursor_.setPositionBits(frame.endBit);
                return;
            }
            dispatch(frame, code);
        }

        raise(ErrorCode::MissingEndBlock,
              "block reached its declared boundary without END_BLOCK");
    }

    void dispatch(Frame& frame, std::uint64_t code) {
        if (code == static_cast<std::uint64_t>(ReservedCode::EnterSubblock)) {
            parseEnterSubblock(frame);
        } else if (code == static_cast<std::uint64_t>(ReservedCode::DefineAbbrev)) {
            parseDefineAbbrev(frame);
        } else if (code == static_cast<std::uint64_t>(ReservedCode::UnabbrevRecord)) {
            parseUnabbreviatedRecord(frame);
        } else {
            parseAbbreviatedRecord(frame, code);
        }
    }

    void parseEnterSubblock(Frame& parent) {
        std::uint64_t blockId = 0;
        std::uint64_t codeWidth = 0;
        requireCursor(cursor_.readVbr(8U, blockId));
        requireCursor(cursor_.readVbr(4U, codeWidth));

        if (codeWidth < config_.minCodeWidth ||
            codeWidth > config_.maxCodeWidth) {
            raise(ErrorCode::CodeWidthInvalid,
                  "new abbreviation code width is outside policy range");
        }

        const std::uint64_t beforeAlignment = cursor_.positionBits();
        requireCursor(cursor_.alignTo32());
        const std::uint64_t sizeFieldBit = cursor_.positionBits();
        if (config_.requireZeroPadding &&
            !cursor_.checkZeroPadding(beforeAlignment, sizeFieldBit)) {
            raise(ErrorCode::PaddingNotEmpty,
                  "non-zero alignment padding before block length");
        }

        std::uint64_t declaredWords = 0;
        requireCursor(cursor_.readFixed(32U, declaredWords));
        const std::uint64_t afterSizeField = cursor_.positionBits();

        if (declaredWords == 0) {
            raise(ErrorCode::BlockSizeInvalid,
                  "declared block length is zero words");
        }
        if (declaredWords > (kMaxUint64 - afterSizeField) / kBitsPerWord) {
            raise(ErrorCode::BlockBoundaryExceeded,
                  "declared block length overflows bit position");
        }

        const std::uint64_t childEndBit = afterSizeField + declaredWords * 32ULL;
        if (childEndBit > parent.endBit) {
            raise(ErrorCode::BlockBoundaryExceeded,
                  "declared block boundary exceeds enclosing block");
        }

        const std::uint32_t childDepth = parent.depth + 1U;
        if (childDepth > config_.maxBlockDepth) {
            raise(ErrorCode::BlockDepthExceeded,
                  "subblock nesting depth exceeds security limit");
        }

        Frame child;
        child.blockId = blockId;
        child.codeWidth = static_cast<unsigned>(codeWidth);
        child.depth = childDepth;
        child.endBit = childEndBit;
        child.blockInfo = (blockId == 0);

        if (!child.blockInfo) {
            const auto inherited = block_info_.find(blockId);
            if (inherited != block_info_.end()) {
                child.abbrevs = inherited->second;
            }
        }

        ++result_.stats.blocksEntered;
        result_.stats.maxDepth = std::max(result_.stats.maxDepth, childDepth);
        if (parent.depth == 0) {
            ++result_.stats.topLevelBlocks;
        }

        cursor_.setBitLimit(child.endBit);
        parseFrame(child);
        cursor_.setBitLimit(parent.endBit);
        cursor_.setPositionBits(child.endBit);
    }

    Abbrev parseAbbrevDefinition() {
        std::uint64_t operandCount = 0;
        requireCursor(cursor_.readVbr(5U, operandCount));
        if (operandCount > config_.maxAbbrevOperands) {
            raise(ErrorCode::InvalidAbbrevCount,
                  "abbreviation operand count exceeds policy limit");
        }

        Abbrev abbrev;
        abbrev.operands.reserve(static_cast<std::size_t>(operandCount));

        for (std::uint64_t index = 0; index < operandCount; ++index) {
            std::uint64_t literalFlag = 0;
            requireCursor(cursor_.readFixed(1U, literalFlag));

            AbbrevOperand operand;
            if (literalFlag != 0) {
                std::uint64_t literalValue = 0;
                requireCursor(cursor_.readVbr(8U, literalValue));
                operand.kind = AbbrevOperandKind::Literal;
                operand.literal = literalValue;
            } else {
                std::uint64_t encoding = 0;
                requireCursor(cursor_.readFixed(3U, encoding));

                switch (encoding) {
                case 1: {
                    std::uint64_t width = 0;
                    requireCursor(cursor_.readVbr(5U, width));
                    if (width < 1U || width > config_.maxFixedWidth) {
                        raise(ErrorCode::AbbrevWidthInvalid,
                              "Fixed abbreviation width is outside policy range");
                    }
                    operand.kind = AbbrevOperandKind::Fixed;
                    operand.width = static_cast<unsigned>(width);
                    break;
                }
                case 2: {
                    std::uint64_t width = 0;
                    requireCursor(cursor_.readVbr(5U, width));
                    if (width < 2U || width > config_.maxVbrWidth) {
                        raise(ErrorCode::AbbrevWidthInvalid,
                              "VBR abbreviation width is outside policy range");
                    }
                    operand.kind = AbbrevOperandKind::Vbr;
                    operand.width = static_cast<unsigned>(width);
                    break;
                }
                case 3:
                    operand.kind = AbbrevOperandKind::Array;
                    break;
                case 4:
                    operand.kind = AbbrevOperandKind::Char6;
                    break;
                case 5:
                    operand.kind = AbbrevOperandKind::Blob;
                    break;
                default:
                    raise(ErrorCode::InvalidAbbrevEncoding,
                          "unknown abbreviation operand encoding");
                }
            }
            abbrev.operands.push_back(operand);
        }

        validateAbbrevStructure(abbrev);
        return abbrev;
    }

    void validateAbbrevStructure(const Abbrev& abbrev) {
        int arrayIndex = -1;
        int blobIndex = -1;

        for (std::size_t i = 0; i < abbrev.operands.size(); ++i) {
            const AbbrevOperand& operand = abbrev.operands[i];
            if (operand.kind == AbbrevOperandKind::Array) {
                if (arrayIndex != -1) {
                    raise(ErrorCode::AbbrevStructureInvalid,
                          "an abbreviation contains more than one Array");
                }
                arrayIndex = static_cast<int>(i);
                if (i + 1 >= abbrev.operands.size()) {
                    raise(ErrorCode::AbbrevStructureInvalid,
                          "Array must be followed by its element encoding");
                }
                const AbbrevOperandKind elementKind =
                    abbrev.operands[i + 1].kind;
                if (elementKind != AbbrevOperandKind::Fixed &&
                    elementKind != AbbrevOperandKind::Vbr &&
                    elementKind != AbbrevOperandKind::Char6) {
                    raise(ErrorCode::AbbrevStructureInvalid,
                          "Array element encoding must be Fixed, VBR or Char6");
                }
            } else if (operand.kind == AbbrevOperandKind::Blob) {
                if (blobIndex != -1) {
                    raise(ErrorCode::AbbrevStructureInvalid,
                          "an abbreviation contains more than one Blob");
                }
                blobIndex = static_cast<int>(i);
            }
        }

        if (arrayIndex != -1 &&
            static_cast<std::size_t>(arrayIndex + 1) !=
                abbrev.operands.size() - 1U) {
            raise(ErrorCode::AbbrevStructureInvalid,
                  "Array element type must be the final abbreviation operand");
        }
        if (blobIndex != -1 &&
            static_cast<std::size_t>(blobIndex) != abbrev.operands.size() - 1U) {
            raise(ErrorCode::AbbrevStructureInvalid,
                  "Blob must be the final abbreviation operand");
        }
    }

    void parseDefineAbbrev(Frame& frame) {
        Abbrev abbrev = parseAbbrevDefinition();

        if (frame.blockInfo) {
            if (!frame.blockInfoTargetSet) {
                raise(ErrorCode::BlockInfoSequence,
                      "DEFINE_ABBREV in BLOCKINFO requires a preceding SETBID");
            }
            std::vector<Abbrev>& table = block_info_[frame.blockInfoTarget];
            if (table.size() >= config_.maxAbbrevsPerBlock) {
                raise(ErrorCode::AbbrevTableLimit,
                      "BLOCKINFO abbreviation table exceeds policy limit");
            }
            table.push_back(std::move(abbrev));
            ++result_.stats.blockInfoAbbrevsDefined;
        } else {
            if (frame.abbrevs.size() >= config_.maxAbbrevsPerBlock) {
                raise(ErrorCode::AbbrevTableLimit,
                      "block abbreviation table exceeds policy limit");
            }
            frame.abbrevs.push_back(std::move(abbrev));
            ++result_.stats.localAbbrevsDefined;
        }
    }

    void parseUnabbreviatedRecord(Frame& frame) {
        std::uint64_t recordCode = 0;
        std::uint64_t operandCount = 0;
        requireCursor(cursor_.readVbr(6U, recordCode));
        requireCursor(cursor_.readVbr(6U, operandCount));

        if (operandCount > config_.maxUnabbrevOperands) {
            raise(ErrorCode::OperandCountLimit,
                  "unabbreviated record operand count exceeds policy limit");
        }

        std::vector<std::uint64_t> operands;
        operands.reserve(static_cast<std::size_t>(operandCount));
        for (std::uint64_t i = 0; i < operandCount; ++i) {
            std::uint64_t operand = 0;
            requireCursor(cursor_.readVbr(6U, operand));
            operands.push_back(operand);
        }

        ++result_.stats.recordsDecoded;
        ++result_.stats.unabbreviatedRecords;
        result_.stats.scalarFieldsDecoded += operandCount;

        if (frame.blockInfo && recordCode == 1U) {
            if (operands.size() != 1U) {
                raise(ErrorCode::BlockInfoSequence,
                      "BLOCKINFO SETBID requires exactly one block id");
            }
            frame.blockInfoTarget = operands.front();
            frame.blockInfoTargetSet = true;
            ++result_.stats.blockInfoSetBidRecords;
        }
    }

    void decodeScalarOperand(const AbbrevOperand& operand) {
        std::uint64_t value = 0;
        switch (operand.kind) {
        case AbbrevOperandKind::Fixed:
            requireCursor(cursor_.readFixed(operand.width, value));
            ++result_.stats.scalarFieldsDecoded;
            break;
        case AbbrevOperandKind::Vbr:
            requireCursor(cursor_.readVbr(operand.width, value));
            ++result_.stats.scalarFieldsDecoded;
            break;
        case AbbrevOperandKind::Char6: {
            char decoded = 0;
            std::uint8_t raw = 0;
            requireCursor(cursor_.readChar6(decoded, raw));
            ++result_.stats.scalarFieldsDecoded;
            break;
        }
        default:
            raise(ErrorCode::AbbrevStructureInvalid,
                  "scalar decoder received a composite abbreviation operand");
        }
    }

    void parseAbbreviatedRecord(Frame& frame, std::uint64_t code) {
        const std::uint64_t index = code - 4U;
        if (index >= frame.abbrevs.size()) {
            raise(ErrorCode::UndefinedAbbrev,
                  "record references an undefined abbreviation index");
        }

        const Abbrev& abbrev = frame.abbrevs[static_cast<std::size_t>(index)];
        ++result_.stats.recordsDecoded;
        ++result_.stats.abbreviatedRecords;

        for (std::size_t i = 0; i < abbrev.operands.size(); ++i) {
            const AbbrevOperand& operand = abbrev.operands[i];
            switch (operand.kind) {
            case AbbrevOperandKind::Literal:
                break;
            case AbbrevOperandKind::Fixed:
            case AbbrevOperandKind::Vbr:
            case AbbrevOperandKind::Char6:
                decodeScalarOperand(operand);
                break;
            case AbbrevOperandKind::Blob: {
                std::uint64_t length = 0;
                requireCursor(cursor_.readVbr(6U, length));
                if (length > config_.maxBlobBytes) {
                    raise(ErrorCode::BlobLengthTooLarge,
                          "Blob length exceeds policy limit");
                }

                const std::uint64_t beforeAlignment = cursor_.positionBits();
                requireCursor(cursor_.alignTo32());
                if (config_.requireZeroPadding &&
                    !cursor_.checkZeroPadding(beforeAlignment,
                                              cursor_.positionBits())) {
                    raise(ErrorCode::PaddingNotEmpty,
                          "non-zero padding before Blob bytes");
                }

                requireCursor(cursor_.skipBytes(length));
                result_.stats.blobBytesDecoded += length;

                const std::uint64_t afterBytes = cursor_.positionBits();
                requireCursor(cursor_.alignTo32());
                if (config_.requireZeroPadding &&
                    !cursor_.checkZeroPadding(afterBytes,
                                              cursor_.positionBits())) {
                    raise(ErrorCode::PaddingNotEmpty,
                          "non-zero tail padding after Blob bytes");
                }
                break;
            }
            case AbbrevOperandKind::Array: {
                std::uint64_t length = 0;
                requireCursor(cursor_.readVbr(6U, length));
                if (length > config_.maxArrayLength) {
                    raise(ErrorCode::ArrayLengthTooLarge,
                          "Array length exceeds policy limit");
                }

                const AbbrevOperand& element = abbrev.operands[i + 1];
                const unsigned minimumElementBits =
                    element.kind == AbbrevOperandKind::Char6 ? 6U : element.width;
                if (length > kMaxUint64 / minimumElementBits) {
                    raise(ErrorCode::ArrayLengthTooLarge,
                          "Array length bit requirement overflows");
                }

                const std::uint64_t requiredBits = length * minimumElementBits;
                const std::uint64_t remainingBits =
                    cursor_.bitLimit() - cursor_.positionBits();
                if (requiredBits > remainingBits) {
                    raise(ErrorCode::TruncatedBitstream,
                          "Array elements exceed current block boundary");
                }

                for (std::uint64_t elementIndex = 0;
                     elementIndex < length; ++elementIndex) {
                    decodeScalarOperand(element);
                }
                result_.stats.arrayElementsDecoded += length;
                ++i;
                break;
            }
            }
        }
    }

    BitCursor cursor_;
    const Config& config_;
    ParseResult& result_;
    std::unordered_map<std::uint64_t, std::vector<Abbrev>> block_info_;
    std::uint32_t depth_ = 0;
};

ParseResult failureResult(ParseResult result, ErrorCode code,
                          const std::string& message,
                          std::uint64_t bitOffset = 0,
                          std::uint32_t depth = 0) {
    result.ok = false;
    result.error = code;
    result.errorMessage = message;
    result.diagnostic = {code, message, bitOffset, bitOffset / 8ULL, depth};
    return result;
}

} // namespace

ParseResult validateBitcode(const std::uint8_t* data, std::size_t size,
                            const Config& config) {
    ParseResult result;
    result.stats.inputBytes = size;

    if (!validConfig(config)) {
        return failureResult(std::move(result), ErrorCode::ConfigInvalid,
                             "invalid bitcode guard configuration");
    }
    if (data == nullptr || size == 0) {
        return failureResult(std::move(result), ErrorCode::EmptyInput,
                             "bitcode input is empty");
    }
    if (size > config.maxInputBytes) {
        return failureResult(std::move(result), ErrorCode::InputTooLarge,
                             "input exceeds maximum accepted size");
    }

    const std::uint32_t firstMagic =
        size >= 4U ? readLittleEndian32(data) : 0U;
    const std::uint8_t* stream = data;
    std::size_t streamSize = size;

    if (config.parseWrapper && size >= 4U &&
        firstMagic == kWrapperMagic) {
        result.source.container = SourceInfo::Container::BitcodeWrapper;
        if (size < 20U) {
            return failureResult(std::move(result),
                                 ErrorCode::InvalidWrapperHeader,
                                 "bitcode wrapper header is shorter than 20 bytes");
        }

        const std::uint32_t version = readLittleEndian32(data + 4);
        const std::uint32_t offset = readLittleEndian32(data + 8);
        const std::uint32_t embeddedSize = readLittleEndian32(data + 12);
        const std::uint32_t cpuType = readLittleEndian32(data + 16);

        result.source.wrapperVersion = version;
        result.source.wrapperCpuType = cpuType;

        if (version != 0) {
            return failureResult(std::move(result),
                                 ErrorCode::UnsupportedWrapperVersion,
                                 "unsupported bitcode wrapper version");
        }
        if (offset < 20U || (offset & 3U) != 0U ||
            static_cast<std::uint64_t>(offset) + embeddedSize > size) {
            return failureResult(std::move(result), ErrorCode::WrapperRange,
                                 "wrapper offset and size are outside input");
        }

        stream = data + offset;
        streamSize = embeddedSize;
        result.source.inputOffset = offset;
        result.source.bitstreamBytes = streamSize;
    } else {
        result.source.container = SourceInfo::Container::RawBitstream;
        result.source.inputOffset = 0;
        result.source.bitstreamBytes = size;
        if (config.requireLlvmMagic &&
            (size < 4U || std::memcmp(data, kRawMagic, sizeof(kRawMagic)) != 0)) {
            return failureResult(std::move(result),
                                 ErrorCode::InvalidBitcodeMagic,
                                 "raw LLVM bitstream magic BC C0 DE was not found");
        }
    }

    if (streamSize > config.maxInputBytes) {
        return failureResult(std::move(result), ErrorCode::InputTooLarge,
                             "embedded bitstream exceeds maximum accepted size");
    }
    const bool hasRawMagic =
        streamSize >= 4U &&
        std::memcmp(stream, kRawMagic, sizeof(kRawMagic)) == 0;
    const bool isWrapperContainer =
        result.source.container == SourceInfo::Container::BitcodeWrapper;
    if (isWrapperContainer && !hasRawMagic) {
        return failureResult(std::move(result),
                             ErrorCode::InvalidBitcodeMagic,
                             "embedded bitstream lacks BC C0 DE magic");
    }
    if (!isWrapperContainer && config.requireLlvmMagic && !hasRawMagic) {
        return failureResult(std::move(result),
                             ErrorCode::InvalidBitcodeMagic,
                             "raw LLVM bitstream magic BC C0 DE was not found");
    }

    result.stats.bitstreamBytes = streamSize;

    try {
        Parser parser(stream, streamSize, config, result);
        parser.run(hasRawMagic ? 32ULL : 0ULL);
        result.ok = true;
        result.error = ErrorCode::Ok;
        result.errorMessage.clear();
        result.diagnostic = Diagnostic{};
    } catch (const ParseFailure& failure) {
        result = failureResult(std::move(result), failure.code, failure.message,
                               failure.bitOffset, failure.depth);
    } catch (const std::exception& exception) {
        result = failureResult(std::move(result), ErrorCode::InternalError,
                               std::string("internal parser failure: ") +
                                   exception.what());
    }

    return result;
}

ParseResult validateBitcode(const std::vector<std::uint8_t>& bytes,
                            const Config& config) {
    return validateBitcode(bytes.data(), bytes.size(), config);
}

ParseResult validateBitcode(const std::string& bytes, const Config& config) {
    return validateBitcode(
        reinterpret_cast<const std::uint8_t*>(bytes.data()), bytes.size(),
        config);
}

} // namespace bitcode_guard
