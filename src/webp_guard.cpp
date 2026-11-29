#include "webp_guard/webp_guard.hpp"

#include <array>
#include <cstring>

namespace webp_guard {

namespace {

constexpr size_t kContainerHeaderSize = 12;
constexpr size_t kChunkHeaderSize = 8;
constexpr size_t kVp8xPayloadSize = 10;
constexpr size_t kVp8HeaderSize = 10;
constexpr size_t kVp8lHeaderSize = 5;
constexpr size_t kAnimPayloadSize = 6;
constexpr size_t kAnmfFrameHeaderSize = 16;

constexpr uint8_t kVp8FrameTag0 = 0x9D;
constexpr uint8_t kVp8FrameTag1 = 0x01;
constexpr uint8_t kVp8FrameTag2 = 0x2A;
constexpr uint8_t kVp8lSignature = 0x2F;

template <size_t N>
bool fourcc_eq(const uint8_t* p, const char (&tag)[N]) {
    return std::memcmp(p, tag, 4) == 0;
}

uint16_t read_u16_le(const uint8_t* p) {
    return static_cast<uint16_t>(static_cast<uint16_t>(p[0]) |
                                 (static_cast<uint16_t>(p[1]) << 8));
}

uint32_t read_u24_le(const uint8_t* p) {
    return static_cast<uint32_t>(p[0]) |
           (static_cast<uint32_t>(p[1]) << 8) |
           (static_cast<uint32_t>(p[2]) << 16);
}

uint32_t read_u32_le(const uint8_t* p) {
    return static_cast<uint32_t>(p[0]) |
           (static_cast<uint32_t>(p[1]) << 8) |
           (static_cast<uint32_t>(p[2]) << 16) |
           (static_cast<uint32_t>(p[3]) << 24);
}

struct ChunkView {
    std::array<uint8_t, 4> fourcc{};
    uint32_t size = 0;
    size_t payload_offset = 0;
    size_t payload_end = 0;
    size_t next_offset = 0;
};

template <size_t N>
bool is_chunk(const ChunkView& chunk, const char (&tag)[N]) {
    return fourcc_eq(chunk.fourcc.data(), tag);
}

struct FrameInfo {
    uint32_t width = 0;
    uint32_t height = 0;
    bool alpha = false;
};

class Auditor {
public:
    Auditor(const uint8_t* data, size_t size, Policy policy)
        : data_(data), size_(size), policy_(policy) {}

    Result run() {
        if (size_ < kContainerHeaderSize) {
            return fail(ErrorCode::kTooSmall, 0, "file smaller than 12-byte RIFF header");
        }
        if (!fourcc_eq(data_, "RIFF")) {
            return fail(ErrorCode::kBadRiffFourcc, 0, "missing RIFF FourCC");
        }
        const uint32_t riff_size = read_u32_le(data_ + 4);
        if (!fourcc_eq(data_ + 8, "WEBP")) {
            return fail(ErrorCode::kBadWebpFourcc, 8, "missing WEBP FourCC");
        }
        if (riff_size < 4) {
            return fail(ErrorCode::kRiffSizeTooSmall, 4, "riff_size must be at least 4");
        }
        if (static_cast<uint64_t>(8ULL) + riff_size != size_) {
            return fail(ErrorCode::kRiffSizeMismatch, 4,
                        "riff_size does not equal file_size - 8 (tail polyglot payload)");
        }

        size_t offset = kContainerHeaderSize;
        bool first = true;
        bool simple = false;
        bool extended = false;

        while (offset < size_) {
            const size_t chunk_offset = offset;
            ChunkView chunk;
            Result error = read_chunk(chunk, offset, size_);
            if (!error.ok) {
                return error;
            }
            offset = chunk.next_offset;

            if (first) {
                first = false;
                if (is_chunk(chunk, "VP8 ") || is_chunk(chunk, "VP8L")) {
                    simple = true;
                    error = audit_simple(chunk);
                } else if (is_chunk(chunk, "VP8X")) {
                    extended = true;
                    error = audit_vp8x(chunk);
                } else {
                    return fail(ErrorCode::kFirstChunkInvalid, chunk_offset,
                                "first chunk must be VP8 , VP8L or VP8X");
                }
                if (!error.ok) {
                    return error;
                }
                continue;
            }

            if (simple) {
                return fail(ErrorCode::kSimpleFormatExtraChunk, chunk_offset,
                            "simple WebP must contain a single bitstream chunk");
            }

            error = audit_extended_chunk(chunk, chunk_offset);
            if (!error.ok) {
                return error;
            }
        }

        return finalize(first, extended);
    }

private:
    const uint8_t* data_;
    size_t size_;
    Policy policy_;

    uint32_t canvas_width_ = 0;
    uint32_t canvas_height_ = 0;
    bool flag_anim_ = false;
    bool flag_alph_ = false;

    bool seen_iccp_ = false;
    bool seen_alph_ = false;
    bool seen_exif_ = false;
    bool seen_xmp_ = false;
    bool seen_anim_ = false;
    bool seen_bitstream_ = false;
    int last_rank_ = 0;
    uint32_t frame_count_ = 0;
    bool any_frame_alpha_ = false;

    Result fail(ErrorCode code, size_t offset, const char* message) const {
        Result result;
        result.ok = false;
        result.code = code;
        result.offset = offset;
        result.message = message;
        return result;
    }

    static Result ok_result() {
        Result result;
        result.ok = true;
        result.code = ErrorCode::kOk;
        result.message = "ok";
        return result;
    }

    static int extended_rank(const ChunkView& chunk) {
        if (is_chunk(chunk, "ICCP")) return 1;
        if (is_chunk(chunk, "ANIM")) return 2;
        if (is_chunk(chunk, "ANMF")) return 3;
        if (is_chunk(chunk, "ALPH")) return 4;
        if (is_chunk(chunk, "VP8 ") || is_chunk(chunk, "VP8L")) return 4;
        if (is_chunk(chunk, "EXIF")) return 5;
        if (is_chunk(chunk, "XMP")) return 6;
        return 7;
    }

    Result audit_simple(const ChunkView& chunk) {
        FrameInfo frame;
        if (is_chunk(chunk, "VP8 ")) {
            Result error = parse_vp8(chunk, frame);
            if (!error.ok) return error;
        } else {
            Result error = parse_vp8l(chunk, frame, 0, 0);
            if (!error.ok) return error;
        }
        canvas_width_ = frame.width;
        canvas_height_ = frame.height;
        if (frame.width < 1u || frame.width > policy_.max_dim ||
            frame.height < 1u || frame.height > policy_.max_dim) {
            return fail(ErrorCode::kVp8xDimensionTooLarge, chunk.payload_offset,
                        "frame dimension exceeds policy.max_dim");
        }
        if (static_cast<uint64_t>(frame.width) * frame.height > policy_.max_pixels) {
            return fail(ErrorCode::kVp8xPixelBomb, chunk.payload_offset,
                        "frame pixel count exceeds policy.max_pixels");
        }
        return ok_result();
    }

    Result audit_vp8x(const ChunkView& chunk) {
        if (chunk.size != kVp8xPayloadSize) {
            return fail(ErrorCode::kVp8xBadChunkSize, chunk.payload_offset,
                        "VP8X chunk_size must be 10");
        }
        const uint8_t* payload = data_ + chunk.payload_offset;
        const uint8_t flags = payload[0];
        if ((flags & 0xC1u) != 0u) {
            return fail(ErrorCode::kVp8xReservedNonZero, chunk.payload_offset,
                        "VP8X reserved flag bits 7,6,0 must be zero");
        }
        if (payload[1] != 0u || payload[2] != 0u || payload[3] != 0u) {
            return fail(ErrorCode::kVp8xReservedNonZero, chunk.payload_offset + 1,
                        "VP8X reserved bytes 1..3 must be zero");
        }
        flag_anim_ = (flags & 0x02u) != 0u;
        flag_alph_ = (flags & 0x10u) != 0u;

        canvas_width_ = read_u24_le(payload + 4) + 1u;
        canvas_height_ = read_u24_le(payload + 7) + 1u;
        if (canvas_width_ > policy_.max_dim || canvas_height_ > policy_.max_dim) {
            return fail(ErrorCode::kVp8xDimensionTooLarge, chunk.payload_offset + 4,
                        "canvas dimension exceeds policy.max_dim");
        }
        if (static_cast<uint64_t>(canvas_width_) * canvas_height_ > policy_.max_pixels) {
            return fail(ErrorCode::kVp8xPixelBomb, chunk.payload_offset + 4,
                        "canvas pixel count exceeds policy.max_pixels (pixel bomb)");
        }
        return ok_result();
    }

    Result duplicate(size_t offset) const {
        return fail(ErrorCode::kDuplicateChunk, offset,
                    "single-value chunk appears more than once");
    }

    Result anim_context_error(size_t offset) const {
        return fail(ErrorCode::kFlagChunkMismatch, offset,
                    "chunk not permitted under the VP8X ANIM flag state");
    }

    Result audit_extended_chunk(const ChunkView& chunk, size_t chunk_offset) {
        const int rank = extended_rank(chunk);
        if (rank < last_rank_) {
            return fail(ErrorCode::kChunkOrder, chunk_offset,
                        "top-level chunks are out of mandated order");
        }
        last_rank_ = rank;

        if (is_chunk(chunk, "ICCP")) {
            if (seen_iccp_) return duplicate(chunk_offset);
            if (flag_anim_) return anim_context_error(chunk_offset);
            seen_iccp_ = true;
        } else if (is_chunk(chunk, "ANIM")) {
            if (seen_anim_) return duplicate(chunk_offset);
            if (!flag_anim_) return anim_context_error(chunk_offset);
            if (chunk.size != kAnimPayloadSize) {
                return fail(ErrorCode::kAnimBadChunkSize, chunk_offset + 4,
                            "ANIM chunk_size must be 6");
            }
            seen_anim_ = true;
        } else if (is_chunk(chunk, "ANMF")) {
            if (!flag_anim_) return anim_context_error(chunk_offset);
            Result error = audit_anmf(chunk, chunk_offset);
            if (!error.ok) return error;
        } else if (is_chunk(chunk, "ALPH")) {
            if (flag_anim_) return anim_context_error(chunk_offset);
            if (seen_alph_) return duplicate(chunk_offset);
            seen_alph_ = true;
            Result error = audit_alph(chunk, canvas_width_, canvas_height_, chunk_offset);
            if (!error.ok) return error;
        } else if (is_chunk(chunk, "VP8 ") || is_chunk(chunk, "VP8L")) {
            if (flag_anim_) return anim_context_error(chunk_offset);
            if (seen_bitstream_) return duplicate(chunk_offset);
            seen_bitstream_ = true;
            FrameInfo frame;
            Result error = is_chunk(chunk, "VP8 ")
                               ? parse_vp8(chunk, frame)
                               : parse_vp8l(chunk, frame, canvas_width_, canvas_height_);
            if (!error.ok) return error;
            if (frame.width != canvas_width_ || frame.height != canvas_height_) {
                return fail(ErrorCode::kVp8lDimensionMismatch, chunk_offset,
                            "bitstream dimensions do not match VP8X canvas");
            }
        } else if (is_chunk(chunk, "EXIF")) {
            if (seen_exif_) return duplicate(chunk_offset);
            seen_exif_ = true;
        } else if (is_chunk(chunk, "XMP")) {
            if (seen_xmp_) return duplicate(chunk_offset);
            seen_xmp_ = true;
        } else if (policy_.reject_unknown_chunks) {
            return fail(ErrorCode::kUnknownChunk, chunk_offset,
                        "unknown/private FourCC chunk is forbidden by policy");
        }
        return ok_result();
    }

    Result read_chunk(ChunkView& chunk, size_t offset, size_t limit) {
        if (limit - offset < kChunkHeaderSize) {
            return fail(ErrorCode::kTruncatedChunkHeader, offset,
                        "not enough bytes for chunk header");
        }
        std::memcpy(chunk.fourcc.data(), data_ + offset, 4);
        chunk.size = read_u32_le(data_ + offset + 4);

        const uint64_t payload_begin = static_cast<uint64_t>(offset) + kChunkHeaderSize;
        const uint64_t payload_end64 = payload_begin + static_cast<uint64_t>(chunk.size);
        if (payload_end64 > static_cast<uint64_t>(limit)) {
            if (payload_end64 < payload_begin) {
                return fail(ErrorCode::kChunkSizeOverflow, offset + 4,
                            "chunk payload offset 64-bit wrap");
            }
            return fail(ErrorCode::kChunkOutOfBounds, offset + 4,
                        "chunk payload exceeds container bounds");
        }

        chunk.payload_offset = static_cast<size_t>(payload_begin);
        chunk.payload_end = static_cast<size_t>(payload_end64);
        uint64_t next = payload_end64;
        if ((chunk.size & 1u) != 0u) {
            if (next >= static_cast<uint64_t>(limit)) {
                return fail(ErrorCode::kPaddingMissing, static_cast<size_t>(next),
                            "odd-sized chunk missing alignment padding");
            }
            const uint8_t padding = data_[static_cast<size_t>(next)];
            if (padding != 0u) {
                return fail(ErrorCode::kPaddingNonZero, static_cast<size_t>(next),
                            "odd-sized chunk padding byte must be 0x00");
            }
            ++next;
        }
        chunk.next_offset = static_cast<size_t>(next);
        return ok_result();
    }

    Result audit_anmf(const ChunkView& chunk, size_t chunk_offset) {
        if (chunk.size < kAnmfFrameHeaderSize) {
            return fail(ErrorCode::kAnmfTruncated, chunk_offset,
                        "ANMF payload smaller than 16-byte frame header");
        }
        const uint8_t* header = data_ + chunk.payload_offset;
        const uint32_t frame_x = read_u24_le(header);
        const uint32_t frame_y = read_u24_le(header + 3);
        const uint32_t frame_w = read_u24_le(header + 6) + 1u;
        const uint32_t frame_h = read_u24_le(header + 9) + 1u;

        const uint64_t right = static_cast<uint64_t>(frame_x) + frame_w;
        const uint64_t bottom = static_cast<uint64_t>(frame_y) + frame_h;
        if (right > canvas_width_ || bottom > canvas_height_) {
            return fail(ErrorCode::kAnmfFrameOutOfBounds, chunk_offset,
                        "ANMF frame rectangle exceeds VP8X canvas bounds");
        }

        const size_t frame_end =
            chunk.payload_offset + static_cast<size_t>(chunk.size);
        if (chunk.next_offset !=
            frame_end + ((chunk.size & 1u) != 0u ? 1u : 0u)) {
            return fail(ErrorCode::kAnmfTruncated, chunk.payload_offset,
                        "ANMF chunk alignment padding inconsistent");
        }
        size_t cursor = chunk.payload_offset + kAnmfFrameHeaderSize;

        bool frame_has_alph = false;
        bool frame_has_bitstream = false;
        while (cursor < frame_end) {
            ChunkView sub;
            Result error = read_chunk(sub, cursor, frame_end);
            if (!error.ok) {
                if (error.code == ErrorCode::kTruncatedChunkHeader) {
                    return fail(ErrorCode::kAnmfBadSubchunk, error.offset,
                                "ANMF sub-chunk header truncated");
                }
                return error;
            }
            if (sub.next_offset > frame_end) {
                return fail(ErrorCode::kAnmfBadSubchunk, cursor,
                            "ANMF sub-chunk overruns frame payload");
            }

            if (is_chunk(sub, "ALPH")) {
                if (frame_has_alph || frame_has_bitstream) {
                    return fail(ErrorCode::kAnmfBadSubchunk, cursor,
                                "ANMF allows only one optional ALPH before the bitstream");
                }
                frame_has_alph = true;
                cursor = sub.next_offset;
                error = audit_alph(sub, frame_w, frame_h, chunk_offset);
                if (!error.ok) return error;
            } else if (is_chunk(sub, "VP8 ") || is_chunk(sub, "VP8L")) {
                if (frame_has_bitstream || sub.next_offset != frame_end) {
                    return fail(ErrorCode::kAnmfBadSubchunk, cursor,
                                "ANMF allows only a single VP8 /VP8L bitstream");
                }
                frame_has_bitstream = true;
                cursor = sub.next_offset;
                FrameInfo frame;
                error = is_chunk(sub, "VP8 ")
                            ? parse_vp8(sub, frame)
                            : parse_vp8l(sub, frame, frame_w, frame_h);
                if (!error.ok) return error;
                if (frame.width != frame_w || frame.height != frame_h) {
                    return fail(ErrorCode::kVp8lDimensionMismatch, chunk_offset,
                                "ANMF bitstream dimensions do not match frame rectangle");
                }
            } else {
                return fail(ErrorCode::kAnmfBadSubchunk, cursor,
                            "ANMF only permits ALPH followed by one VP8 /VP8L chunk");
            }
        }

        if (!frame_has_bitstream) {
            return fail(ErrorCode::kMissingBitstream, chunk_offset,
                        "ANMF frame contains no VP8 /VP8L bitstream");
        }
        if (frame_has_alph) {
            any_frame_alpha_ = true;
        }
        ++frame_count_;
        return ok_result();
    }

    Result audit_alph(const ChunkView& chunk, uint32_t width, uint32_t height,
                      size_t chunk_offset) {
        if (chunk.size < 1u) {
            return fail(ErrorCode::kAlphTruncated, chunk_offset,
                        "ALPH chunk has no control byte");
        }
        const uint8_t control = data_[chunk.payload_offset];
        if ((control & 0xC0u) != 0u) {
            return fail(ErrorCode::kAlphReservedNonZero, chunk.payload_offset,
                        "ALPH reserved top two bits must be zero");
        }
        const uint8_t compression = control & 0x03u;
        if (compression > 1u) {
            return fail(ErrorCode::kAlphBadCompression, chunk.payload_offset,
                        "ALPH compression method must be 0 (raw) or 1 (lossless)");
        }
        const uint32_t payload_size = chunk.size - 1u;
        if (compression == 0u) {
            const uint64_t expected =
                static_cast<uint64_t>(width) * static_cast<uint64_t>(height);
            if (static_cast<uint64_t>(payload_size) != expected) {
                return fail(ErrorCode::kAlphBadLength, chunk_offset + 4,
                            "uncompressed ALPH payload length must equal W * H");
            }
        }
        return ok_result();
    }

    Result parse_vp8(const ChunkView& chunk, FrameInfo& frame) const {
        if (chunk.size < kVp8HeaderSize) {
            return fail(ErrorCode::kVp8Truncated, chunk.payload_offset,
                        "VP8 bitstream smaller than 10-byte keyframe header");
        }
        const uint8_t* p = data_ + chunk.payload_offset;
        if ((p[0] & 0x01u) != 0u) {
            return fail(ErrorCode::kVp8NotKeyFrame, chunk.payload_offset,
                        "VP8 frame_type must be 0 (keyframe)");
        }
        if ((p[2] & 0x01u) == 0u) {
            return fail(ErrorCode::kVp8ShowFrameHidden, chunk.payload_offset,
                        "VP8 show_frame must be 1");
        }
        if (p[3] != kVp8FrameTag0 || p[4] != kVp8FrameTag1 ||
            p[5] != kVp8FrameTag2) {
            return fail(ErrorCode::kVp8BadSyncCode, chunk.payload_offset,
                        "VP8 start code must be 9D 01 2A");
        }

        const uint16_t raw_width = read_u16_le(p + 6);
        const uint16_t raw_height = read_u16_le(p + 8);
        frame.width = static_cast<uint32_t>(raw_width & 0x3FFFu);
        frame.height = static_cast<uint32_t>(raw_height & 0x3FFFu);
        frame.alpha = false;
        if (frame.width == 0u || frame.height == 0u) {
            return fail(ErrorCode::kVp8DimensionMismatch, chunk.payload_offset + 6,
                        "VP8 frame dimensions must be non-zero");
        }
        return ok_result();
    }

    Result parse_vp8l(const ChunkView& chunk, FrameInfo& frame,
                      uint32_t expected_width, uint32_t expected_height) const {
        if (chunk.size < kVp8lHeaderSize) {
            return fail(ErrorCode::kVp8lTruncated, chunk.payload_offset,
                        "VP8L bitstream smaller than 5-byte header");
        }
        const uint8_t* p = data_ + chunk.payload_offset;
        if (p[0] != kVp8lSignature) {
            return fail(ErrorCode::kVp8lBadSignature, chunk.payload_offset,
                        "VP8L signature byte must be 0x2F");
        }

        const uint32_t b1 = p[1];
        const uint32_t b2 = p[2];
        const uint32_t b3 = p[3];
        const uint32_t b4 = p[4];
        const uint32_t bits = b1 | (b2 << 8) | (b3 << 16) | (b4 << 24);

        const uint32_t version = (bits >> 29u) & 0x7u;
        if (version != 0u) {
            return fail(ErrorCode::kVp8lBadVersion, chunk.payload_offset + 4,
                        "VP8L version_number must be 0");
        }
        frame.alpha = ((bits >> 28u) & 0x1u) != 0u;
        const uint32_t width_minus_one = bits & 0x3FFFu;
        const uint32_t height_minus_one = (bits >> 14u) & 0x3FFFu;
        frame.width = width_minus_one + 1u;
        frame.height = height_minus_one + 1u;

        if (expected_width != 0u && expected_height != 0u &&
            (frame.width != expected_width || frame.height != expected_height)) {
            return fail(ErrorCode::kVp8lDimensionMismatch, chunk.payload_offset,
                        "VP8L frame dimensions do not match enclosing canvas/frame");
        }
        return ok_result();
    }

    Result finalize(bool no_chunks, bool extended) {
        if (no_chunks) {
            return fail(ErrorCode::kMissingBitstream, kContainerHeaderSize,
                        "WEBP container holds no chunks");
        }
        if (extended) {
            const bool iccp_flag = seen_iccp_;
            const bool exif_flag = seen_exif_;
            const bool xmp_flag = seen_xmp_;
            if (iccp_flag != read_vp8x_flag(0x20u) ||
                exif_flag != read_vp8x_flag(0x08u) ||
                xmp_flag != read_vp8x_flag(0x04u) ||
                flag_anim_ != seen_anim_ ||
                flag_alph_ != (seen_alph_ || any_frame_alpha_)) {
                return fail(ErrorCode::kFlagChunkMismatch, kContainerHeaderSize,
                            "VP8X flags and present chunks are not bidirectionally consistent");
            }
            if (!flag_anim_ && !seen_bitstream_) {
                return fail(ErrorCode::kMissingBitstream, kContainerHeaderSize,
                            "extended non-animated WebP contains no VP8 /VP8L chunk");
            }
            if (flag_anim_ && frame_count_ == 0u) {
                return fail(ErrorCode::kMissingBitstream, kContainerHeaderSize,
                            "animated WebP contains no ANMF frames");
            }
        }

        Result result;
        result.ok = true;
        result.code = ErrorCode::kOk;
        result.message = "ok";
        result.width = canvas_width_;
        result.height = canvas_height_;
        result.animated = flag_anim_;
        result.alpha = flag_alph_;
        result.frame_count = frame_count_;
        return result;
    }

    bool read_vp8x_flag(uint8_t mask) const {
        return (data_[kContainerHeaderSize + kChunkHeaderSize] & mask) != 0u;
    }
};

}  // namespace

Result audit(const uint8_t* data, size_t size, const Policy& policy) {
    if (data == nullptr && size != 0u) {
        Result result;
        result.code = ErrorCode::kTooSmall;
        result.message = "null input buffer";
        return result;
    }
    Auditor auditor(data, size, policy);
    return auditor.run();
}

Result audit(const std::vector<uint8_t>& data, const Policy& policy) {
    return audit(data.data(), data.size(), policy);
}

const char* error_code_name(ErrorCode code) noexcept {
    switch (code) {
        case ErrorCode::kOk: return "OK";
        case ErrorCode::kTooSmall: return "TOO_SMALL";
        case ErrorCode::kBadRiffFourcc: return "BAD_RIFF_FOURCC";
        case ErrorCode::kBadWebpFourcc: return "BAD_WEBP_FOURCC";
        case ErrorCode::kRiffSizeTooSmall: return "RIFF_SIZE_TOO_SMALL";
        case ErrorCode::kRiffSizeMismatch: return "RIFF_SIZE_MISMATCH";
        case ErrorCode::kTruncatedChunkHeader: return "TRUNCATED_CHUNK_HEADER";
        case ErrorCode::kChunkSizeOverflow: return "CHUNK_SIZE_OVERFLOW";
        case ErrorCode::kChunkOutOfBounds: return "CHUNK_OUT_OF_BOUNDS";
        case ErrorCode::kPaddingMissing: return "PADDING_MISSING";
        case ErrorCode::kPaddingNonZero: return "PADDING_NON_ZERO";
        case ErrorCode::kFirstChunkInvalid: return "FIRST_CHUNK_INVALID";
        case ErrorCode::kSimpleFormatExtraChunk: return "SIMPLE_FORMAT_EXTRA_CHUNK";
        case ErrorCode::kVp8xBadChunkSize: return "VP8X_BAD_CHUNK_SIZE";
        case ErrorCode::kVp8xReservedNonZero: return "VP8X_RESERVED_NON_ZERO";
        case ErrorCode::kVp8xDimensionTooLarge: return "VP8X_DIMENSION_TOO_LARGE";
        case ErrorCode::kVp8xPixelBomb: return "VP8X_PIXEL_BOMB";
        case ErrorCode::kDuplicateChunk: return "DUPLICATE_CHUNK";
        case ErrorCode::kChunkOrder: return "CHUNK_ORDER";
        case ErrorCode::kFlagChunkMismatch: return "FLAG_CHUNK_MISMATCH";
        case ErrorCode::kUnknownChunk: return "UNKNOWN_CHUNK";
        case ErrorCode::kAnimBadChunkSize: return "ANIM_BAD_CHUNK_SIZE";
        case ErrorCode::kAnmfTruncated: return "ANMF_TRUNCATED";
        case ErrorCode::kAnmfFrameOutOfBounds: return "ANMF_FRAME_OUT_OF_BOUNDS";
        case ErrorCode::kAnmfBadSubchunk: return "ANMF_BAD_SUBCHUNK";
        case ErrorCode::kMissingBitstream: return "MISSING_BITSTREAM";
        case ErrorCode::kVp8Truncated: return "VP8_TRUNCATED";
        case ErrorCode::kVp8NotKeyFrame: return "VP8_NOT_KEY_FRAME";
        case ErrorCode::kVp8ShowFrameHidden: return "VP8_SHOW_FRAME_HIDDEN";
        case ErrorCode::kVp8BadSyncCode: return "VP8_BAD_SYNC_CODE";
        case ErrorCode::kVp8DimensionMismatch: return "VP8_DIMENSION_MISMATCH";
        case ErrorCode::kVp8lTruncated: return "VP8L_TRUNCATED";
        case ErrorCode::kVp8lBadSignature: return "VP8L_BAD_SIGNATURE";
        case ErrorCode::kVp8lBadVersion: return "VP8L_BAD_VERSION";
        case ErrorCode::kVp8lDimensionMismatch: return "VP8L_DIMENSION_MISMATCH";
        case ErrorCode::kAlphTruncated: return "ALPH_TRUNCATED";
        case ErrorCode::kAlphReservedNonZero: return "ALPH_RESERVED_NON_ZERO";
        case ErrorCode::kAlphBadCompression: return "ALPH_BAD_COMPRESSION";
        case ErrorCode::kAlphBadLength: return "ALPH_BAD_LENGTH";
    }
    return "UNKNOWN_ERROR";
}

}  // namespace webp_guard
