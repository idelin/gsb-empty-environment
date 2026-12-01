#pragma once

#include "aries/types.hpp"

#include <cstdint>
#include <optional>
#include <string>
#include <vector>

namespace aries {

enum class LogType : uint8_t {
    Update = 0,
    Commit = 1,
    Abort = 2,
    End = 3,
    Clr = 4,
    BeginCheckpoint = 5,
    EndCheckpoint = 6,
};

const char* logTypeName(LogType type);

struct DptEntry {
    PageId page_id = 0;
    Lsn rec_lsn = 0;
};

struct AttEntry {
    TxId tx_id = 0;
    Lsn last_lsn = 0;
    Lsn undo_next_lsn = 0;
    uint8_t status = 0;  // 0 = active, 1 = committed, 2 = aborting
};

// One sequential WAL record.
//
// UPDATE:  before/after hold the slot images before/after the mutation.
// CLR:     `before` holds the image to restore (the compensated UPDATE's
//          before image; nullopt means the slot did not exist and must be
//          tombstoned); `undo_next_lsn` is the previous record LSN of the
//          compensated UPDATE in the transaction chain; `compensated_lsn`
//          identifies that UPDATE.
// END_CHECKPOINT: begin_checkpoint_lsn links the matching BEGIN record and
//          dpt/att are the fuzzy checkpoint tables.
struct LogRecord {
    Lsn lsn = kInvalidLsn;
    LogType type = LogType::Update;
    TxId txid = 0;
    Lsn prev_lsn = 0;

    PageId page_id = 0;
    SlotId slot_id = 0;

    Lsn undo_next_lsn = 0;
    Lsn compensated_lsn = 0;

    std::optional<SlotImage> before;
    std::optional<SlotImage> after;

    Lsn begin_checkpoint_lsn = 0;
    std::vector<DptEntry> dpt;
    std::vector<AttEntry> att;
};

uint32_t crc32Ieee(const uint8_t* data, size_t length);
uint32_t crc32Ieee(const std::vector<uint8_t>& data);

// Serializes a record body (the frame header is added by the WAL).
std::vector<uint8_t> serializeLogRecord(const LogRecord& record);

// Parses a record body. Returns nullopt on any truncation / inconsistency.
std::optional<LogRecord> deserializeLogRecord(const uint8_t* data,
                                              size_t length);
std::optional<LogRecord> deserializeLogRecord(
    const std::vector<uint8_t>& data);

// Frame constants for the sequential WAL file.
constexpr uint32_t kWalFrameMagic = 0x314C5241U;  // bytes 'A','R','L','1'
constexpr size_t kWalFrameHeaderSize = 12;         // magic + length + crc

}  // namespace aries
