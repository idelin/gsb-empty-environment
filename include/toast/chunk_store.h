#ifndef TOAST_CHUNK_STORE_H
#define TOAST_CHUNK_STORE_H

#include "toast/pointer.h"

#include <cstdint>
#include <unordered_map>

namespace toast {

// In-memory model of a standalone TOAST relation. Chunks are stored under the
// composite key (chunk_id == ToastPointer::valueId, chunk_seq), exactly like
// PostgreSQL's pg_toast.<rel> table with its (chunk_id, chunk_seq) index.
//
// Each inserted value starts with one reference owned by the encoded row.
// Rows sharing a value (update reuse) call retain(); deleting a row calls
// release(); the last release deletes every chunk of the value.
class ToastChunkTable {
public:
    ToastChunkTable() = default;
    ToastChunkTable(std::uint32_t toastRelId,
                    std::uint32_t maxChunkSize = kDefaultMaxChunkSize);

    std::uint32_t toastRelId() const noexcept { return toastRelId_; }
    std::uint32_t maxChunkSize() const noexcept { return maxChunkSize_; }

    // Slice `extData` (the bytes actually stored: raw or compressed payload)
    // into fixed-size chunks and allocate a fresh value_id. Reference count
    // starts at 1. `rawSize` is the logical pre-compression size.
    ToastPointer insertExternal(Bytes extData, CompressionAlgo algo,
                                std::uint32_t rawSize);

    void retain(std::uint32_t valueId);

    // Drop one reference. When the count reaches zero the value record and
    // all of its chunks are erased. Returns true if the value was removed.
    bool release(std::uint32_t valueId);

    // Unconditionally erase a value and all its chunks.
    void eraseValue(std::uint32_t valueId);

    bool contains(std::uint32_t valueId) const;
    std::int64_t refCount(std::uint32_t valueId) const;
    std::uint32_t chunkCount(std::uint32_t valueId) const;
    bool hasChunk(std::uint32_t valueId, std::uint32_t chunkSeq) const;
    std::size_t valueCount() const;
    std::size_t chunkRowCount() const;

    // Assemble the full ext-stored byte sequence (raw or compressed).
    Bytes readExtAll(const ToastPointer& pointer) const;

    // Read exactly ext-coordinate bytes [offset, offset + length). Only the
    // chunks covering that interval are touched; the start chunk is located
    // by division in O(1). Throws ToastError(OutOfRange) on bad bounds.
    Bytes readExtRange(const ToastPointer& pointer, std::uint32_t offset,
                       std::uint32_t length) const;

    // Read the logical value: reassemble ext bytes and decompress when the
    // pointer carries a compression algorithm.
    Bytes readLogical(const ToastPointer& pointer) const;

    // Observability counters used by tests and engine telemetry.
    std::uint64_t insertCalls() const noexcept { return insertCalls_; }
    std::uint64_t chunksWritten() const noexcept { return chunksWritten_; }
    std::uint64_t chunkLoads() const noexcept { return chunkLoads_; }
    void resetChunkLoads() noexcept { chunkLoads_ = 0; }

private:
    struct ValueRecord {
        ToastPointer pointer;
        std::uint32_t chunks = 0;
        std::int64_t refs = 0;
    };

    static std::uint64_t chunkKey(std::uint32_t chunkId,
                                  std::uint32_t chunkSeq) noexcept {
        return (static_cast<std::uint64_t>(chunkId) << 32) |
               static_cast<std::uint64_t>(chunkSeq);
    }

    const ValueRecord& requireValue(std::uint32_t valueId) const;

    std::uint32_t toastRelId_ = kDefaultToastRelId;
    std::uint32_t maxChunkSize_ = kDefaultMaxChunkSize;
    std::uint32_t nextValueId_ = 1;

    std::unordered_map<std::uint64_t, Bytes> chunks_;
    std::unordered_map<std::uint32_t, ValueRecord> values_;

    std::uint64_t insertCalls_ = 0;
    std::uint64_t chunksWritten_ = 0;
    mutable std::uint64_t chunkLoads_ = 0;
};

}  // namespace toast

#endif  // TOAST_CHUNK_STORE_H
