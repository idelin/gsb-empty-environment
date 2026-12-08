//
// gsb::record_stream - pull-based ordered record sources.
//
// The merge core only requires a structural Stream type with
//
//     bool pull(RecordView& out);
//
// that returns the next record of an internally ordered stream, or false at
// EOF. Views handed out by `pull` borrow the stream's internal storage and are
// valid until the next `pull` on the same stream.
//
// This header provides two ready-to-use framed sources:
//   - FrameBufferStream : zero-copy source over a contiguous encoded buffer
//                         (used by benchmarks and in-memory corpora);
//   - FileFrameStream   : fixed-block buffered reader over a binary file
//                         (O(block) auxiliary memory per stream).
//
// Pure C++20 standard library only.
#pragma once

#include "gsb/byte_view.hpp"

#include <cstdio>
#include <fstream>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

namespace gsb {

template <class S>
concept OrderedRecordStream = requires(S& stream, RecordView& out) {
    { stream.pull(out) } -> std::convertible_to<bool>;
};

// Zero-copy framed stream over a contiguous byte buffer owned elsewhere.
// The buffer (typically one encoded corpus shard) must outlive the stream.
class FrameBufferStream {
public:
    FrameBufferStream() noexcept = default;
    explicit FrameBufferStream(ByteView buffer) noexcept : buffer_(buffer) {}
    explicit FrameBufferStream(const std::vector<std::uint8_t>& buffer) noexcept
        : buffer_(ByteView{buffer.data(), buffer.size()}) {}

    void reset(ByteView buffer) noexcept {
        buffer_ = buffer;
        pos_ = 0;
    }
    void reset() noexcept { pos_ = 0; }
    [[nodiscard]] std::size_t position() const noexcept { return pos_; }

    bool pull(RecordView& out) {
        if (pos_ >= buffer_.size) return false;
        std::size_t consumed = 0;
        const FrameParseStatus status =
            parse_frame(buffer_.data + pos_, buffer_.size - pos_, out, consumed);
        if (status == FrameParseStatus::Ok) {
            pos_ += consumed;
            return true;
        }
        if (status == FrameParseStatus::NeedMore) {
            throw std::runtime_error(
                "gsb::FrameBufferStream: truncated frame at end of buffer");
        }
        throw std::runtime_error("gsb::FrameBufferStream: malformed frame");
    }

private:
    ByteView buffer_;
    std::size_t pos_ = 0;
};

// Buffered framed file source. Each open file owns a fixed-size read block;
// auxiliary memory per stream is O(buffer_bytes), independent of the number
// of records or the total file size. Oversized frames grow the block once.
class FileFrameStream {
public:
    static constexpr std::size_t kDefaultBufferBytes = 1u << 16;  // 64 KiB

    FileFrameStream() = default;

    explicit FileFrameStream(const std::string& path,
                             std::size_t buffer_bytes = kDefaultBufferBytes)
        : path_(path), block_(buffer_bytes) {
        in_.open(path, std::ios::binary);
        if (!in_) {
            throw std::runtime_error("gsb::FileFrameStream: cannot open '" + path + "'");
        }
    }

    FileFrameStream(FileFrameStream&&) noexcept = default;
    FileFrameStream& operator=(FileFrameStream&&) noexcept = default;

    [[nodiscard]] bool is_open() const { return static_cast<bool>(in_); }
    [[nodiscard]] const std::string& path() const noexcept { return path_; }

    bool pull(RecordView& out) {
        for (;;) {
            if (pos_ < valid_) {
                std::size_t consumed = 0;
                const FrameParseStatus status =
                    parse_frame(block_.data() + pos_, valid_ - pos_, out, consumed);
                if (status == FrameParseStatus::Ok) {
                    pos_ += consumed;
                    return true;
                }
                if (status == FrameParseStatus::Malformed) {
                    throw std::runtime_error(
                        "gsb::FileFrameStream: malformed frame in '" + path_ + "'");
                }
                // NeedMore: fall through to refill (compacting the tail).
            }
            if (!refill()) return false;
        }
    }

private:
    // Move unconsumed bytes to the front and read the next block. Returns
    // false at clean EOF with no bytes pending.
    bool refill() {
        const std::size_t pending = valid_ - pos_;
        if (pending > 0) {
            if (pending == valid_ && eof_) return false;
            if (pending > block_.size()) {
                block_.resize(pending);
            }
            std::memmove(block_.data(), block_.data() + pos_, pending);
        }
        pos_ = 0;
        valid_ = pending;
        if (eof_) return valid_ != 0;

        const std::size_t free_space = block_.size() - valid_;
        if (free_space == 0) {
            // Block fully occupied by a partial oversized frame: grow.
            block_.resize(block_.size() * 2);
            return refill();
        }
        in_.read(reinterpret_cast<char*>(block_.data() + valid_),
                 static_cast<std::streamsize>(free_space));
        std::streamsize got = in_.gcount();
        if (got < 0) got = 0;
        valid_ += static_cast<std::size_t>(got);
        if (in_.eof()) eof_ = true;
        return valid_ != 0;
    }

    std::string path_;
    std::ifstream in_;
    std::vector<std::uint8_t> block_;
    std::size_t pos_ = 0;
    std::size_t valid_ = 0;
    bool eof_ = false;
};

// Borrowed in-memory record vector stream, convenient for tests and adapters.
// `Record` is expected to expose `KeyRef key` and `ByteView value` (or be
// convertible to RecordView via a `view()` method). This generic adapter uses
// a caller-supplied extraction callable.
template <class Item, class KeyFn, class ValueFn>
class VectorRecordStream {
public:
    VectorRecordStream(const std::vector<Item>* items, KeyFn key_fn,
                       ValueFn value_fn)
        : items_(items), key_fn_(std::move(key_fn)), value_fn_(std::move(value_fn)) {}

    bool pull(RecordView& out) {
        if (items_ == nullptr || pos_ >= items_->size()) return false;
        const Item& item = (*items_)[pos_++];
        out.key = key_fn_(item);
        out.value = value_fn_(item);
        return true;
    }

private:
    const std::vector<Item>* items_;
    KeyFn key_fn_;
    ValueFn value_fn_;
    std::size_t pos_ = 0;
};

}  // namespace gsb
