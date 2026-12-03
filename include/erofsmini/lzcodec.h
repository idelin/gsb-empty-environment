#pragma once

#include <cstddef>
#include <cstdint>
#include <vector>

namespace erofsmini {

// Self-contained, deterministic, byte-oriented lightweight lossless codec.
//
// Frame layout:
//   byte 0      method: 0 = raw payload, 1 = LZ77/RLE token stream
//   bytes 1..4  original (decompressed) length, little-endian uint32
//   bytes 5..   payload
//
// LZ77 token stream (all values byte-aligned, no bit packing):
//   0x00..0x7F            literal run: (v+1) literal bytes follow
//   0x80..0xFD            short match: length = (v-0x80)+3, then a uint16
//                         little-endian distance (1..4096)
//   0xFE <lo><hi>         long match: length = lo + (hi<<8) + 259
//   0xFF                  end of stream
//
// Runs of identical bytes are naturally emitted as RLE-style distance-1
// matches. The decoder is streaming so a frame split across several physical
// clusters can be decoded block by block without buffering the whole frame.

struct Compressed {
    std::vector<uint8_t> frame;
    bool raw; // true when storing uncompressed was smaller
};

// Compress one logical cluster. Always succeeds; falls back to a raw frame
// when compression does not shrink the data.
Compressed compressCluster(const uint8_t* data, size_t len);

// One-shot decompression of a complete frame.
bool decompressFrame(const uint8_t* frame, size_t frame_len,
                     std::vector<uint8_t>& out);

// Streaming decoder. Feed pcluster bytes (starting at clusterofs) with feed();
// requested bytes are copied into the caller's output window while the whole
// cluster is reconstructed inside the decoder with fixed O(cluster) memory.
class Decoder {
public:
    // `capacity` is the original cluster size; `skip`/`take` describe the
    // caller's requested slice of the reconstructed cluster.
    Decoder(uint32_t capacity, size_t skip, uint8_t* take_dst, size_t take);

    // Consume up to `len` input bytes. Returns false on malformed input.
    bool feed(const uint8_t* data, size_t len);

    // True once the full original cluster has been reconstructed.
    bool finished() const noexcept { return phase_ == PHASE_DONE; }
    bool error() const noexcept { return phase_ == PHASE_ERROR; }
    size_t produced() const noexcept { return produced_; }
    size_t taken() const noexcept { return taken_; }
    const std::vector<uint8_t>& output() const noexcept { return window_; }

private:
    enum Phase {
        PHASE_HEADER,
        PHASE_RAW,
        PHASE_TOKEN,
        PHASE_LITERAL,
        PHASE_LONG_LEN,
        PHASE_MATCH_DIST,
        PHASE_DONE,
        PHASE_ERROR
    };

    bool emitByte(uint8_t b);
    bool emitMatch(uint16_t distance, uint32_t length);
    bool step(uint8_t b);

    std::vector<uint8_t> window_;
    uint32_t capacity_;
    size_t skip_;
    uint8_t* take_dst_;
    size_t take_;
    size_t taken_ = 0;
    size_t produced_ = 0;
    Phase phase_ = PHASE_HEADER;
    uint8_t header_[5];
    uint8_t header_idx_ = 0;
    uint8_t method_ = 0;
    uint32_t original_len_ = 0;
    uint32_t raw_seen_ = 0;

    // Token parser state.
    uint8_t arg_[2];
    uint8_t arg_idx_ = 0;
    uint32_t arg_left_ = 0;
    uint32_t match_len_ = 0;
    uint16_t match_dist_ = 0;
};

} // namespace erofsmini
