#ifndef TOAST_POINTER_H
#define TOAST_POINTER_H

#include "toast/types.h"

namespace toast {

// Compact out-of-line pointer kept inside the main tuple. The wire image is
// exactly 18 bytes (the task's TOAST pointer size):
//
//   offset  size  field
//   0       1     magic tag (0x54 'T')
//   1       1     compression algorithm id (CompressionAlgo)
//   2       4     raw_size   (logical uncompressed value length)
//   6       4     ext_size    (bytes stored in TOAST chunks)
//   10      4     value_id   (chunk_id, unique within toast_rel_id)
//   14      4     toast_rel_id (TOAST relation owning the chunks)
//
// This mirrors PostgreSQL's varatt_external (rawsize / extinfo / valueid /
// toastrelid) extended with an explicit algorithm tag.
struct ToastPointer {
    std::uint32_t rawSize = 0;
    std::uint32_t extSize = 0;
    std::uint32_t valueId = 0;
    std::uint32_t toastRelId = 0;
    CompressionAlgo algo = CompressionAlgo::None;

    static constexpr std::size_t WIRE_SIZE = kToastPointerWireSize;
    static constexpr std::uint8_t kMagic = 0x54u;  // 'T'

    Bytes encode() const;
    static ToastPointer decode(ByteView wire);

    bool isWellFormed() const noexcept;
    bool operator==(const ToastPointer& other) const noexcept;
    bool operator!=(const ToastPointer& other) const noexcept;
};

// Compressed inline envelope used by InlineCompressed columns:
//   [algo:1][raw_size:u32 LE][compressed payload...]
constexpr std::size_t kCompressedEnvelopeHeaderSize = 5;

Bytes wrapCompressedEnvelope(CompressionAlgo algo, std::uint32_t rawSize,
                             const Bytes& compressedPayload);

// Parses an envelope. On success returns the payload as a view into `envelope`
// and fills algo/rawSize. Throws ToastError(CorruptData) on malformed input.
void unwrapCompressedEnvelope(ByteView envelope, CompressionAlgo& algo,
                              std::uint32_t& rawSize, ByteView& payload);

// Returns the algorithm id stored in an envelope without decompressing.
CompressionAlgo peekEnvelopeAlgo(ByteView envelope);

}  // namespace toast

#endif  // TOAST_POINTER_H
