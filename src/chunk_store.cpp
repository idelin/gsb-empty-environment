#include "toast/chunk_store.h"

#include "toast/pglz.h"

#include <algorithm>
#include <utility>

namespace toast {

ToastChunkTable::ToastChunkTable(std::uint32_t toastRelId,
                                 std::uint32_t maxChunkSize)
    : toastRelId_(toastRelId), maxChunkSize_(maxChunkSize) {
    if (maxChunkSize_ == 0u) {
        throw ToastError(ErrorCode::InvalidArgument,
                         "ToastChunkTable: maxChunkSize must be positive");
    }
}

const ToastChunkTable::ValueRecord& ToastChunkTable::requireValue(
    std::uint32_t valueId) const {
    const auto it = values_.find(valueId);
    if (it == values_.end()) {
        throw ToastError(ErrorCode::InvalidArgument,
                         "ToastChunkTable: unknown value_id " +
                             std::to_string(valueId));
    }
    return it->second;
}

ToastPointer ToastChunkTable::insertExternal(Bytes extData,
                                            CompressionAlgo algo,
                                            std::uint32_t rawSize) {
    if (extData.size() > static_cast<std::size_t>(UINT32_MAX)) {
        throw ToastError(ErrorCode::InvalidArgument,
                         "ToastChunkTable: ext payload too large");
    }
    if (rawSize > static_cast<std::uint32_t>(UINT32_MAX)) {
        throw ToastError(ErrorCode::InvalidArgument,
                         "ToastChunkTable: rawSize out of range");
    }

    const std::uint32_t valueId = nextValueId_++;
    ToastPointer pointer;
    pointer.rawSize = rawSize;
    pointer.extSize = checkedU32(extData.size());
    pointer.valueId = valueId;
    pointer.toastRelId = toastRelId_;
    pointer.algo = algo;

    std::uint32_t seq = 0;
    for (std::size_t offset = 0; offset < extData.size();
         offset += static_cast<std::size_t>(maxChunkSize_)) {
        const std::size_t length =
            std::min(extData.size() - offset,
                     static_cast<std::size_t>(maxChunkSize_));
        Bytes piece(extData.begin() + static_cast<std::ptrdiff_t>(offset),
                    extData.begin() +
                        static_cast<std::ptrdiff_t>(offset + length));
        chunks_.emplace(chunkKey(valueId, seq), std::move(piece));
        ++seq;
        ++chunksWritten_;
    }

    ValueRecord record;
    record.pointer = pointer;
    record.chunks = seq;
    record.refs = 1;
    values_.emplace(valueId, std::move(record));
    ++insertCalls_;
    return pointer;
}

void ToastChunkTable::retain(std::uint32_t valueId) {
    const auto it = values_.find(valueId);
    if (it == values_.end()) {
        throw ToastError(ErrorCode::InvalidArgument,
                         "ToastChunkTable::retain: unknown value_id " +
                             std::to_string(valueId));
    }
    ValueRecord& record = it->second;
    ++record.refs;
}

bool ToastChunkTable::release(std::uint32_t valueId) {
    const auto it = values_.find(valueId);
    if (it == values_.end()) {
        throw ToastError(ErrorCode::InvalidArgument,
                         "ToastChunkTable::release: unknown value_id " +
                             std::to_string(valueId));
    }
    ValueRecord& record = it->second;
    if (record.refs <= 0) {
        throw ToastError(ErrorCode::Internal,
                         "ToastChunkTable: release without a matching reference");
    }
    --record.refs;
    if (record.refs > 0) {
        return false;
    }

    const std::uint32_t chunkCount = record.chunks;
    values_.erase(valueId);
    for (std::uint32_t seq = 0; seq < chunkCount; ++seq) {
        chunks_.erase(chunkKey(valueId, seq));
    }
    return true;
}

void ToastChunkTable::eraseValue(std::uint32_t valueId) {
    const auto it = values_.find(valueId);
    if (it == values_.end()) {
        return;
    }
    const std::uint32_t chunkCount = it->second.chunks;
    values_.erase(it);
    for (std::uint32_t seq = 0; seq < chunkCount; ++seq) {
        chunks_.erase(chunkKey(valueId, seq));
    }
}

bool ToastChunkTable::contains(std::uint32_t valueId) const {
    return values_.find(valueId) != values_.end();
}

std::int64_t ToastChunkTable::refCount(std::uint32_t valueId) const {
    return requireValue(valueId).refs;
}

std::uint32_t ToastChunkTable::chunkCount(std::uint32_t valueId) const {
    return requireValue(valueId).chunks;
}

bool ToastChunkTable::hasChunk(std::uint32_t valueId,
                               std::uint32_t chunkSeq) const {
    return chunks_.find(chunkKey(valueId, chunkSeq)) != chunks_.end();
}

std::size_t ToastChunkTable::valueCount() const { return values_.size(); }

std::size_t ToastChunkTable::chunkRowCount() const { return chunks_.size(); }

Bytes ToastChunkTable::readExtAll(const ToastPointer& pointer) const {
    return readExtRange(pointer, 0, pointer.extSize);
}

Bytes ToastChunkTable::readExtRange(const ToastPointer& pointer,
                                   std::uint32_t offset,
                                   std::uint32_t length) const {
    requireValue(pointer.valueId);

    const std::uint64_t end =
        static_cast<std::uint64_t>(offset) + static_cast<std::uint64_t>(length);
    if (end > static_cast<std::uint64_t>(pointer.extSize)) {
        throw ToastError(ErrorCode::OutOfRange,
                         "TOAST range [" + std::to_string(offset) + ", " +
                             std::to_string(offset + length) +
                             ") exceeds ext_size " +
                             std::to_string(pointer.extSize));
    }
    if (length == 0u) {
        return Bytes{};
    }

    const std::uint32_t chunkSize = maxChunkSize_;
    const std::uint32_t firstSeq = offset / chunkSize;
    const std::uint32_t lastSeq =
        static_cast<std::uint32_t>((end - 1u) / static_cast<std::uint64_t>(chunkSize));
    const std::uint32_t startInChunk = offset % chunkSize;

    Bytes result;
    result.reserve(length);

    for (std::uint32_t seq = firstSeq; seq <= lastSeq; ++seq) {
        const auto chunkIt = chunks_.find(chunkKey(pointer.valueId, seq));
        if (chunkIt == chunks_.end()) {
            throw ToastError(ErrorCode::CorruptData,
                             "TOAST missing chunk (chunk_id=" +
                                 std::to_string(pointer.valueId) +
                                 ", chunk_seq=" + std::to_string(seq) + ")");
        }
        const Bytes& chunk = chunkIt->second;
        ++chunkLoads_;

        const std::uint32_t begin = (seq == firstSeq) ? startInChunk : 0u;
        std::uint32_t endOffset;
        if (seq == lastSeq) {
            endOffset = static_cast<std::uint32_t>(
                end - static_cast<std::uint64_t>(seq) *
                          static_cast<std::uint64_t>(chunkSize));
        } else {
            endOffset = checkedU32(chunk.size());
        }

        if (begin > endOffset || endOffset > chunk.size()) {
            throw ToastError(ErrorCode::CorruptData,
                             "TOAST chunk slice bounds inconsistent");
        }
        result.insert(result.end(), chunk.begin() + static_cast<std::ptrdiff_t>(begin),
                       chunk.begin() + static_cast<std::ptrdiff_t>(endOffset));
    }

    if (result.size() != static_cast<std::size_t>(length)) {
        throw ToastError(ErrorCode::CorruptData,
                         "TOAST range reassembly length mismatch");
    }
    return result;
}

Bytes ToastChunkTable::readLogical(const ToastPointer& pointer) const {
    Bytes ext = readExtAll(pointer);
    if (pointer.algo == CompressionAlgo::None) {
        if (ext.size() != static_cast<std::size_t>(pointer.rawSize)) {
            throw ToastError(ErrorCode::CorruptData,
                             "TOAST raw value size mismatch");
        }
        return ext;
    }
    return pglz::decompress(ext, static_cast<std::size_t>(pointer.rawSize));
}

}  // namespace toast
