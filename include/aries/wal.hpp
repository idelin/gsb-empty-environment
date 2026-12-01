#pragma once

#include "aries/crash.hpp"
#include "aries/log_record.hpp"
#include "aries/types.hpp"

#include <cstdint>
#include <string>
#include <vector>

namespace aries {

// Sequential, framed, CRC-protected write-ahead log.
//
// Each append assigns the next monotonically increasing LSN, serializes the
// record, writes one frame and (unless fsync is disabled) forces it to disk.
// Frames are self-delimiting; a torn or corrupt tail stops the scan, which
// models a crash mid-append.
class Wal {
public:
    Wal(std::string path, bool fsync, CrashController* crash);
    ~Wal();

    Wal(const Wal&) = delete;
    Wal& operator=(const Wal&) = delete;
    Wal(Wal&& other) noexcept;
    Wal& operator=(Wal&& other) noexcept;

    // Assigns record.lsn, appends the frame durably and returns the LSN.
    Lsn append(LogRecord& record);

    // All records loaded at open plus every record appended by this instance,
    // in LSN order.
    const std::vector<LogRecord>& records() const noexcept {
        return records_;
    }

    const LogRecord* find(Lsn lsn) const;

    Lsn nextLsn() const noexcept { return next_lsn_; }
    const std::string& path() const noexcept { return path_; }
    void sync();

private:
    void openExisting();
    void writeFrame(const std::vector<uint8_t>& frame);

    std::string path_;
    bool fsync_;
    CrashController* crash_;
    int fd_ = -1;
    Lsn next_lsn_ = kFirstLsn;
    std::vector<LogRecord> records_;
};

// Scans a WAL file from disk, returning every complete, valid record.
std::vector<LogRecord> scanWalFile(const std::string& path);

// Builds a frame for a serialized record body.
std::vector<uint8_t> buildWalFrame(const std::vector<uint8_t>& payload);

}  // namespace aries
