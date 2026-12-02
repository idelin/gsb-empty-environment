#include "raid5/journal.hpp"

#include <cstring>

namespace raid5 {

namespace journal_codec {

namespace {

constexpr char kMagic[8] = {'R', 'A', 'I', 'D', '5', 'J', 'N', 'L'};
constexpr uint32_t kVersion = 1;
constexpr uint32_t kFrameRecord = 1;
constexpr uint32_t kFrameCheckpoint = 2;
constexpr std::size_t kHeaderSize = 32;

class ByteWriter {
public:
    void write_u8(uint8_t value) { output_.push_back(value); }

    void write_u32(uint32_t value) {
        output_.push_back(static_cast<uint8_t>(value & 0xFFU));
        output_.push_back(static_cast<uint8_t>((value >> 8) & 0xFFU));
        output_.push_back(static_cast<uint8_t>((value >> 16) & 0xFFU));
        output_.push_back(static_cast<uint8_t>((value >> 24) & 0xFFU));
    }

    void write_u64(uint64_t value) {
        for (int shift = 0; shift < 64; shift += 8) {
            output_.push_back(static_cast<uint8_t>((value >> shift) & 0xFFULL));
        }
    }

    void write_bytes(const uint8_t* data, std::size_t size) {
        output_.insert(output_.end(), data, data + size);
    }

    const std::vector<uint8_t>& data() const { return output_; }
    std::vector<uint8_t>& take() { return output_; }

private:
    std::vector<uint8_t> output_;
};

class ByteReader {
public:
    ByteReader(const uint8_t* data, std::size_t size)
        : data_(data), size_(size) {}

    bool read_u8(uint8_t& value) {
        if (position_ + 1 > size_) {
            ok_ = false;
            return false;
        }
        value = data_[position_++];
        return true;
    }

    bool read_u32(uint32_t& value) {
        if (position_ + 4 > size_) {
            ok_ = false;
            return false;
        }
        value = static_cast<uint32_t>(data_[position_]) |
                (static_cast<uint32_t>(data_[position_ + 1]) << 8) |
                (static_cast<uint32_t>(data_[position_ + 2]) << 16) |
                (static_cast<uint32_t>(data_[position_ + 3]) << 24);
        position_ += 4;
        return true;
    }

    bool read_u64(uint64_t& value) {
        if (position_ + 8 > size_) {
            ok_ = false;
            return false;
        }
        value = 0;
        for (int i = 0; i < 8; ++i) {
            value |= static_cast<uint64_t>(data_[position_ + i]) << (8 * i);
        }
        position_ += 8;
        return true;
    }

    bool read_bytes(std::size_t size, Bytes& output) {
        if (position_ + size > size_) {
            ok_ = false;
            return false;
        }
        output.assign(data_ + position_, data_ + position_ + size);
        position_ += size;
        return true;
    }

    bool ok() const { return ok_; }
    std::size_t remaining() const { return size_ - position_; }

private:
    const uint8_t* data_;
    std::size_t size_;
    std::size_t position_ = 0;
    bool ok_ = true;
};

void write_frame_header(ByteWriter& frame, uint32_t type, uint64_t sequence,
                        uint32_t payload_size, uint32_t payload_crc) {
    frame.write_bytes(reinterpret_cast<const uint8_t*>(kMagic), sizeof(kMagic));
    frame.write_u32(kVersion);
    frame.write_u32(type);
    frame.write_u64(sequence);
    frame.write_u32(payload_size);
    frame.write_u32(payload_crc);
}

uint32_t read_u32_le(const uint8_t* pointer) {
    return static_cast<uint32_t>(pointer[0]) |
           (static_cast<uint32_t>(pointer[1]) << 8) |
           (static_cast<uint32_t>(pointer[2]) << 16) |
           (static_cast<uint32_t>(pointer[3]) << 24);
}

uint64_t read_u64_le(const uint8_t* pointer) {
    uint64_t value = 0;
    for (int i = 0; i < 8; ++i) {
        value |= static_cast<uint64_t>(pointer[i]) << (8 * i);
    }
    return value;
}

}  // namespace

std::vector<uint8_t> encode_record_frame(const JournalRecord& record) {
    ByteWriter payload;
    payload.write_u64(record.stripe);
    payload.write_u32(record.strategy);
    payload.write_u32(record.block_size);
    payload.write_u32(record.data_members);
    payload.write_u32(record.member_count);
    payload.write_u32(record.parity_digest);
    payload.write_u32(static_cast<uint32_t>(record.writes.size()));

    for (const JournalWrite& write : record.writes) {
        payload.write_u32(write.member);
        payload.write_u64(write.lba);
        payload.write_u8(static_cast<uint8_t>(write.kind));
        payload.write_u32(static_cast<uint32_t>(write.old_image.size()));
        payload.write_bytes(write.old_image.data(), write.old_image.size());
        payload.write_u32(static_cast<uint32_t>(write.new_image.size()));
        payload.write_bytes(write.new_image.data(), write.new_image.size());
    }

    const std::vector<uint8_t>& payload_bytes = payload.data();
    ByteWriter frame;
    write_frame_header(frame, kFrameRecord, record.seq,
                       static_cast<uint32_t>(payload_bytes.size()),
                       crc32(payload_bytes));
    frame.write_bytes(payload_bytes.data(), payload_bytes.size());
    return frame.take();
}

std::vector<uint8_t> encode_checkpoint_frame(uint64_t sequence) {
    ByteWriter payload;
    payload.write_u64(sequence);
    ByteWriter frame;
    const std::vector<uint8_t>& payload_bytes = payload.data();
    write_frame_header(frame, kFrameCheckpoint, sequence,
                       static_cast<uint32_t>(payload_bytes.size()),
                       crc32(payload_bytes));
    frame.write_bytes(payload_bytes.data(), payload_bytes.size());
    return frame.take();
}

JournalRecovery decode_log(const std::vector<uint8_t>& log) {
    JournalRecovery recovery;
    std::size_t offset = 0;

    while (offset < log.size()) {
        if (log.size() - offset < kHeaderSize) {
            recovery.ignored_tail_bytes += log.size() - offset;
            break;
        }

        const uint8_t* header = log.data() + offset;
        if (std::memcmp(header, kMagic, sizeof(kMagic)) != 0) {
            recovery.corrupt_frame = true;
            recovery.ignored_tail_bytes += log.size() - offset;
            break;
        }

        const uint32_t version = read_u32_le(header + 8);
        const uint32_t type = read_u32_le(header + 12);
        const uint64_t sequence = read_u64_le(header + 16);
        const uint32_t payload_size = read_u32_le(header + 24);
        const uint32_t payload_crc = read_u32_le(header + 28);

        if (version != kVersion || payload_size > log.size() - offset - kHeaderSize) {
            recovery.ignored_tail_bytes += log.size() - offset;
            break;
        }

        const uint8_t* payload = header + kHeaderSize;
        if (crc32(payload, payload_size) != payload_crc) {
            recovery.corrupt_frame = true;
            recovery.ignored_tail_bytes += log.size() - offset;
            break;
        }

        ByteReader reader(payload, payload_size);
        if (type == kFrameRecord) {
            JournalRecord record;
            record.seq = sequence;
            if (!reader.read_u64(record.stripe) ||
                !reader.read_u32(record.strategy) ||
                !reader.read_u32(record.block_size) ||
                !reader.read_u32(record.data_members) ||
                !reader.read_u32(record.member_count) ||
                !reader.read_u32(record.parity_digest)) {
                recovery.corrupt_frame = true;
                break;
            }

            uint32_t write_count = 0;
            if (!reader.read_u32(write_count) || write_count > 1024) {
                recovery.corrupt_frame = true;
                break;
            }

            record.writes.reserve(write_count);
            for (uint32_t i = 0; i < write_count; ++i) {
                JournalWrite write;
                uint8_t kind = 0;
                uint32_t old_size = 0;
                uint32_t new_size = 0;
                if (!reader.read_u32(write.member) ||
                    !reader.read_u64(write.lba) ||
                    !reader.read_u8(kind) ||
                    !reader.read_u32(old_size) ||
                    !reader.read_bytes(old_size, write.old_image) ||
                    !reader.read_u32(new_size) ||
                    !reader.read_bytes(new_size, write.new_image)) {
                    recovery.corrupt_frame = true;
                    break;
                }
                write.kind = static_cast<JournalWriteKind>(kind);
                record.writes.push_back(std::move(write));
            }

            if (recovery.corrupt_frame || !reader.ok() || reader.remaining() != 0) {
                recovery.corrupt_frame = true;
                break;
            }
            recovery.records.push_back(std::move(record));
            ++recovery.valid_frames;
        } else if (type == kFrameCheckpoint) {
            uint64_t checkpoint_sequence = 0;
            if (!reader.read_u64(checkpoint_sequence) || !reader.ok() ||
                reader.remaining() != 0) {
                recovery.corrupt_frame = true;
                break;
            }
            recovery.checkpoint_seq =
                std::max(recovery.checkpoint_seq, checkpoint_sequence);
            ++recovery.valid_frames;
        } else {
            recovery.corrupt_frame = true;
            break;
        }

        offset += kHeaderSize + payload_size;
    }

    recovery.valid_log_bytes = offset;
    return recovery;
}

}  // namespace journal_codec

uint64_t MemoryJournal::append_record(JournalRecord record, CrashInjector* crash) {
    CrashInjector* injector = active_crash(crash);
    std::lock_guard<std::mutex> lock(mutex_);

    record.seq = next_seq_++;
    std::vector<uint8_t> frame = journal_codec::encode_record_frame(record);

    std::size_t prefix = 0;
    if (injector != nullptr &&
        injector->partial_prefix(CrashPoint::JournalAppendPartial, frame.size(), prefix)) {
        log_.insert(log_.end(), frame.begin(), frame.begin() + static_cast<std::ptrdiff_t>(prefix));
        injector->raise(CrashPoint::JournalAppendPartial, record.seq, prefix, frame.size());
    }

    log_.insert(log_.end(), frame.begin(), frame.end());
    if (injector != nullptr) {
        injector->hit(CrashPoint::JournalAppendCommitted, record.seq);
    }
    return record.seq;
}

JournalRecovery MemoryJournal::scan() const {
    std::lock_guard<std::mutex> lock(mutex_);
    JournalRecovery recovery = journal_codec::decode_log(log_);
    recovery.checkpoint_seq = std::max(recovery.checkpoint_seq, checkpoint_seq_);

    std::vector<JournalRecord> pending;
    pending.reserve(recovery.records.size());
    for (JournalRecord& record : recovery.records) {
        if (record.seq > recovery.checkpoint_seq) {
            pending.push_back(std::move(record));
        }
    }
    recovery.records = std::move(pending);
    return recovery;
}

void MemoryJournal::repair() {
    std::lock_guard<std::mutex> lock(mutex_);
    const JournalRecovery recovery = journal_codec::decode_log(log_);
    if (recovery.valid_log_bytes < log_.size()) {
        log_.resize(recovery.valid_log_bytes);
    }
}

void MemoryJournal::checkpoint(uint64_t sequence, CrashInjector* crash) {
    CrashInjector* injector = active_crash(crash);
    std::lock_guard<std::mutex> lock(mutex_);

    if (injector != nullptr) {
        injector->hit(CrashPoint::BeforeCheckpoint, sequence);
    }

    std::vector<uint8_t> frame = journal_codec::encode_checkpoint_frame(sequence);
    std::size_t prefix = 0;
    if (injector != nullptr &&
        injector->partial_prefix(CrashPoint::CheckpointPartial, frame.size(), prefix)) {
        log_.insert(log_.end(), frame.begin(), frame.begin() + static_cast<std::ptrdiff_t>(prefix));
        injector->raise(CrashPoint::CheckpointPartial, sequence, prefix, frame.size());
    }

    log_.insert(log_.end(), frame.begin(), frame.end());
    checkpoint_seq_ = std::max(checkpoint_seq_, sequence);

    // The checkpoint is durable. Reclaim all log frames covered by it.
    log_.clear();

    if (injector != nullptr) {
        injector->hit(CrashPoint::CheckpointCommitted, sequence);
    }
}

}  // namespace raid5
