#pragma once

#include "tailer/types.hpp"

#include <cstdint>
#include <cstring>
#include <string>
#include <vector>

namespace tailer {

namespace codec_detail {

constexpr char kMagic[4] = {'T', 'B', 'A', 'T'};
constexpr std::uint32_t kVersion = 1U;

class Writer {
public:
    void u8(std::uint8_t value) { out_.push_back(static_cast<char>(value)); }
    void u32(std::uint32_t value) {
        for (int i = 0; i < 4; ++i) {
            out_.push_back(static_cast<char>((value >> (8 * i)) & 0xFFU));
        }
    }
    void u64(std::uint64_t value) {
        for (int i = 0; i < 8; ++i) {
            out_.push_back(static_cast<char>((value >> (8 * i)) & 0xFFU));
        }
    }
    void bytes(const std::string& value) {
        u32(static_cast<std::uint32_t>(value.size()));
        out_.append(value);
    }
    const std::string& result() const { return out_; }

private:
    std::string out_;
};

class Reader {
public:
    Reader(const std::string& data) : data_(data) {}

    bool u8(std::uint8_t& value) {
        if (pos_ + 1U > data_.size()) return false;
        value = static_cast<std::uint8_t>(data_[pos_++]);
        return true;
    }
    bool u32(std::uint32_t& value) {
        if (pos_ + 4U > data_.size()) return false;
        value = 0;
        for (int i = 0; i < 4; ++i) {
            value |= static_cast<std::uint32_t>(static_cast<unsigned char>(data_[pos_++]))
                     << (8 * i);
        }
        return true;
    }
    bool u64(std::uint64_t& value) {
        if (pos_ + 8U > data_.size()) return false;
        value = 0;
        for (int i = 0; i < 8; ++i) {
            value |= static_cast<std::uint64_t>(
                         static_cast<unsigned char>(data_[pos_++]))
                     << (8 * i);
        }
        return true;
    }
    bool bytes(std::string& value) {
        std::uint32_t length = 0;
        if (!u32(length)) return false;
        if (pos_ + static_cast<std::size_t>(length) > data_.size()) return false;
        value.assign(data_, pos_, static_cast<std::size_t>(length));
        pos_ += static_cast<std::size_t>(length);
        return true;
    }
    bool eof() const { return pos_ == data_.size(); }

private:
    const std::string& data_;
    std::size_t pos_ = 0;
};

}  // namespace codec_detail

inline std::string encodeBatch(const Batch& batch) {
    codec_detail::Writer w;
    w.bytes(std::string(codec_detail::kMagic, 4));
    w.u32(codec_detail::kVersion);
    w.u64(batch.id);
    w.u64(batch.source.inode);
    w.u64(batch.source.fp.h1);
    w.u64(batch.source.fp.h2);
    w.u64(batch.endOffset);
    w.u32(static_cast<std::uint32_t>(batch.events.size()));
    for (const LogEvent& event : batch.events) {
        w.u64(event.seq);
        w.u64(event.source.inode);
        w.u64(event.source.fp.h1);
        w.u64(event.source.fp.h2);
        w.u64(event.startOffset);
        w.u64(event.endOffset);
        w.u32(event.lineCount);
        w.u8(event.truncated ? 1U : 0U);
        w.bytes(event.text);
    }
    return w.result();
}

inline bool decodeBatch(const std::string& data, Batch& batch) {
    codec_detail::Reader r(data);
    std::string magic;
    std::uint32_t version = 0;
    std::uint32_t eventCount = 0;
    std::uint8_t truncated = 0;
    if (!r.bytes(magic) || magic != std::string(codec_detail::kMagic, 4)) return false;
    if (!r.u32(version) || version != codec_detail::kVersion) return false;
    if (!r.u64(batch.id)) return false;
    if (!r.u64(batch.source.inode)) return false;
    if (!r.u64(batch.source.fp.h1)) return false;
    if (!r.u64(batch.source.fp.h2)) return false;
    if (!r.u64(batch.endOffset)) return false;
    if (!r.u32(eventCount)) return false;
    batch.events.clear();
    batch.events.reserve(eventCount);
    for (std::uint32_t i = 0; i < eventCount; ++i) {
        LogEvent event;
        if (!r.u64(event.seq)) return false;
        if (!r.u64(event.source.inode)) return false;
        if (!r.u64(event.source.fp.h1)) return false;
        if (!r.u64(event.source.fp.h2)) return false;
        if (!r.u64(event.startOffset)) return false;
        if (!r.u64(event.endOffset)) return false;
        if (!r.u32(event.lineCount)) return false;
        if (!r.u8(truncated)) return false;
        event.truncated = truncated != 0U;
        if (!r.bytes(event.text)) return false;
        batch.events.push_back(std::move(event));
    }
    return r.eof();
}

}  // namespace tailer
