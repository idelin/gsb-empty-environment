#pragma once

#include <cstddef>
#include <cstdint>
#include <mutex>
#include <vector>

#include "raid5/crc32.hpp"
#include "raid5/crash.hpp"
#include "raid5/types.hpp"

namespace raid5 {

enum class JournalWriteKind : uint8_t {
    Data = 0,
    Parity = 1
};

struct JournalWrite {
    uint32_t member = 0;
    uint64_t lba = 0;
    JournalWriteKind kind = JournalWriteKind::Data;
    Bytes old_image;
    Bytes new_image;
};

struct JournalRecord {
    uint64_t seq = 0;
    uint64_t stripe = 0;
    uint32_t strategy = 0;
    uint32_t block_size = 0;
    uint32_t data_members = 0;
    uint32_t member_count = 0;
    uint32_t parity_digest = 0;
    std::vector<JournalWrite> writes;
};

struct JournalRecovery {
    std::vector<JournalRecord> records;
    uint64_t checkpoint_seq = 0;
    std::size_t valid_frames = 0;
    std::size_t ignored_tail_bytes = 0;
    std::size_t valid_log_bytes = 0;
    bool corrupt_frame = false;
};

class IJournal {
public:
    virtual ~IJournal() = default;

    virtual uint64_t append_record(JournalRecord record,
                                   CrashInjector* crash = nullptr) = 0;
    virtual JournalRecovery scan() const = 0;
    virtual void checkpoint(uint64_t sequence, CrashInjector* crash = nullptr) = 0;
    virtual void repair() {}
    virtual void set_crash_injector(CrashInjector*) {}
};

namespace journal_codec {

std::vector<uint8_t> encode_record_frame(const JournalRecord& record);
std::vector<uint8_t> encode_checkpoint_frame(uint64_t sequence);
JournalRecovery decode_log(const std::vector<uint8_t>& log);

}  // namespace journal_codec

class MemoryJournal : public IJournal {
public:
    MemoryJournal() = default;
    explicit MemoryJournal(std::vector<uint8_t> durable_log)
        : log_(std::move(durable_log)) {}

    uint64_t append_record(JournalRecord record,
                           CrashInjector* crash = nullptr) override;
    JournalRecovery scan() const override;
    void checkpoint(uint64_t sequence, CrashInjector* crash = nullptr) override;
    void repair() override;
    void set_crash_injector(CrashInjector* injector) override {
        std::lock_guard<std::mutex> lock(mutex_);
        crash_ = injector;
    }

    const std::vector<uint8_t>& raw_log() const { return log_; }
    uint64_t checkpoint_sequence() const { return checkpoint_seq_; }

private:
    CrashInjector* active_crash(CrashInjector* passed) const {
        return passed != nullptr ? passed : crash_;
    }

    mutable std::mutex mutex_;
    std::vector<uint8_t> log_;
    uint64_t next_seq_ = 1;
    uint64_t checkpoint_seq_ = 0;
    CrashInjector* crash_ = nullptr;
};

}  // namespace raid5
