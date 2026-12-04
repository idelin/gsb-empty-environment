#ifndef TOAST_ENGINE_H
#define TOAST_ENGINE_H

#include "toast/chunk_store.h"

#include <cstdint>
#include <vector>

namespace toast {

// Logical input for one table column of a row.
struct ColumnInput {
    StorageStrategy strategy = StorageStrategy::Extended;
    Bytes data;  // Logical (uncompressed) column value.

    // Update path only: when true, the corresponding column of the previous
    // row version is reused verbatim. An already-external large field keeps
    // its value_id and no new chunks are written; the store gains one extra
    // reference owned by the new row.
    bool unchanged = false;
};

// Encoded column stored inside an EncodedRow (the tuple image the embedding
// engine places on its heap page).
struct EncodedColumn {
    StorageStrategy strategy = StorageStrategy::Extended;
    ColumnKind kind = ColumnKind::InlineRaw;

    // InlineRaw:      inlineBytes is the raw payload.
    // InlineCompressed: inlineBytes is a compressed envelope
    //                  ([algo][raw_size u32][pglz stream]).
    // External:        inlineBytes is empty; pointer describes the TOAST value.
    Bytes inlineBytes;
    CompressionAlgo inlineAlgo = CompressionAlgo::None;
    ToastPointer pointer;

    std::uint32_t rawSize = 0;  // Logical value length.

    // Footprint of this column in the tuple image under TOAST accounting:
    // an external column costs exactly the 18-byte pointer; inline columns
    // cost their encoded byte length (including the compression envelope).
    std::size_t storedSize() const noexcept {
        if (kind == ColumnKind::External) {
            return ToastPointer::WIRE_SIZE;
        }
        return inlineBytes.size();
    }
};

// Result of encoding one row. Owns, via the ToastChunkTable reference counts,
// every external pointer it contains. Call ToastEngine::deleteRow when the
// row version is dropped (or use RowGuard).
struct EncodedRow {
    std::vector<EncodedColumn> columns;
    EncodeStatus status = EncodeStatus::Ok;
    bool released = false;

    std::uint64_t storedSize() const noexcept;
};

// High-level TOAST engine: runs the multi-column greedy slimming schedule,
// writes chunks to the attached TOAST relation, resolves pointers and serves
// full / range reads.
class ToastEngine {
public:
    explicit ToastEngine(ToastConfig config = ToastConfig{});

    const ToastConfig& config() const noexcept { return config_; }
    ToastChunkTable& toastTable() noexcept { return table_; }
    const ToastChunkTable& toastTable() const noexcept { return table_; }

    // Encode a fresh row. Runs the schedule only when the summed stored size
    // exceeds config.tupleThreshold.
    EncodedRow encodeRow(const std::vector<ColumnInput>& columns);

    // Encode a new row version derived from `oldRow`. Columns with
    // ColumnInput::unchanged set are copied verbatim (external pointers are
    // retained, i.e. shared by reference count). When detectUnchanged is
    // true, columns whose new raw bytes equal the old logical value are also
    // reused automatically (content-based change detection).
    //
    // The old row is NOT released by this call; the caller owns both row
    // versions and must delete each one exactly once.
    EncodedRow updateRow(const EncodedRow& oldRow,
                         const std::vector<ColumnInput>& newColumns,
                         bool detectUnchanged = false);

    // Resolve one encoded column to its logical raw bytes (decompressing
    // inline envelopes or TOAST chunks as needed).
    Bytes readColumn(const EncodedColumn& column) const;

    // Read logical bytes [offset, offset + length). For uncompressed
    // EXTERNAL values this touches only the covering chunks (O(1) chunk
    // localization). Inline raw columns are sliced directly; compressed
    // values are fully decoded first because they are not random-access.
    // Throws ToastError(OutOfRange) when the interval is invalid.
    Bytes readSubstring(const EncodedColumn& column, std::uint32_t offset,
                        std::uint32_t length) const;

    // Release all external references held by the row. Idempotent: a second
    // call on the same row is a no-op.
    void deleteRow(EncodedRow& row);

    static Bytes bytesFromString(const std::string& text);
    static std::string stringFromBytes(const Bytes& bytes);

private:
    bool sameLogicalValue(const EncodedColumn& oldColumn,
                          const Bytes& candidate) const;

    ToastConfig config_;
    ToastChunkTable table_;
};

// RAII owner for an EncodedRow: releases its TOAST references on scope exit.
// The engine and row must outlive the guard.
class RowGuard {
public:
    RowGuard(ToastEngine& engine, EncodedRow& row) noexcept
        : engine_(engine), row_(row) {}
    ~RowGuard() { engine_.deleteRow(row_); }

    RowGuard(const RowGuard&) = delete;
    RowGuard& operator=(const RowGuard&) = delete;

private:
    ToastEngine& engine_;
    EncodedRow& row_;
};

}  // namespace toast

#endif  // TOAST_ENGINE_H
