#include "jp2guard/jp2guard.hpp"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <string>
#include <unordered_map>
#include <utility>
#include <vector>

namespace jp2guard {
namespace {

constexpr std::uint16_t kSoc = 0xFF4F;
constexpr std::uint16_t kSiz = 0xFF51;
constexpr std::uint16_t kCod = 0xFF52;
constexpr std::uint16_t kCoc = 0xFF53;
constexpr std::uint16_t kTlm = 0xFF55;
constexpr std::uint16_t kQcd = 0xFF5C;
constexpr std::uint16_t kQcc = 0xFF5D;
constexpr std::uint16_t kSot = 0xFF90;
constexpr std::uint16_t kSod = 0xFF93;
constexpr std::uint16_t kEoc = 0xFFD9;

constexpr std::uint32_t makeType(const char (&text)[5]) noexcept {
    return (static_cast<std::uint32_t>(static_cast<unsigned char>(text[0])) << 24U) |
           (static_cast<std::uint32_t>(static_cast<unsigned char>(text[1])) << 16U) |
           (static_cast<std::uint32_t>(static_cast<unsigned char>(text[2])) << 8U) |
           static_cast<std::uint32_t>(static_cast<unsigned char>(text[3]));
}

constexpr std::uint32_t kSignatureType = makeType("jP  ");
constexpr std::uint32_t kFileTypeType = makeType("ftyp");
constexpr std::uint32_t kCodestreamType = makeType("jp2c");
constexpr std::uint32_t kJp2Brand = makeType("jp2 ");
constexpr std::uint32_t kJp2HeaderType = makeType("jp2h");
constexpr std::uint32_t kIprpType = makeType("iprp");
constexpr std::uint32_t kIpcoType = makeType("ipco");
constexpr std::uint32_t kUinfType = makeType("uinf");
constexpr std::uint32_t kResolutionType = makeType("res ");
constexpr std::uint32_t kAssociationType = makeType("asoc");
constexpr std::uint32_t kCompositionType = makeType("cgrp");
constexpr std::uint32_t kCompositionHeaderType = makeType("jpch");
constexpr std::uint32_t kLayoutHeaderType = makeType("jplh");

bool isSuperBox(std::uint32_t type) noexcept {
    switch (type) {
        case kJp2HeaderType:
        case kIprpType:
        case kIpcoType:
        case kUinfType:
        case kResolutionType:
        case kAssociationType:
        case kCompositionType:
        case kCompositionHeaderType:
        case kLayoutHeaderType:
            return true;
        default:
            return false;
    }
}

bool checkedAdd(std::uint64_t left, std::uint64_t right, std::uint64_t* result) noexcept {
    if (right > std::numeric_limits<std::uint64_t>::max() - left) {
        return false;
    }
    *result = left + right;
    return true;
}

bool checkedMul(std::uint64_t left, std::uint64_t right, std::uint64_t* result) noexcept {
    if (left == 0 || right == 0) {
        *result = 0;
        return true;
    }
    if (left > std::numeric_limits<std::uint64_t>::max() / right) {
        return false;
    }
    *result = left * right;
    return true;
}

std::uint64_t ceilDiv(std::uint64_t value, std::uint64_t divisor) noexcept {
    return value / divisor + (value % divisor == 0 ? 0U : 1U);
}

struct BoxHeader {
    std::size_t offset = 0;
    std::size_t headerSize = 0;
    std::size_t contentBegin = 0;
    std::size_t end = 0;
    std::uint32_t type = 0;
    std::uint64_t declaredLength = 0;
};

struct Segment {
    std::uint16_t marker = 0;
    std::size_t offset = 0;
    std::size_t payloadBegin = 0;
    std::size_t end = 0;
    std::uint16_t length = 0;
};

struct TileTrack {
    std::uint16_t nextPart = 0;
    std::uint32_t count = 0;
    std::uint8_t totalParts = 0;
    bool totalKnown = false;
};

struct CodestreamState {
    bool sizSeen = false;
    bool codSeen = false;
    bool qcdSeen = false;
    std::uint16_t componentCount = 0;
    std::uint8_t decompositionLevels = 0;
    std::uint64_t tileCount = 0;
    std::uint64_t referenceGridSamples = 0;
    std::uint64_t totalComponentSamples = 0;
    std::size_t tilePartCount = 0;
    std::uint64_t tlmEntryCount = 0;
    std::vector<std::uint8_t> componentDecomposition;
    std::unordered_map<std::uint16_t, TileTrack> tileTracks;
};

class Validator {
public:
    Validator(const std::uint8_t* data, std::size_t size, const ValidationOptions& options)
        : data_(data), size_(size), limits_(options.limits) {}

    ValidationResult run() {
        if (data_ == nullptr && size_ != 0) {
            fail(ErrorCode::NullInput, 0, "input pointer is null");
            return result_;
        }
        if (size_ < 2) {
            fail(ErrorCode::InputTooShort, 0, "input is shorter than a JPEG 2000 signature");
            return result_;
        }

        if (data_[0] == 0xFF && data_[1] == 0x4F) {
            result_.format = InputFormat::RawJ2k;
            validateCodestream(0, size_);
        } else if (looksLikeJp2Signature()) {
            result_.format = InputFormat::Jp2;
            validateJp2();
        } else {
            fail(ErrorCode::UnrecognizedFormat, 0,
                 "input is neither a JP2 signature file nor a bare J2K SOC codestream");
        }
        return result_;
    }

private:
    bool fail(ErrorCode code, std::size_t offset, std::string message) {
        if (result_.code == ErrorCode::Ok) {
            result_.code = code;
            result_.offset = offset;
            result_.message = std::move(message);
        }
        return false;
    }

    bool looksLikeJp2Signature() const noexcept {
        if (size_ < 8) {
            return false;
        }
        const std::uint32_t firstType = readU32Unchecked(4);
        return firstType == kSignatureType || firstType == kFileTypeType ||
               firstType == kJp2HeaderType || firstType == kCodestreamType;
    }

    std::uint32_t readU32Unchecked(std::size_t offset) const noexcept {
        return (static_cast<std::uint32_t>(data_[offset]) << 24U) |
               (static_cast<std::uint32_t>(data_[offset + 1]) << 16U) |
               (static_cast<std::uint32_t>(data_[offset + 2]) << 8U) |
               static_cast<std::uint32_t>(data_[offset + 3]);
    }

    bool readU8(std::size_t offset, std::size_t limit, std::uint8_t* value) {
        if (limit > size_ || offset >= limit) {
            return fail(ErrorCode::MarkerOutOfBounds, offset, "byte read crosses its containing range");
        }
        *value = data_[offset];
        return true;
    }

    bool readU16(std::size_t offset, std::size_t limit, std::uint16_t* value) {
        if (limit > size_ || offset > limit || limit - offset < 2) {
            return fail(ErrorCode::MarkerOutOfBounds, offset, "16-bit read crosses its containing range");
        }
        *value = static_cast<std::uint16_t>(
            (static_cast<std::uint16_t>(data_[offset]) << 8U) |
            static_cast<std::uint16_t>(data_[offset + 1]));
        return true;
    }

    bool readU32(std::size_t offset, std::size_t limit, std::uint32_t* value) {
        if (limit > size_ || offset > limit || limit - offset < 4) {
            return fail(ErrorCode::MarkerOutOfBounds, offset, "32-bit read crosses its containing range");
        }
        *value = readU32Unchecked(offset);
        return true;
    }

    bool readU64(std::size_t offset, std::size_t limit, std::uint64_t* value) {
        if (limit > size_ || offset > limit || limit - offset < 8) {
            return fail(ErrorCode::MarkerOutOfBounds, offset, "64-bit read crosses its containing range");
        }
        std::uint64_t parsed = 0;
        for (std::size_t i = 0; i < 8; ++i) {
            parsed = (parsed << 8U) | data_[offset + i];
        }
        *value = parsed;
        return true;
    }

    bool noteBox(std::size_t offset) {
        ++result_.boxCount;
        if (result_.boxCount > limits_.maxBoxes) {
            return fail(ErrorCode::BoxCountExceeded, offset, "box count exceeds configured ceiling");
        }
        return true;
    }

    bool readBoxHeader(std::size_t offset, std::size_t parentEnd, BoxHeader* box) {
        if (parentEnd > size_ || offset > parentEnd) {
            return fail(ErrorCode::BoxOutOfBounds, offset, "box start lies outside its parent range");
        }
        if (parentEnd - offset < 8) {
            return fail(ErrorCode::InvalidBoxHeader, offset, "truncated box header");
        }

        std::uint32_t lbox = 0;
        if (!readU32(offset, parentEnd, &lbox)) {
            return false;
        }
        std::uint32_t type = 0;
        if (!readU32(offset + 4, parentEnd, &type)) {
            return false;
        }

        std::size_t headerSize = 8;
        std::uint64_t declaredLength = 0;
        if (lbox == 0) {
            return fail(ErrorCode::ZeroBoxLength, offset,
                        "zero LBox is forbidden; a JP2 box must have a positive declared length");
        }
        if (lbox == 1) {
            if (parentEnd - offset < 16) {
                return fail(ErrorCode::ExtendedLengthOverflow, offset, "truncated XLBox header");
            }
            if (!readU64(offset + 8, parentEnd, &declaredLength)) {
                return false;
            }
            if (declaredLength < 16) {
                return fail(ErrorCode::ExtendedLengthOverflow, offset,
                            "XLBox length is smaller than the 16-byte extended header");
            }
            headerSize = 16;
        } else {
            if (lbox < 8) {
                return fail(ErrorCode::InvalidBoxHeader, offset,
                            "LBox is smaller than the 8-byte box header");
            }
            declaredLength = lbox;
        }

        const std::uint64_t remaining = static_cast<std::uint64_t>(parentEnd - offset);
        if (declaredLength > remaining) {
            const ErrorCode code = headerSize == 16 ? ErrorCode::ExtendedLengthOverflow
                                                   : ErrorCode::BoxOutOfBounds;
            return fail(code, offset,
                        "box length exceeds its containing range (64-bit wrap or truncated box)");
        }
        if (declaredLength < headerSize) {
            return fail(ErrorCode::ExtendedLengthOverflow, offset,
                        "box length does not contain its own header");
        }

        box->offset = offset;
        box->headerSize = headerSize;
        box->contentBegin = offset + headerSize;
        box->end = offset + static_cast<std::size_t>(declaredLength);
        box->type = type;
        box->declaredLength = declaredLength;
        if (box->end > parentEnd) {
            return fail(ErrorCode::BoxOutOfBounds, offset, "box end wraps outside its parent range");
        }
        return true;
    }

    bool validateSignatureErrors(const BoxHeader& box) {
        if (box.type != kSignatureType) {
            return fail(ErrorCode::InvalidSignature, box.offset,
                        "first JP2 box is not the jP signature box");
        }
        if (box.headerSize != 8 || box.declaredLength != 12) {
            return fail(ErrorCode::InvalidSignature, box.offset,
                        "signature box length must be exactly 12 bytes");
        }
        std::uint32_t value = 0;
        if (!readU32(box.contentBegin, box.end, &value)) {
            return false;
        }
        if (value != 0x0D0A870A) {
            return fail(ErrorCode::InvalidSignature, box.contentBegin,
                        "signature box content is not 0x0D0A870A");
        }
        return true;
    }

    bool validateFileType(const BoxHeader& box) {
        if (box.type != kFileTypeType) {
            return fail(ErrorCode::MissingFileType, box.offset,
                        "ftyp box must immediately follow the JP2 signature box");
        }
        if (box.declaredLength < 16 || (box.declaredLength % 4U) != 0) {
            return fail(ErrorCode::InvalidFileType, box.offset,
                        "ftyp length must be at least 16 and a multiple of four");
        }
        if (box.end - box.contentBegin < 8) {
            return fail(ErrorCode::InvalidFileType, box.offset, "ftyp box lacks a major brand");
        }

        std::uint32_t majorBrand = 0;
        std::uint32_t minorVersion = 0;
        if (!readU32(box.contentBegin, box.end, &majorBrand) ||
            !readU32(box.contentBegin + 4, box.end, &minorVersion)) {
            return false;
        }
        (void)minorVersion;

        std::uint32_t brand = majorBrand;
        if (brand != kJp2Brand) {
            bool found = false;
            for (std::size_t pos = box.contentBegin + 8; pos < box.end; pos += 4) {
                std::uint32_t compatible = 0;
                if (!readU32(pos, box.end, &compatible)) {
                    return false;
                }
                if (compatible == kJp2Brand) {
                    found = true;
                    break;
                }
            }
            if (!found) {
                return fail(ErrorCode::UnsupportedBrand, box.contentBegin,
                            "ftyp does not declare the JP2 brand");
            }
        }
        return true;
    }

    bool validateJp2() {
        BoxHeader signature;
        if (!readBoxHeader(0, size_, &signature) || !validateSignatureErrors(signature) ||
            !noteBox(signature.offset)) {
            return false;
        }

        if (size_ - signature.end < 8) {
            return fail(ErrorCode::MissingFileType, signature.end,
                        "JP2 file has no ftyp box after the signature box");
        }
        BoxHeader fileType;
        if (!readBoxHeader(signature.end, size_, &fileType) || !validateFileType(fileType) ||
            !noteBox(fileType.offset)) {
            return false;
        }

        if (!parseBoxRange(fileType.end, size_, 0, true)) {
            return false;
        }
        if (jp2cCount_ == 0) {
            return fail(ErrorCode::MissingMarker, fileType.end,
                        "JP2 file contains no top-level jp2c codestream box");
        }
        return true;
    }

    bool parseBoxRange(std::size_t begin, std::size_t end, std::size_t depth, bool topLevel) {
        if (depth > limits_.maxBoxNestingDepth) {
            return fail(ErrorCode::NestingDepthExceeded, begin,
                        "superbox nesting depth exceeds configured ceiling");
        }

        std::size_t cursor = begin;
        std::size_t previousEnd = begin;
        while (cursor < end) {
            if (cursor < previousEnd) {
                return fail(ErrorCode::OverlappingBoxes, cursor,
                            "adjacent box intervals overlap");
            }

            BoxHeader box;
            if (!readBoxHeader(cursor, end, &box) || !noteBox(box.offset)) {
                return false;
            }
            if (box.offset < previousEnd) {
                return fail(ErrorCode::OverlappingBoxes, box.offset,
                            "box starts before the previous sibling ended");
            }

            if (!topLevel &&
                (box.type == kSignatureType || box.type == kFileTypeType ||
                 box.type == kCodestreamType)) {
                return fail(ErrorCode::InvalidBoxHeader, box.offset,
                            "signature, ftyp, and jp2c are only legal as top-level JP2 boxes");
            }

            if (topLevel) {
                if (box.type == kSignatureType) {
                    return fail(ErrorCode::InvalidSignature, box.offset,
                                "duplicate JP2 signature box");
                }
                if (box.type == kFileTypeType) {
                    return fail(ErrorCode::InvalidFileType, box.offset,
                                "duplicate ftyp box");
                }
                if (box.type == kCodestreamType) {
                    if (jp2cCount_ != 0) {
                        return fail(ErrorCode::InvalidBoxHeader, box.offset,
                                    "duplicate jp2c codestream box");
                    }
                    ++jp2cCount_;
                    if (!validateCodestream(box.contentBegin, box.end)) {
                        return false;
                    }
                }
            }

            if (isSuperBox(box.type)) {
                if (depth + 1 > limits_.maxBoxNestingDepth) {
                    return fail(ErrorCode::NestingDepthExceeded, box.offset,
                                "superbox nesting depth exceeds configured ceiling");
                }
                if (!parseBoxRange(box.contentBegin, box.end, depth + 1, false)) {
                    return false;
                }
            }

            previousEnd = box.end;
            cursor = box.end;
        }
        if (cursor != end) {
            return fail(ErrorCode::InvalidBoxHeader, cursor, "box tree leaves trailing bytes");
        }
        return true;
    }

    bool readSegment(std::size_t offset, std::size_t limit, Segment* segment) {
        if (limit > size_ || offset >= limit) {
            return fail(ErrorCode::MarkerOutOfBounds, offset, "marker starts outside its range");
        }
        if (limit - offset < 2) {
            return fail(ErrorCode::MarkerOutOfBounds, offset, "truncated marker code");
        }
        std::uint16_t marker = 0;
        if (!readU16(offset, limit, &marker)) {
            return false;
        }
        if ((marker & 0xFF00U) != 0xFF00U) {
            return fail(ErrorCode::InvalidCodestream, offset,
                        "marker code does not start with 0xFF");
        }
        if (limit - offset < 4) {
            return fail(ErrorCode::MarkerOutOfBounds, offset,
                        "marker segment has no complete length field");
        }
        std::uint16_t length = 0;
        if (!readU16(offset + 2, limit, &length)) {
            return false;
        }
        if (length < 2) {
            return fail(ErrorCode::InvalidSegmentLength, offset + 2,
                        "marker segment length is smaller than its two length bytes");
        }
        const std::uint64_t total = 2U + static_cast<std::uint64_t>(length);
        if (total > static_cast<std::uint64_t>(limit - offset)) {
            return fail(ErrorCode::MarkerOutOfBounds, offset,
                        "marker segment extends beyond its containing codestream range");
        }
        segment->marker = marker;
        segment->offset = offset;
        segment->payloadBegin = offset + 4;
        segment->end = offset + static_cast<std::size_t>(total);
        segment->length = length;
        return true;
    }

    bool validateSiz(std::size_t offset, std::size_t limit, CodestreamState* state,
                     std::size_t* nextOffset) {
        Segment segment;
        if (!readSegment(offset, limit, &segment)) {
            return false;
        }
        if (segment.marker != kSiz) {
            return fail(ErrorCode::InvalidSIZ, offset, "SIZ marker was expected");
        }

        const std::size_t payloadLength = segment.end - segment.payloadBegin;
        if (payloadLength < 36) {
            return fail(ErrorCode::InvalidSIZ, offset, "SIZ segment is too short");
        }

        const std::size_t payload = segment.payloadBegin;
        std::uint32_t xsiz = 0;
        std::uint32_t ysiz = 0;
        std::uint32_t xosiz = 0;
        std::uint32_t yosiz = 0;
        std::uint32_t xtsiz = 0;
        std::uint32_t ytsiz = 0;
        std::uint32_t xtosiz = 0;
        std::uint32_t ytosiz = 0;
        std::uint16_t csiz = 0;
        if (!readU32(payload + 2, segment.end, &xsiz) ||
            !readU32(payload + 6, segment.end, &ysiz) ||
            !readU32(payload + 10, segment.end, &xosiz) ||
            !readU32(payload + 14, segment.end, &yosiz) ||
            !readU32(payload + 18, segment.end, &xtsiz) ||
            !readU32(payload + 22, segment.end, &ytsiz) ||
            !readU32(payload + 26, segment.end, &xtosiz) ||
            !readU32(payload + 30, segment.end, &ytosiz) ||
            !readU16(payload + 34, segment.end, &csiz)) {
            return false;
        }

        const std::uint64_t maxComponents =
            std::min<std::uint64_t>(16384U, limits_.maxComponents);
        if (csiz == 0 || static_cast<std::uint64_t>(csiz) > maxComponents) {
            return fail(ErrorCode::InvalidSIZ, payload + 34,
                        "component count is zero or exceeds the configured ceiling");
        }
        const std::uint64_t expectedLength = 38U + 3U * static_cast<std::uint64_t>(csiz);
        if (segment.length != expectedLength) {
            return fail(ErrorCode::InvalidSIZ, offset,
                        "SIZ length does not match its component count");
        }

        if (xsiz <= xosiz || ysiz <= yosiz) {
            return fail(ErrorCode::InvalidSIZ, payload + 2,
                        "reference grid is empty or has an invalid origin");
        }
        if (xtsiz == 0 || ytsiz == 0) {
            return fail(ErrorCode::InvalidSIZ, payload + 18, "tile dimensions must be non-zero");
        }
        if (xtosiz > xosiz || ytosiz > yosiz || xtosiz >= xsiz || ytosiz >= ysiz) {
            return fail(ErrorCode::InvalidSIZ, payload + 26,
                        "tile-grid origin is outside the image/reference grid");
        }

        const std::uint64_t gridWidth = static_cast<std::uint64_t>(xsiz) - xosiz;
        const std::uint64_t gridHeight = static_cast<std::uint64_t>(ysiz) - yosiz;
        std::uint64_t referenceGridSamples = 0;
        if (!checkedMul(gridWidth, gridHeight, &referenceGridSamples) ||
            referenceGridSamples > limits_.maxReferenceGridSamples) {
            return fail(ErrorCode::GridOverflow, payload + 2,
                        "reference-grid sample multiplication overflow or exceeds the resource ceiling");
        }

        std::uint64_t tileSamples = 0;
        if (!checkedMul(xtsiz, ytsiz, &tileSamples) ||
            tileSamples > limits_.maxTileSamples) {
            return fail(ErrorCode::GridOverflow, payload + 18,
                        "tile sample multiplication overflow or exceeds the resource ceiling");
        }
        if (xtosiz + static_cast<std::uint64_t>(xtsiz) <= xosiz ||
            ytosiz + static_cast<std::uint64_t>(ytsiz) <= yosiz) {
            return fail(ErrorCode::InvalidSIZ, payload + 26,
                        "tile grid does not reach the image origin");
        }

        const std::uint64_t tilesAcross =
            ceilDiv(static_cast<std::uint64_t>(xsiz) - xtosiz, xtsiz);
        const std::uint64_t tilesDown =
            ceilDiv(static_cast<std::uint64_t>(ysiz) - ytosiz, ytsiz);
        std::uint64_t tileCount = 0;
        if (!checkedMul(tilesAcross, tilesDown, &tileCount) ||
            tileCount > limits_.maxTiles || tileCount > 65536U) {
            return fail(ErrorCode::ResourceLimitExceeded, payload + 18,
                        "tile grid multiplication overflows or exceeds the configured ceiling");
        }

        std::uint64_t totalComponentSamples = 0;
        for (std::uint16_t index = 0; index < csiz; ++index) {
            const std::size_t component = payload + 36 + 3U * index;
            std::uint8_t ssiz = 0;
            std::uint8_t xrsiz = 0;
            std::uint8_t yrsiz = 0;
            if (!readU8(component, segment.end, &ssiz) ||
                !readU8(component + 1, segment.end, &xrsiz) ||
                !readU8(component + 2, segment.end, &yrsiz)) {
                return false;
            }

            const std::uint32_t bitDepth = static_cast<std::uint32_t>(ssiz & 0x7FU) + 1U;
            const std::uint32_t maxDepth =
                std::min<std::uint32_t>(38U, static_cast<std::uint32_t>(limits_.maxBitDepth));
            if (bitDepth > maxDepth) {
                return fail(ErrorCode::InvalidComponentDepth, component,
                            "component bit depth is outside the allowed JPEG 2000 range");
            }
            if (xrsiz == 0 || yrsiz == 0) {
                return fail(ErrorCode::InvalidSIZ, component + 1,
                            "component subsampling factors must be non-zero");
            }

            const std::uint64_t componentWidth =
                ceilDiv(xsiz, xrsiz) - ceilDiv(xosiz, xrsiz);
            const std::uint64_t componentHeight =
                ceilDiv(ysiz, yrsiz) - ceilDiv(yosiz, yrsiz);
            if (componentWidth == 0 || componentHeight == 0) {
                return fail(ErrorCode::InvalidSIZ, component,
                            "component has an empty sample grid");
            }
            std::uint64_t componentSamples = 0;
            if (!checkedMul(componentWidth, componentHeight, &componentSamples) ||
                componentSamples > limits_.maxComponentSamples) {
                return fail(ErrorCode::GridOverflow, component,
                            "component sample multiplication overflow or exceeds the resource ceiling");
            }
            if (!checkedAdd(totalComponentSamples, componentSamples, &totalComponentSamples) ||
                totalComponentSamples > limits_.maxTotalComponentSamples) {
                return fail(ErrorCode::ResourceLimitExceeded, component,
                            "aggregate component sample count exceeds the resource ceiling");
            }
        }

        state->sizSeen = true;
        state->componentCount = csiz;
        state->tileCount = tileCount;
        state->referenceGridSamples = referenceGridSamples;
        state->totalComponentSamples = totalComponentSamples;
        result_.componentCount = csiz;
        result_.referenceGridSamples = referenceGridSamples;
        result_.tileCount = tileCount;
        *nextOffset = segment.end;
        return true;
    }

    bool validateCodFields(std::uint8_t scod,
                           std::uint8_t decomposition,
                           std::uint8_t codeBlockWidth,
                           std::uint8_t codeBlockHeight,
                           std::uint8_t codeBlockStyle,
                           std::uint8_t transform,
                           std::size_t offset) {
        if ((scod & 0xF8U) != 0) {
            return fail(ErrorCode::InvalidCOD, offset, "Scod reserved bits are set");
        }
        if (decomposition > 32) {
            return fail(ErrorCode::InvalidCOD, offset,
                        "decomposition level count exceeds the JPEG 2000 limit");
        }
        if (codeBlockWidth > 8 || codeBlockHeight > 8 ||
            static_cast<unsigned>(codeBlockWidth) + codeBlockHeight > 8U) {
            return fail(ErrorCode::InvalidCOD, offset,
                        "code-block dimensions overflow the allowed 4096-sample area");
        }
        if ((codeBlockStyle & 0xE0U) != 0) {
            return fail(ErrorCode::InvalidCOD, offset, "code-block style reserved bits are set");
        }
        if (transform > 1) {
            return fail(ErrorCode::InvalidCOD, offset,
                        "wavelet transform selector is not reversible or irreversible");
        }
        return true;
    }

    bool parseCod(std::size_t offset, std::size_t limit, std::uint8_t* decompositionOut) {
        Segment segment;
        if (!readSegment(offset, limit, &segment)) {
            return false;
        }
        if (segment.marker != kCod) {
            return fail(ErrorCode::InvalidCOD, offset, "COD marker was expected");
        }
        const std::size_t payloadLength = segment.end - segment.payloadBegin;
        if (payloadLength < 10) {
            return fail(ErrorCode::InvalidCOD, offset, "COD segment is too short");
        }

        const std::size_t payload = segment.payloadBegin;
        std::uint8_t scod = 0;
        std::uint8_t progression = 0;
        std::uint16_t layers = 0;
        std::uint8_t multipleComponentTransform = 0;
        std::uint8_t decomposition = 0;
        std::uint8_t codeBlockWidth = 0;
        std::uint8_t codeBlockHeight = 0;
        std::uint8_t codeBlockStyle = 0;
        std::uint8_t transform = 0;
        if (!readU8(payload, segment.end, &scod) ||
            !readU8(payload + 1, segment.end, &progression) ||
            !readU16(payload + 2, segment.end, &layers) ||
            !readU8(payload + 4, segment.end, &multipleComponentTransform) ||
            !readU8(payload + 5, segment.end, &decomposition) ||
            !readU8(payload + 6, segment.end, &codeBlockWidth) ||
            !readU8(payload + 7, segment.end, &codeBlockHeight) ||
            !readU8(payload + 8, segment.end, &codeBlockStyle) ||
            !readU8(payload + 9, segment.end, &transform)) {
            return false;
        }

        const std::uint64_t expectedPayload =
            10U + ((scod & 0x01U) != 0 ? static_cast<std::uint64_t>(decomposition) + 1U : 0U);
        if (payloadLength != expectedPayload) {
            return fail(ErrorCode::InvalidCOD, offset,
                        "COD length does not match its decomposition/precinct fields");
        }
        if (progression > 4) {
            return fail(ErrorCode::InvalidCOD, payload + 1, "invalid progression order");
        }
        if (layers == 0) {
            return fail(ErrorCode::InvalidCOD, payload + 2, "layer count must be non-zero");
        }
        if (multipleComponentTransform > 1) {
            return fail(ErrorCode::InvalidCOD, payload + 4,
                        "multiple-component transform selector is invalid");
        }
        if (!validateCodFields(scod, decomposition, codeBlockWidth, codeBlockHeight,
                               codeBlockStyle, transform, payload)) {
            return false;
        }

        *decompositionOut = decomposition;
        return true;
    }

    bool parseCoc(std::size_t offset, std::size_t limit, std::uint16_t componentCount,
                  std::uint16_t* componentOut, std::uint8_t* decompositionOut) {
        Segment segment;
        if (!readSegment(offset, limit, &segment)) {
            return false;
        }
        if (segment.marker != kCoc) {
            return fail(ErrorCode::InvalidCOD, offset, "COC marker was expected");
        }
        const std::size_t payloadLength = segment.end - segment.payloadBegin;
        const std::size_t indexSize = componentCount < 257U ? 1U : 2U;
        if (payloadLength < indexSize + 6U) {
            return fail(ErrorCode::InvalidCOD, offset, "COC segment is too short");
        }

        const std::size_t payload = segment.payloadBegin;
        std::uint16_t component = 0;
        if (indexSize == 1) {
            std::uint8_t value = 0;
            if (!readU8(payload, segment.end, &value)) {
                return false;
            }
            component = value;
        } else {
            if (!readU16(payload, segment.end, &component)) {
                return false;
            }
        }
        if (component >= componentCount) {
            return fail(ErrorCode::InvalidCOD, payload,
                        "COC component index is outside the SIZ component table");
        }

        const std::size_t fields = payload + indexSize;
        std::uint8_t scod = 0;
        std::uint8_t decomposition = 0;
        std::uint8_t codeBlockWidth = 0;
        std::uint8_t codeBlockHeight = 0;
        std::uint8_t codeBlockStyle = 0;
        std::uint8_t transform = 0;
        if (!readU8(fields, segment.end, &scod) ||
            !readU8(fields + 1, segment.end, &decomposition) ||
            !readU8(fields + 2, segment.end, &codeBlockWidth) ||
            !readU8(fields + 3, segment.end, &codeBlockHeight) ||
            !readU8(fields + 4, segment.end, &codeBlockStyle) ||
            !readU8(fields + 5, segment.end, &transform)) {
            return false;
        }

        const std::uint64_t expectedPayload =
            static_cast<std::uint64_t>(indexSize) + 6U +
            ((scod & 0x01U) != 0 ? static_cast<std::uint64_t>(decomposition) + 1U : 0U);
        if (payloadLength != expectedPayload) {
            return fail(ErrorCode::InvalidCOD, offset,
                        "COC length does not match its component/precinct fields");
        }
        if (!validateCodFields(scod, decomposition, codeBlockWidth, codeBlockHeight,
                               codeBlockStyle, transform, fields)) {
            return false;
        }

        *componentOut = component;
        *decompositionOut = decomposition;
        return true;
    }

    bool validateQuantization(std::size_t payload,
                              std::size_t payloadLength,
                              std::uint8_t decomposition,
                              std::size_t offset) {
        if (payloadLength < 1) {
            return fail(ErrorCode::InvalidQCD, offset, "quantization segment is empty");
        }
        std::uint8_t sqcd = 0;
        if (!readU8(payload, payload + payloadLength, &sqcd)) {
            return false;
        }
        const std::uint8_t style = sqcd & 0x1FU;
        if (style > 2) {
            return fail(ErrorCode::InvalidQCD, offset, "quantization style is not 0, 1, or 2");
        }
        const std::uint64_t subbandCount = 3U * static_cast<std::uint64_t>(decomposition) + 1U;
        const std::uint64_t valueSize = style == 0 ? 1U : 2U;
        const std::uint64_t expectedLength = 1U + subbandCount * valueSize;
        if (payloadLength != expectedLength) {
            return fail(ErrorCode::InvalidQCD, offset,
                        "quantization length does not match the subband count");
        }
        return true;
    }

    bool parseQcd(std::size_t offset, std::size_t limit, std::uint8_t decomposition) {
        Segment segment;
        if (!readSegment(offset, limit, &segment)) {
            return false;
        }
        if (segment.marker != kQcd) {
            return fail(ErrorCode::InvalidQCD, offset, "QCD marker was expected");
        }
        return validateQuantization(segment.payloadBegin, segment.end - segment.payloadBegin,
                                    decomposition, offset);
    }

    bool parseQcc(std::size_t offset,
                  std::size_t limit,
                  const CodestreamState& state,
                  const std::unordered_map<std::uint16_t, std::uint8_t>* localComponents,
                  bool useMainComponentDecomposition,
                  std::uint8_t fallbackDecomposition) {
        Segment segment;
        if (!readSegment(offset, limit, &segment)) {
            return false;
        }
        if (segment.marker != kQcc) {
            return fail(ErrorCode::InvalidQCD, offset, "QCC marker was expected");
        }

        const std::size_t payloadLength = segment.end - segment.payloadBegin;
        const std::size_t indexSize = state.componentCount < 257U ? 1U : 2U;
        if (payloadLength < indexSize + 1U) {
            return fail(ErrorCode::InvalidQCD, offset, "QCC segment is too short");
        }
        const std::size_t payload = segment.payloadBegin;
        std::uint16_t component = 0;
        if (indexSize == 1) {
            std::uint8_t value = 0;
            if (!readU8(payload, segment.end, &value)) {
                return false;
            }
            component = value;
        } else {
            if (!readU16(payload, segment.end, &component)) {
                return false;
            }
        }
        if (component >= state.componentCount) {
            return fail(ErrorCode::InvalidQCD, payload,
                        "QCC component index is outside the SIZ component table");
        }

        std::uint8_t decomposition = fallbackDecomposition;
        if (localComponents != nullptr) {
            const auto found = localComponents->find(component);
            if (found != localComponents->end()) {
                decomposition = found->second;
            }
        } else if (useMainComponentDecomposition &&
                   component < state.componentDecomposition.size()) {
            decomposition = state.componentDecomposition[component];
        }
        return validateQuantization(payload + indexSize, payloadLength - indexSize,
                                    decomposition, offset);
    }

    bool parseTlm(std::size_t offset, std::size_t limit, CodestreamState* state) {
        Segment segment;
        if (!readSegment(offset, limit, &segment)) {
            return false;
        }
        if (segment.marker != kTlm) {
            return fail(ErrorCode::InvalidTLM, offset, "TLM marker was expected");
        }

        const std::size_t payloadLength = segment.end - segment.payloadBegin;
        if (payloadLength < 2) {
            return fail(ErrorCode::InvalidTLM, offset, "TLM segment lacks its control fields");
        }
        const std::size_t payload = segment.payloadBegin;
        std::uint8_t ztlm = 0;
        std::uint8_t stlm = 0;
        if (!readU8(payload, segment.end, &ztlm) ||
            !readU8(payload + 1, segment.end, &stlm)) {
            return false;
        }
        (void)ztlm;

        if ((stlm & 0xBEU) != 0) {
            return fail(ErrorCode::InvalidTLM, payload + 1,
                        "TLM Stlm reserved bits are set");
        }
        const std::size_t tileIndexSize = (stlm & 0x01U) != 0 ? 2U : 1U;
        const std::size_t partLengthSize = (stlm & 0x40U) != 0 ? 4U : 2U;
        const std::size_t entrySize = tileIndexSize + partLengthSize;
        const std::size_t remaining = payloadLength - 2U;
        if (remaining == 0 || remaining % entrySize != 0) {
            return fail(ErrorCode::InvalidTLM, payload + 2,
                        "TLM entry length does not match its declared field sizes");
        }

        const std::size_t entryCount = remaining / entrySize;
        if (!checkedAdd(state->tlmEntryCount, entryCount, &state->tlmEntryCount) ||
            state->tlmEntryCount > limits_.maxTileParts) {
            return fail(ErrorCode::ResourceLimitExceeded, payload,
                        "TLM entry count exceeds the configured ceiling");
        }

        std::size_t cursor = payload + 2;
        for (std::size_t i = 0; i < entryCount; ++i) {
            std::uint32_t tileIndex = 0;
            if (tileIndexSize == 1) {
                std::uint8_t value = 0;
                if (!readU8(cursor, segment.end, &value)) {
                    return false;
                }
                tileIndex = value;
            } else {
                std::uint16_t value = 0;
                if (!readU16(cursor, segment.end, &value)) {
                    return false;
                }
                tileIndex = value;
            }
            cursor += tileIndexSize;
            if (static_cast<std::uint64_t>(tileIndex) >= state->tileCount) {
                return fail(ErrorCode::TileIndexOutOfRange, cursor - tileIndexSize,
                            "TLM tile index is outside the SIZ tile grid");
            }

            std::uint32_t partLength = 0;
            if (partLengthSize == 2) {
                std::uint16_t value = 0;
                if (!readU16(cursor, segment.end, &value)) {
                    return false;
                }
                partLength = value;
            } else {
                if (!readU32(cursor, segment.end, &partLength)) {
                    return false;
                }
            }
            if (partLength < 14) {
                return fail(ErrorCode::InvalidTLM, cursor,
                            "TLM tile-part length is smaller than SOT plus SOD");
            }
            cursor += partLengthSize;
        }
        return true;
    }

    bool parseTilePart(std::size_t offset, std::size_t streamEnd, CodestreamState* state,
                       std::size_t* nextOffset) {
        Segment sot;
        if (!readSegment(offset, streamEnd, &sot)) {
            return false;
        }
        if (sot.marker != kSot) {
            return fail(ErrorCode::InvalidSOT, offset, "SOT marker was expected");
        }
        if (sot.length != 10) {
            return fail(ErrorCode::InvalidSOT, offset, "Lsot must be exactly 10");
        }

        const std::size_t payload = sot.payloadBegin;
        std::uint16_t tileIndex = 0;
        std::uint32_t partLength = 0;
        std::uint8_t tilePartIndex = 0;
        std::uint8_t totalParts = 0;
        if (!readU16(payload, sot.end, &tileIndex) ||
            !readU32(payload + 2, sot.end, &partLength) ||
            !readU8(payload + 6, sot.end, &tilePartIndex) ||
            !readU8(payload + 7, sot.end, &totalParts)) {
            return false;
        }
        if (static_cast<std::uint64_t>(tileIndex) >= state->tileCount) {
            return fail(ErrorCode::TileIndexOutOfRange, payload,
                        "SOT tile index is outside the SIZ tile grid");
        }
        if (totalParts != 0 && tilePartIndex >= totalParts) {
            return fail(ErrorCode::InvalidSOT, payload + 6,
                        "TPsot is not smaller than the declared TNsot");
        }

        std::size_t tileEnd = 0;
        if (partLength == 0) {
            if (streamEnd < 2) {
                return fail(ErrorCode::TilePartBeyondStream, offset,
                            "zero Psot cannot be resolved without a stream tail");
            }
            std::uint16_t tailMarker = 0;
            if (!readU16(streamEnd - 2, streamEnd, &tailMarker)) {
                return false;
            }
            if (tailMarker != kEoc) {
                return fail(ErrorCode::MissingEOC, offset,
                            "zero Psot requires the tile-part to end at a final EOC");
            }
            tileEnd = streamEnd - 2;
            if (tileEnd < sot.end) {
                return fail(ErrorCode::TilePartBeyondStream, offset,
                            "zero Psot tile-part has no room for a tile header");
            }
        } else {
            if (partLength < 14) {
                return fail(ErrorCode::InvalidSOT, payload + 2,
                            "Psot is smaller than the minimum SOT plus SOD length");
            }
            if (static_cast<std::uint64_t>(partLength) >
                static_cast<std::uint64_t>(streamEnd - offset)) {
                return fail(ErrorCode::TilePartBeyondStream, payload + 2,
                            "Psot extends beyond the codestream tail");
            }
            tileEnd = offset + static_cast<std::size_t>(partLength);
            if (tileEnd < sot.end) {
                return fail(ErrorCode::InvalidSOT, payload + 2,
                            "Psot ends before the SOT segment");
            }
        }

        std::size_t cursor = sot.end;
        bool sawSod = false;
        bool localCodSeen = false;
        bool localQcdSeen = false;
        std::uint8_t localDecomposition = state->decompositionLevels;
        std::unordered_map<std::uint16_t, std::uint8_t> localComponentDecomposition;

        while (cursor < tileEnd) {
            if (tileEnd - cursor < 2) {
                return fail(ErrorCode::MissingSOD, cursor,
                            "tile-part header ends before SOD");
            }
            std::uint16_t marker = 0;
            if (!readU16(cursor, tileEnd, &marker)) {
                return false;
            }
            if (marker == kSod) {
                if (tileEnd - cursor < 2) {
                    return fail(ErrorCode::MissingSOD, cursor, "truncated SOD marker");
                }
                sawSod = true;
                cursor += 2;
                break;
            }
            if (marker == kEoc || marker == kSoc || marker == kSot) {
                return fail(ErrorCode::MarkerOrder, cursor,
                            "unexpected delimiter in tile-part header");
            }

            Segment segment;
            if (!readSegment(cursor, tileEnd, &segment)) {
                return false;
            }
            switch (segment.marker) {
                case kCod:
                    if (localCodSeen) {
                        return fail(ErrorCode::DuplicateMarker, cursor,
                                    "duplicate COD marker in tile-part header");
                    }
                    if (!parseCod(cursor, tileEnd, &localDecomposition)) {
                        return false;
                    }
                    localCodSeen = true;
                    break;
                case kCoc: {
                    if (!state->codSeen) {
                        return fail(ErrorCode::MarkerOrder, cursor,
                                    "COC appears before the main-header COD");
                    }
                    std::uint16_t component = 0;
                    std::uint8_t decomposition = 0;
                    if (!parseCoc(cursor, tileEnd, state->componentCount,
                                  &component, &decomposition)) {
                        return false;
                    }
                    localComponentDecomposition[component] = decomposition;
                    break;
                }
                case kQcd:
                    if (localQcdSeen) {
                        return fail(ErrorCode::DuplicateMarker, cursor,
                                    "duplicate QCD marker in tile-part header");
                    }
                    if (!parseQcd(cursor, tileEnd, localDecomposition)) {
                        return false;
                    }
                    localQcdSeen = true;
                    break;
                case kQcc:
                    if (!parseQcc(cursor, tileEnd, *state,
                                  &localComponentDecomposition, false,
                                  localDecomposition)) {
                        return false;
                    }
                    break;
                case kTlm:
                    if (!parseTlm(cursor, tileEnd, state)) {
                        return false;
                    }
                    break;
                default:
                    break;
            }
            cursor = segment.end;
        }
        if (!sawSod) {
            return fail(ErrorCode::MissingSOD, cursor, "tile-part has no SOD marker");
        }
        if (cursor > tileEnd) {
            return fail(ErrorCode::TilePartBeyondStream, cursor,
                        "tile-part data starts beyond its declared Psot range");
        }

        if (state->tilePartCount + 1 > limits_.maxTileParts) {
            return fail(ErrorCode::ResourceLimitExceeded, offset,
                        "tile-part count exceeds the configured ceiling");
        }

        auto found = state->tileTracks.find(tileIndex);
        if (found == state->tileTracks.end()) {
            if (tilePartIndex != 0) {
                return fail(ErrorCode::OutOfOrderTilePart, payload + 6,
                            "first observed tile-part for a tile must have TPsot 0");
            }
            TileTrack track;
            track.nextPart = static_cast<std::uint16_t>(tilePartIndex + 1U);
            track.count = 1;
            track.totalParts = totalParts;
            track.totalKnown = totalParts != 0;
            state->tileTracks.emplace(tileIndex, track);
        } else {
            TileTrack& track = found->second;
            if (tilePartIndex != track.nextPart) {
                const ErrorCode code = tilePartIndex < track.nextPart
                                           ? ErrorCode::DuplicateTilePart
                                           : ErrorCode::OutOfOrderTilePart;
                return fail(code, payload + 6,
                            "tile-part index is duplicated or out of sequence");
            }
            if (totalParts != 0) {
                if (track.totalKnown && track.totalParts != totalParts) {
                    return fail(ErrorCode::InvalidSOT, payload + 7,
                                "TNsot changes between tile-parts of the same tile");
                }
                track.totalParts = totalParts;
                track.totalKnown = true;
            }
            track.nextPart = static_cast<std::uint16_t>(tilePartIndex + 1U);
            ++track.count;
        }

        ++state->tilePartCount;
        result_.tilePartCount = state->tilePartCount;
        *nextOffset = tileEnd;
        return true;
    }

    bool validateCodestream(std::size_t begin, std::size_t end) {
        if (begin > end || end > size_) {
            return fail(ErrorCode::InvalidCodestream, begin,
                        "codestream range is outside the input buffer");
        }
        if (end - begin < 2) {
            return fail(ErrorCode::InputTooShort, begin, "codestream has no SOC marker");
        }

        std::uint16_t marker = 0;
        if (!readU16(begin, end, &marker)) {
            return false;
        }
        if (marker != kSoc) {
            return fail(ErrorCode::MissingMarker, begin, "codestream does not start with SOC");
        }

        CodestreamState state;
        std::size_t cursor = begin + 2;
        if (!validateSiz(cursor, end, &state, &cursor)) {
            return false;
        }

        bool sawSot = false;
        while (cursor < end) {
            if (end - cursor < 2) {
                return fail(ErrorCode::MarkerOutOfBounds, cursor,
                            "main header ends with a partial marker");
            }
            if (!readU16(cursor, end, &marker)) {
                return false;
            }
            if (marker == kEoc) {
                return fail(ErrorCode::MissingMarker, cursor,
                            "main header contains EOC without any tile-part");
            }
            if (marker == kSoc) {
                return fail(ErrorCode::DuplicateMarker, cursor,
                            "duplicate SOC marker in main header");
            }
            if (marker == kSod) {
                return fail(ErrorCode::MarkerOrder, cursor,
                            "SOD appears in the main header");
            }
            if (marker == kSot) {
                sawSot = true;
                break;
            }

            Segment segment;
            if (!readSegment(cursor, end, &segment)) {
                return false;
            }
            switch (segment.marker) {
                case kSiz:
                    return fail(ErrorCode::DuplicateMarker, cursor,
                                "duplicate SIZ marker in main header");
                case kCod:
                    if (state.codSeen) {
                        return fail(ErrorCode::DuplicateMarker, cursor,
                                    "duplicate COD marker in main header");
                    }
                    if (!parseCod(cursor, end, &state.decompositionLevels)) {
                        return false;
                    }
                    state.codSeen = true;
                    state.componentDecomposition.assign(state.componentCount,
                                                        state.decompositionLevels);
                    break;
                case kCoc: {
                    if (!state.codSeen) {
                        return fail(ErrorCode::MarkerOrder, cursor,
                                    "COC appears before COD in the main header");
                    }
                    std::uint16_t component = 0;
                    std::uint8_t decomposition = 0;
                    if (!parseCoc(cursor, end, state.componentCount,
                                  &component, &decomposition)) {
                        return false;
                    }
                    state.componentDecomposition[component] = decomposition;
                    break;
                }
                case kQcd:
                    if (!state.codSeen) {
                        return fail(ErrorCode::MarkerOrder, cursor,
                                    "QCD appears before COD in the main header");
                    }
                    if (state.qcdSeen) {
                        return fail(ErrorCode::DuplicateMarker, cursor,
                                    "duplicate QCD marker in main header");
                    }
                    if (!parseQcd(cursor, end, state.decompositionLevels)) {
                        return false;
                    }
                    state.qcdSeen = true;
                    break;
                case kQcc:
                    if (!state.codSeen) {
                        return fail(ErrorCode::MarkerOrder, cursor,
                                    "QCC appears before COD in the main header");
                    }
                    if (!parseQcc(cursor, end, state, nullptr, true,
                                  state.decompositionLevels)) {
                        return false;
                    }
                    break;
                case kTlm:
                    if (!parseTlm(cursor, end, &state)) {
                        return false;
                    }
                    break;
                default:
                    break;
            }
            cursor = segment.end;
        }

        if (!sawSot) {
            return fail(ErrorCode::MissingMarker, cursor,
                        "main header has no SOT marker");
        }
        if (!state.codSeen) {
            return fail(ErrorCode::MissingMarker, cursor,
                        "main header has no COD marker");
        }
        if (!state.qcdSeen) {
            return fail(ErrorCode::MissingMarker, cursor,
                        "main header has no QCD marker");
        }

        size_t tileCursor = cursor;
        bool sawEoc = false;
        while (tileCursor < end) {
            if (end - tileCursor < 2) {
                return fail(ErrorCode::MissingEOC, tileCursor,
                            "codestream ends without a complete EOC marker");
            }
            if (!readU16(tileCursor, end, &marker)) {
                return false;
            }
            if (marker == kEoc) {
                if (tileCursor + 2 != end) {
                    return fail(ErrorCode::TrailingData, tileCursor + 2,
                                "bytes follow the codestream EOC marker");
                }
                sawEoc = true;
                break;
            }
            if (marker != kSot) {
                return fail(ErrorCode::InvalidCodestream, tileCursor,
                            "tile sequence contains neither SOT nor EOC");
            }
            if (!parseTilePart(tileCursor, end, &state, &tileCursor)) {
                return false;
            }
        }
        if (!sawEoc) {
            return fail(ErrorCode::MissingEOC, tileCursor,
                        "codestream has no final EOC marker");
        }
        if (state.tilePartCount == 0) {
            return fail(ErrorCode::MissingMarker, cursor,
                        "codestream contains no complete tile-part");
        }
        if (state.tileTracks.size() != state.tileCount) {
            return fail(ErrorCode::MissingMarker, cursor,
                        "one or more tiles from the SIZ tile grid have no tile-part");
        }
        for (const auto& entry : state.tileTracks) {
            const TileTrack& track = entry.second;
            if (track.totalKnown && track.count != track.totalParts) {
                return fail(ErrorCode::InvalidSOT, cursor,
                            "observed tile-part count does not match TNsot");
            }
        }

        result_.tilePartCount = state.tilePartCount;
        return true;
    }

    const std::uint8_t* data_;
    std::size_t size_;
    Limits limits_;
    ValidationResult result_;
    std::size_t jp2cCount_ = 0;
};

}  // namespace

const char* errorCodeName(ErrorCode code) noexcept {
    switch (code) {
        case ErrorCode::Ok:
            return "Ok";
        case ErrorCode::NullInput:
            return "NullInput";
        case ErrorCode::InputTooShort:
            return "InputTooShort";
        case ErrorCode::UnrecognizedFormat:
            return "UnrecognizedFormat";
        case ErrorCode::InvalidSignature:
            return "InvalidSignature";
        case ErrorCode::MissingFileType:
            return "MissingFileType";
        case ErrorCode::InvalidFileType:
            return "InvalidFileType";
        case ErrorCode::UnsupportedBrand:
            return "UnsupportedBrand";
        case ErrorCode::InvalidBoxHeader:
            return "InvalidBoxHeader";
        case ErrorCode::ZeroBoxLength:
            return "ZeroBoxLength";
        case ErrorCode::BoxOutOfBounds:
            return "BoxOutOfBounds";
        case ErrorCode::ExtendedLengthOverflow:
            return "ExtendedLengthOverflow";
        case ErrorCode::NestingDepthExceeded:
            return "NestingDepthExceeded";
        case ErrorCode::BoxCountExceeded:
            return "BoxCountExceeded";
        case ErrorCode::OverlappingBoxes:
            return "OverlappingBoxes";
        case ErrorCode::InvalidCodestream:
            return "InvalidCodestream";
        case ErrorCode::MissingMarker:
            return "MissingMarker";
        case ErrorCode::MarkerOutOfBounds:
            return "MarkerOutOfBounds";
        case ErrorCode::InvalidSegmentLength:
            return "InvalidSegmentLength";
        case ErrorCode::DuplicateMarker:
            return "DuplicateMarker";
        case ErrorCode::MarkerOrder:
            return "MarkerOrder";
        case ErrorCode::InvalidSIZ:
            return "InvalidSIZ";
        case ErrorCode::GridOverflow:
            return "GridOverflow";
        case ErrorCode::ResourceLimitExceeded:
            return "ResourceLimitExceeded";
        case ErrorCode::InvalidComponentDepth:
            return "InvalidComponentDepth";
        case ErrorCode::InvalidCOD:
            return "InvalidCOD";
        case ErrorCode::InvalidQCD:
            return "InvalidQCD";
        case ErrorCode::InvalidTLM:
            return "InvalidTLM";
        case ErrorCode::InvalidSOT:
            return "InvalidSOT";
        case ErrorCode::TileIndexOutOfRange:
            return "TileIndexOutOfRange";
        case ErrorCode::DuplicateTilePart:
            return "DuplicateTilePart";
        case ErrorCode::OutOfOrderTilePart:
            return "OutOfOrderTilePart";
        case ErrorCode::TilePartBeyondStream:
            return "TilePartBeyondStream";
        case ErrorCode::MissingSOD:
            return "MissingSOD";
        case ErrorCode::MissingEOC:
            return "MissingEOC";
        case ErrorCode::TrailingData:
            return "TrailingData";
    }
    return "Unknown";
}

const char* inputFormatName(InputFormat format) noexcept {
    switch (format) {
        case InputFormat::Unknown:
            return "unknown";
        case InputFormat::Jp2:
            return "jp2";
        case InputFormat::RawJ2k:
            return "j2k";
    }
    return "unknown";
}

ValidationResult validate(const std::uint8_t* data,
                          std::size_t size,
                          const ValidationOptions& options) {
    Validator validator(data, size, options);
    return validator.run();
}

ValidationResult validate(const std::vector<std::uint8_t>& data,
                          const ValidationOptions& options) {
    return validate(data.empty() ? nullptr : data.data(), data.size(), options);
}

}  // namespace jp2guard
