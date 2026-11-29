#ifndef WEBP_GUARD_WEBP_GUARD_HPP
#define WEBP_GUARD_WEBP_GUARD_HPP

#include <cstddef>
#include <cstdint>
#include <vector>

namespace webp_guard {

enum class ErrorCode : int {
    kOk = 0,
    kTooSmall,
    kBadRiffFourcc,
    kBadWebpFourcc,
    kRiffSizeTooSmall,
    kRiffSizeMismatch,
    kTruncatedChunkHeader,
    kChunkSizeOverflow,
    kChunkOutOfBounds,
    kPaddingMissing,
    kPaddingNonZero,
    kFirstChunkInvalid,
    kSimpleFormatExtraChunk,
    kVp8xBadChunkSize,
    kVp8xReservedNonZero,
    kVp8xDimensionTooLarge,
    kVp8xPixelBomb,
    kDuplicateChunk,
    kChunkOrder,
    kFlagChunkMismatch,
    kUnknownChunk,
    kAnimBadChunkSize,
    kAnmfTruncated,
    kAnmfFrameOutOfBounds,
    kAnmfBadSubchunk,
    kMissingBitstream,
    kVp8Truncated,
    kVp8NotKeyFrame,
    kVp8ShowFrameHidden,
    kVp8BadSyncCode,
    kVp8DimensionMismatch,
    kVp8lTruncated,
    kVp8lBadSignature,
    kVp8lBadVersion,
    kVp8lDimensionMismatch,
    kAlphTruncated,
    kAlphReservedNonZero,
    kAlphBadCompression,
    kAlphBadLength
};

struct Policy {
    uint32_t max_dim = 16383u;
    uint64_t max_pixels = 16383ULL * 16383ULL;
    bool reject_unknown_chunks = true;
};

struct Result {
    bool ok = false;
    ErrorCode code = ErrorCode::kOk;
    size_t offset = 0;
    const char* message = "";
    uint32_t width = 0;
    uint32_t height = 0;
    bool animated = false;
    bool alpha = false;
    uint32_t frame_count = 0;
};

Result audit(const uint8_t* data, size_t size, const Policy& policy = Policy{});
Result audit(const std::vector<uint8_t>& data, const Policy& policy = Policy{});

const char* error_code_name(ErrorCode code) noexcept;

}  // namespace webp_guard

#endif
