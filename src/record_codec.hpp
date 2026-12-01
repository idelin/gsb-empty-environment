#pragma once

#include "extsort/block_store.hpp"
#include "extsort/record.hpp"
#include "memory_tracker.hpp"

#include <cstdint>
#include <cstring>
#include <stdexcept>
#include <string>

namespace extsort::detail {

// Throwing checked conversions so -Wconversion stays clean everywhere.
template <class To, class From>
inline To checked_cast(From value) {
    static_assert(std::is_unsigned_v<To> && std::is_unsigned_v<From>,
                  "unsigned casts only");
    if (static_cast<std::uintmax_t>(value) >
        static_cast<std::uintmax_t>(static_cast<To>(-1))) {
        throw std::length_error("extsort: length field overflow");
    }
    return static_cast<To>(value);
}

inline void append_u32(std::string& buf, std::size_t value) {
    const std::uint32_t v = checked_cast<std::uint32_t>(value);
    char bytes[4];
    std::memcpy(bytes, &v, sizeof(v));
    buf.append(bytes, sizeof(bytes));
}

inline bool read_exact(IBlockReader& reader, void* out, std::size_t size) {
    return reader.read(out, size);
}

inline std::uint32_t read_u32(IBlockReader& reader) {
    char bytes[4];
    if (!read_exact(reader, bytes, sizeof(bytes))) {
        throw std::runtime_error("extsort: truncated block (length prefix)");
    }
    std::uint32_t v = 0;
    std::memcpy(&v, bytes, sizeof(v));
    return v;
}

inline std::uint64_t read_u64(IBlockReader& reader) {
    char bytes[8];
    if (!read_exact(reader, bytes, sizeof(bytes))) {
        throw std::runtime_error("extsort: truncated block (sequence)");
    }
    std::uint64_t v = 0;
    std::memcpy(&v, bytes, sizeof(v));
    return v;
}

// Streams records onto a block one framed record at a time, keeping no
// whole-record temporary buffer beyond the four-byte length prefixes.
class RecordWriter {
public:
    RecordWriter(IBlockWriter& writer, MemoryTracker* tracker)
        : writer_(writer), tracker_(tracker) {}

    void write(const Record& rec) {
        append_u32(prefix_, rec.key.size());
        writer_.append(prefix_.data(), prefix_.size());
        if (!rec.key.empty()) writer_.append(rec.key.data(), rec.key.size());
        prefix_.clear();

        append_u32(prefix_, rec.value.size());
        writer_.append(prefix_.data(), prefix_.size());
        if (!rec.value.empty())
            writer_.append(rec.value.data(), rec.value.size());
        prefix_.clear();

        char seq_bytes[8];
        std::memcpy(seq_bytes, &rec.seq, sizeof(rec.seq));
        writer_.append(seq_bytes, sizeof(seq_bytes));
    }

private:
    IBlockWriter& writer_;
    MemoryTracker* tracker_;
    std::string prefix_;
};

class RecordReader {
public:
    explicit RecordReader(IBlockReader& reader) : reader_(reader) {}

    // Returns false on clean end of block; throws on a truncated frame.
    bool next(Record& out) {
        char first[4];
        if (!reader_.read(first, sizeof(first))) return false;

        std::uint32_t key_len = 0;
        std::memcpy(&key_len, first, sizeof(key_len));
        out.key.resize(key_len);
        if (key_len != 0 && !reader_.read(out.key.data(), key_len)) {
            throw std::runtime_error("extsort: truncated block (key)");
        }

        const std::uint32_t val_len = read_u32(reader_);
        out.value.resize(val_len);
        if (val_len != 0 && !reader_.read(out.value.data(), val_len)) {
            throw std::runtime_error("extsort: truncated block (value)");
        }
        out.seq = read_u64(reader_);
        return true;
    }

private:
    IBlockReader& reader_;
};

} // namespace extsort::detail
