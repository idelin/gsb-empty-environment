#include "aries/log_record.hpp"

#include <cstring>

namespace aries {

const char* logTypeName(LogType type) {
    switch (type) {
        case LogType::Update:
            return "UPDATE";
        case LogType::Commit:
            return "COMMIT";
        case LogType::Abort:
            return "ABORT";
        case LogType::End:
            return "END";
        case LogType::Clr:
            return "CLR";
        case LogType::BeginCheckpoint:
            return "BEGIN_CHECKPOINT";
        case LogType::EndCheckpoint:
            return "END_CHECKPOINT";
    }
    return "UNKNOWN";
}

uint32_t crc32Ieee(const uint8_t* data, size_t length) {
    static uint32_t table[256];
    static const bool initialized = []() {
        for (uint32_t i = 0; i < 256U; ++i) {
            uint32_t crc = i;
            for (int bit = 0; bit < 8; ++bit) {
                crc = (crc & 1U) != 0 ? (0xEDB88320U ^ (crc >> 1))
                                      : (crc >> 1);
            }
            table[i] = crc;
        }
        return true;
    }();
    (void)initialized;

    uint32_t crc = 0xFFFFFFFFU;
    for (size_t i = 0; i < length; ++i) {
        crc ^= static_cast<uint32_t>(data[i]);
        crc = (crc >> 8) ^ table[crc & 0xFFU];
    }
    return crc ^ 0xFFFFFFFFU;
}

uint32_t crc32Ieee(const std::vector<uint8_t>& data) {
    return crc32Ieee(data.data(), data.size());
}

namespace {

class Writer {
public:
    void u8(uint8_t value) { out_.push_back(value); }
    void u16(uint16_t value) {
        uint8_t buf[2];
        storeLeU16(buf, value);
        bytes(buf, 2);
    }
    void u32(uint32_t value) {
        uint8_t buf[4];
        storeLeU32(buf, value);
        bytes(buf, 4);
    }
    void u64(uint64_t value) {
        uint8_t buf[8];
        storeLeU64(buf, value);
        bytes(buf, 8);
    }
    void bytes(const uint8_t* data, size_t length) {
        out_.insert(out_.end(), data, data + length);
    }
    void byteVector(const std::vector<uint8_t>& data) {
        u32(checkedU32(data.size(), "blob length"));
        bytes(data.data(), data.size());
    }
    void slotImage(const SlotImage& image) {
        u16(image.offset);
        u16(image.length);
        byteVector(image.data);
    }
    const std::vector<uint8_t>& result() const { return out_; }

private:
    std::vector<uint8_t> out_;
};

class Reader {
public:
    Reader(const uint8_t* data, size_t length) : data_(data), length_(length) {}

    bool ok() const { return ok_; }

    uint8_t u8() {
        if (!ensure(1)) return 0;
        return data_[pos_++];
    }
    uint16_t u16() {
        if (!ensure(2)) return 0;
        uint16_t value = loadLeU16(data_ + pos_);
        pos_ += 2;
        return value;
    }
    uint32_t u32() {
        if (!ensure(4)) return 0;
        uint32_t value = loadLeU32(data_ + pos_);
        pos_ += 4;
        return value;
    }
    uint64_t u64() {
        if (!ensure(8)) return 0;
        uint64_t value = loadLeU64(data_ + pos_);
        pos_ += 8;
        return value;
    }
    std::vector<uint8_t> blob() {
        const uint32_t length = u32();
        if (!ok_ || !ensure(length)) return {};
        std::vector<uint8_t> result(data_ + pos_, data_ + pos_ + length);
        pos_ += length;
        return result;
    }
    std::optional<SlotImage> slotImage() {
        SlotImage image;
        image.offset = u16();
        image.length = u16();
        image.data = blob();
        if (!ok_) return std::nullopt;
        if (image.data.size() != static_cast<size_t>(image.length)) {
            ok_ = false;
            return std::nullopt;
        }
        return image;
    }

private:
    bool ensure(size_t count) {
        if (pos_ > length_ || count > length_ - pos_) {
            ok_ = false;
            return false;
        }
        return true;
    }

    const uint8_t* data_;
    size_t length_;
    size_t pos_ = 0;
    bool ok_ = true;
};

}  // namespace

std::vector<uint8_t> serializeLogRecord(const LogRecord& r) {
    Writer w;
    w.u8(static_cast<uint8_t>(r.type));
    w.u64(r.lsn);
    w.u64(r.txid);
    w.u64(r.prev_lsn);
    w.u32(r.page_id);
    w.u32(r.slot_id);
    w.u64(r.undo_next_lsn);
    w.u64(r.compensated_lsn);

    w.u8(r.before.has_value() ? 1 : 0);
    if (r.before.has_value()) w.slotImage(*r.before);
    w.u8(r.after.has_value() ? 1 : 0);
    if (r.after.has_value()) w.slotImage(*r.after);

    w.u64(r.begin_checkpoint_lsn);

    w.u32(checkedU32(r.dpt.size(), "DPT size"));
    for (const DptEntry& e : r.dpt) {
        w.u32(e.page_id);
        w.u64(e.rec_lsn);
    }

    w.u32(checkedU32(r.att.size(), "ATT size"));
    for (const AttEntry& e : r.att) {
        w.u64(e.tx_id);
        w.u64(e.last_lsn);
        w.u64(e.undo_next_lsn);
        w.u8(e.status);
    }
    return w.result();
}

#if defined(__GNUC__)
// GCC 15 emits a spurious -Wmaybe-uninitialized diagnostic while inlining the
// destructors of the optional<SlotImage> members across the early nullopt
// returns; the optionals are default-constructed empty. Suppress only for the
// parser definition below.
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wmaybe-uninitialized"
#endif
std::optional<LogRecord> deserializeLogRecord(const uint8_t* data,
                                              size_t length) {
    Reader r(data, length);
    LogRecord record;
    const uint8_t type_byte = r.u8();
    if (!r.ok()) return std::nullopt;
    if (type_byte > static_cast<uint8_t>(LogType::EndCheckpoint)) {
        return std::nullopt;
    }
    record.type = static_cast<LogType>(type_byte);
    record.lsn = r.u64();
    record.txid = r.u64();
    record.prev_lsn = r.u64();
    record.page_id = r.u32();
    record.slot_id = r.u32();
    record.undo_next_lsn = r.u64();
    record.compensated_lsn = r.u64();

    const uint8_t has_before = r.u8();
    if (!r.ok()) return std::nullopt;
    if (has_before != 0) {
        auto image = r.slotImage();
        if (!image.has_value()) return std::nullopt;
        record.before = std::move(*image);
    }
    const uint8_t has_after = r.u8();
    if (!r.ok()) return std::nullopt;
    if (has_after != 0) {
        auto image = r.slotImage();
        if (!image.has_value()) return std::nullopt;
        record.after = std::move(*image);
    }

    record.begin_checkpoint_lsn = r.u64();

    const uint32_t dpt_count = r.u32();
    if (!r.ok()) return std::nullopt;
    for (uint32_t i = 0; i < dpt_count; ++i) {
        DptEntry entry;
        entry.page_id = r.u32();
        entry.rec_lsn = r.u64();
        if (!r.ok()) return std::nullopt;
        record.dpt.push_back(entry);
    }

    const uint32_t att_count = r.u32();
    if (!r.ok()) return std::nullopt;
    for (uint32_t i = 0; i < att_count; ++i) {
        AttEntry entry;
        entry.tx_id = r.u64();
        entry.last_lsn = r.u64();
        entry.undo_next_lsn = r.u64();
        entry.status = r.u8();
        if (!r.ok()) return std::nullopt;
        record.att.push_back(entry);
    }

    if (!r.ok()) return std::nullopt;
    return record;
}
#if defined(__GNUC__)
#pragma GCC diagnostic pop
#endif

std::optional<LogRecord> deserializeLogRecord(
    const std::vector<uint8_t>& data) {
    return deserializeLogRecord(data.data(), data.size());
}

}  // namespace aries
