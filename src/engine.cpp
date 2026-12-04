#include "toast/engine.h"

#include "toast/pglz.h"

#include <algorithm>
#include <cstdint>
#include <string>
#include <utility>
#include <vector>

namespace toast {

namespace {

// Mutable scheduling state for one column while a row is being planned.
struct WorkColumn {
    StorageStrategy strategy = StorageStrategy::Extended;
    Bytes raw;
    std::uint32_t rawSize = 0;

    // Update-reuse columns are frozen at their previous encoded form and
    // contribute their stored size but never participate in scheduling.
    bool frozen = false;
    EncodedColumn frozenColumn;

    bool compressTried = false;
    bool compressed = false;
    CompressionAlgo algo = CompressionAlgo::None;
    Bytes compressedPayload;
    Bytes stored;  // Current inline footprint (raw bytes or envelope).
    bool external = false;
    ToastPointer pointer;
};

std::uint64_t workStoredSize(const WorkColumn& work) {
    if (work.frozen) {
        return static_cast<std::uint64_t>(work.frozenColumn.storedSize());
    }
    if (work.external) {
        return static_cast<std::uint64_t>(ToastPointer::WIRE_SIZE);
    }
    return static_cast<std::uint64_t>(work.stored.size());
}

EncodedColumn materializeColumn(const WorkColumn& work) {
    EncodedColumn column;
    column.strategy = work.strategy;
    column.rawSize = work.rawSize;

    if (work.external) {
        column.kind = ColumnKind::External;
        column.pointer = work.pointer;
    } else if (work.compressed) {
        column.kind = ColumnKind::InlineCompressed;
        column.inlineAlgo = CompressionAlgo::Pglz;
        column.inlineBytes = work.stored;
    } else {
        column.kind = ColumnKind::InlineRaw;
        column.inlineAlgo = CompressionAlgo::None;
        column.inlineBytes = work.stored;
    }
    return column;
}

Bytes sliceBytes(const Bytes& logical, std::uint32_t offset,
                 std::uint32_t length) {
    const std::uint64_t end =
        static_cast<std::uint64_t>(offset) + static_cast<std::uint64_t>(length);
    if (end > static_cast<std::uint64_t>(logical.size())) {
        throw ToastError(ErrorCode::OutOfRange,
                         "substring [" + std::to_string(offset) + ", " +
                             std::to_string(offset + length) +
                             ") exceeds value size " +
                             std::to_string(logical.size()));
    }
    const auto begin = logical.begin() + static_cast<std::ptrdiff_t>(offset);
    const auto finish =
        logical.begin() + static_cast<std::ptrdiff_t>(offset + length);
    return Bytes(begin, finish);
}

void externalizeColumn(ToastChunkTable& table, WorkColumn& column) {
    if (column.compressed) {
        column.pointer = table.insertExternal(
            std::move(column.compressedPayload), CompressionAlgo::Pglz,
            column.rawSize);
    } else {
        column.pointer =
            table.insertExternal(column.raw, CompressionAlgo::None,
                                column.rawSize);
    }
    column.external = true;
    column.stored.clear();
}

// Core greedy schedule. See the library README for the strategy semantics.
EncodedRow planRow(const ToastConfig& config, ToastChunkTable& table,
                   std::vector<WorkColumn> work) {
    EncodedRow row;
    row.columns.resize(work.size());

    auto totalSize = [&work]() -> std::uint64_t {
        std::uint64_t total = 0;
        for (const WorkColumn& column : work) {
            total += workStoredSize(column);
        }
        return total;
    };

    // No TOAST trigger: every mutable column stays raw inline, regardless of
    // its strategy's compression permission.
    if (totalSize() <= static_cast<std::uint64_t>(config.tupleThreshold)) {
        for (std::size_t i = 0; i < work.size(); ++i) {
            row.columns[i] = work[i].frozen ? work[i].frozenColumn
                                            : materializeColumn(work[i]);
        }
        row.status = EncodeStatus::Ok;
        return row;
    }

    // Phase 1: inline compression sweep. EXTENDED and MAIN are eligible;
    // EXTERNAL forbids compression and PLAIN forbids both. Columns are tried
    // largest-first so the greedy order is visible and deterministic.
    std::vector<std::size_t> compressionOrder;
    compressionOrder.reserve(work.size());
    for (std::size_t i = 0; i < work.size(); ++i) {
        const WorkColumn& column = work[i];
        if (!column.frozen &&
            (column.strategy == StorageStrategy::Extended ||
             column.strategy == StorageStrategy::Main)) {
            compressionOrder.push_back(i);
        }
    }
    std::sort(compressionOrder.begin(), compressionOrder.end(),
              [&work](std::size_t lhs, std::size_t rhs) {
                  const std::size_t lhsSize = work[lhs].raw.size();
                  const std::size_t rhsSize = work[rhs].raw.size();
                  if (lhsSize != rhsSize) {
                      return lhsSize > rhsSize;
                  }
                  return lhs < rhs;
              });

    for (std::size_t index : compressionOrder) {
        WorkColumn& column = work[index];
        column.compressTried = true;
        if (column.raw.empty()) {
            continue;
        }

        Bytes stream = pglz::compress(column.raw);
        if (pglz::meetsMinGain(column.raw.size(), stream.size(),
                               config.minCompressionGain)) {
            column.compressed = true;
            column.algo = CompressionAlgo::Pglz;
            column.compressedPayload = std::move(stream);
            column.stored = wrapCompressedEnvelope(
                CompressionAlgo::Pglz, column.rawSize,
                column.compressedPayload);
        } else {
            // Insufficient savings: abandon compression and keep the raw
            // payload (it may still be externalized uncompressed later).
            column.compressed = false;
            column.algo = CompressionAlgo::None;
            column.stored = column.raw;
        }
    }

    // Phase 2: greedy out-of-line slimming. Each iteration externalizes the
    // largest currently-stored eligible column. EXTENDED/EXTERNAL are first
    // class candidates; MAIN is only touched after every other strategy has
    // been processed and the row is still above TOAST_TUPLE_TARGET.
    while (totalSize() > static_cast<std::uint64_t>(config.tupleTarget)) {
        std::size_t best = static_cast<std::size_t>(-1);

        for (std::size_t i = 0; i < work.size(); ++i) {
            const WorkColumn& column = work[i];
            if (column.frozen || column.external) {
                continue;
            }
            if (column.strategy != StorageStrategy::Extended &&
                column.strategy != StorageStrategy::External) {
                continue;
            }
            if (workStoredSize(column) == 0u) {
                continue;
            }
            if (best == static_cast<std::size_t>(-1) ||
                workStoredSize(column) > workStoredSize(work[best])) {
                best = i;
            }
        }

        if (best == static_cast<std::size_t>(-1)) {
            for (std::size_t i = 0; i < work.size(); ++i) {
                const WorkColumn& column = work[i];
                if (column.frozen || column.external) {
                    continue;
                }
                if (column.strategy != StorageStrategy::Main) {
                    continue;
                }
                if (workStoredSize(column) == 0u) {
                    continue;
                }
                if (best == static_cast<std::size_t>(-1) ||
                    workStoredSize(column) > workStoredSize(work[best])) {
                    best = i;
                }
            }
        }

        if (best == static_cast<std::size_t>(-1)) {
            break;  // Nothing further can be reduced (typically PLAIN bulk).
        }
        externalizeColumn(table, work[best]);
    }

    row.status = (totalSize() <= static_cast<std::uint64_t>(config.tupleTarget))
                     ? EncodeStatus::Ok
                     : EncodeStatus::ResidualOversized;

    for (std::size_t i = 0; i < work.size(); ++i) {
        row.columns[i] = work[i].frozen ? work[i].frozenColumn
                                        : materializeColumn(work[i]);
    }
    return row;
}

}  // namespace

std::uint64_t EncodedRow::storedSize() const noexcept {
    std::uint64_t total = 0;
    for (const EncodedColumn& column : columns) {
        total += static_cast<std::uint64_t>(column.storedSize());
    }
    return total;
}

ToastEngine::ToastEngine(ToastConfig config)
    : config_(config),
      table_(config.toastRelId, config.maxChunkSize) {
    config_.validate();
}

EncodedRow ToastEngine::encodeRow(const std::vector<ColumnInput>& columns) {
    config_.validate();

    std::vector<WorkColumn> work;
    work.reserve(columns.size());
    for (const ColumnInput& input : columns) {
        WorkColumn column;
        column.strategy = input.strategy;
        column.raw = input.data;
        column.rawSize = checkedU32(column.raw.size());
        column.stored = column.raw;
        work.push_back(std::move(column));
    }
    return planRow(config_, table_, std::move(work));
}

EncodedRow ToastEngine::updateRow(const EncodedRow& oldRow,
                                 const std::vector<ColumnInput>& newColumns,
                                 bool detectUnchanged) {
    config_.validate();
    if (oldRow.released) {
        throw ToastError(ErrorCode::InvalidArgument,
                         "updateRow: old row version has already been deleted");
    }
    if (newColumns.size() != oldRow.columns.size()) {
        throw ToastError(ErrorCode::InvalidArgument,
                         "updateRow: column count does not match old row");
    }

    std::vector<WorkColumn> work;
    work.reserve(newColumns.size());
    for (std::size_t i = 0; i < newColumns.size(); ++i) {
        const ColumnInput& input = newColumns[i];
        const EncodedColumn& oldColumn = oldRow.columns[i];

        bool reuse = input.unchanged;
        if (!reuse && detectUnchanged) {
            reuse = sameLogicalValue(oldColumn, input.data);
        }

        if (reuse) {
            // The new row owns an additional reference to the shared value.
            if (oldColumn.kind == ColumnKind::External) {
                table_.retain(oldColumn.pointer.valueId);
            }
            WorkColumn frozen;
            frozen.frozen = true;
            frozen.strategy = oldColumn.strategy;
            frozen.frozenColumn = oldColumn;
            work.push_back(std::move(frozen));
        } else {
            WorkColumn column;
            column.strategy = input.strategy;
            column.raw = input.data;
            column.rawSize = checkedU32(column.raw.size());
            column.stored = column.raw;
            work.push_back(std::move(column));
        }
    }
    return planRow(config_, table_, std::move(work));
}

Bytes ToastEngine::readColumn(const EncodedColumn& column) const {
    switch (column.kind) {
        case ColumnKind::InlineRaw:
            return column.inlineBytes;

        case ColumnKind::InlineCompressed: {
            CompressionAlgo algo = CompressionAlgo::None;
            std::uint32_t rawSize = 0;
            ByteView payload;
            unwrapCompressedEnvelope(ByteView(column.inlineBytes), algo, rawSize,
                                     payload);
            if (algo != CompressionAlgo::Pglz) {
                throw ToastError(ErrorCode::CorruptData,
                                 "inline column carries an unsupported algorithm");
            }
            return pglz::decompress(payload.data(), payload.size(),
                                    static_cast<std::size_t>(rawSize));
        }

        case ColumnKind::External:
            return table_.readLogical(column.pointer);
    }
    throw ToastError(ErrorCode::Internal, "readColumn: unknown column kind");
}

Bytes ToastEngine::readSubstring(const EncodedColumn& column,
                                 std::uint32_t offset,
                                 std::uint32_t length) const {
    // Fast path: uncompressed external values support true chunk-local
    // range reads; only covering chunks are loaded.
    if (column.kind == ColumnKind::External &&
        column.pointer.algo == CompressionAlgo::None) {
        return table_.readExtRange(column.pointer, offset, length);
    }
    if (column.kind == ColumnKind::InlineRaw) {
        return sliceBytes(column.inlineBytes, offset, length);
    }
    // Compressed representations are not random-access; decode fully and
    // slice (the chunk-local O(1) path is the EXTERNAL raw case).
    return sliceBytes(readColumn(column), offset, length);
}

void ToastEngine::deleteRow(EncodedRow& row) {
    if (row.released) {
        return;
    }
    for (EncodedColumn& column : row.columns) {
        if (column.kind == ColumnKind::External) {
            table_.release(column.pointer.valueId);
        }
    }
    row.released = true;
}

Bytes ToastEngine::bytesFromString(const std::string& text) {
    return Bytes(text.begin(), text.end());
}

std::string ToastEngine::stringFromBytes(const Bytes& bytes) {
    return std::string(bytes.begin(), bytes.end());
}

bool ToastEngine::sameLogicalValue(const EncodedColumn& oldColumn,
                                   const Bytes& candidate) const {
    return readColumn(oldColumn) == candidate;
}

}  // namespace toast
