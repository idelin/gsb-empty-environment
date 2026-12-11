#pragma once

#include "amf3/error.hpp"
#include "amf3/utf8.hpp"

#include <array>
#include <cstring>
#include <bit>
#include <span>
#include <string>
#include <utility>
#include <vector>

namespace amf3 {

/// A provider of arbitrary-sized contiguous chunks. Chunk spans returned by
/// next_chunk() remain valid until the next call to next_chunk() on the same
/// source. Returning an empty span signals end of stream.
class IChunkSource {
public:
  virtual ~IChunkSource() = default;
  virtual std::span<const std::uint8_t> next_chunk() = 0;
};

/// One contiguous buffer as a single chunk (then EOF).
class SpanSource final : public IChunkSource {
public:
  explicit SpanSource(std::span<const std::uint8_t> data) : data_(data) {}
  std::span<const std::uint8_t> next_chunk() override {
    if (used_) return {};
    used_ = true;
    return data_;
  }

private:
  std::span<const std::uint8_t> data_;
  bool used_ = false;
};

/// A sequence of non-owning spans (the caller keeps the referenced storage alive
/// for the duration of the decode call). Any chunk sizes are accepted, including
/// one-byte chunks.
class ChunkSpanSource final : public IChunkSource {
public:
  explicit ChunkSpanSource(std::span<const std::span<const std::uint8_t>> chunks)
      : chunks_(chunks) {}

  std::span<const std::uint8_t> next_chunk() override {
    while (index_ < chunks_.size() && chunks_[index_].empty()) ++index_;
    if (index_ >= chunks_.size()) return {};
    return chunks_[index_++];
  }

private:
  std::span<const std::span<const std::uint8_t>> chunks_;
  std::size_t index_ = 0;
};

/// A sequence of owning byte vectors.
class ChunkVectorSource final : public IChunkSource {
public:
  explicit ChunkVectorSource(const std::vector<std::vector<std::uint8_t>>& chunks)
      : chunks_(&chunks) {}

  std::span<const std::uint8_t> next_chunk() override {
    while (index_ < chunks_->size() && (*chunks_)[index_].empty()) ++index_;
    if (index_ >= chunks_->size()) return {};
    const auto& chunk = (*chunks_)[index_++];
    return std::span<const std::uint8_t>(chunk.data(), chunk.size());
  }

private:
  const std::vector<std::vector<std::uint8_t>>* chunks_;
  std::size_t index_ = 0;
};

/// Fast sequential byte cursor that stitches arbitrary chunks. Header reads are
/// served directly from the current chunk when possible; bulk payloads are
/// delivered as zero-copy spans through read_payload().
class Cursor {
public:
  Cursor(IChunkSource& source, std::uint64_t base_offset = 0)
      : source_(source), base_offset_(base_offset) {
    refill();
  }

  /// Absolute stream offset of the next byte to read.
  [[nodiscard]] std::uint64_t offset() const noexcept {
    return base_offset_ + consumed_;
  }

  /// True when no further byte is available.
  [[nodiscard]] bool at_eof() {
    if (index_ >= chunk_.size()) refill();
    return chunk_.empty();
  }

  std::uint8_t u8() {
    if (index_ < chunk_.size()) {
      const std::uint8_t value = chunk_[index_++];
      ++consumed_;
      return value;
    }
    refill();
    if (chunk_.empty()) {
      throw ParseError(make_diagnostic(ErrorCode::TruncatedMessage, offset(),
                                       "unexpected end of stream while reading byte"));
    }
    const std::uint8_t value = chunk_[index_++];
    ++consumed_;
    return value;
  }

  /// Read a U29 variable-length unsigned integer (1..4 wire bytes, 29 payload bits).
  std::uint32_t u29() {
    const std::uint64_t start = offset();
    const std::uint8_t first = u8();
    if ((first & 0x80u) == 0) return static_cast<std::uint32_t>(first);

    std::uint32_t value = first & 0x7Fu;
    for (int group = 0; group < 2; ++group) {
      const std::uint8_t byte = u8();
      value = (value << 7) | static_cast<std::uint32_t>(byte & 0x7Fu);
      if ((byte & 0x80u) == 0) return value;
    }
    const std::uint8_t last = u8();  // 4th byte carries 8 full payload bits
    value = (value << 8) | static_cast<std::uint32_t>(last);
    (void)start;
    return value;
  }

  std::int32_t be_i32() {
    std::array<std::uint8_t, 4> bytes{};
    read_exact(bytes);
    const std::uint32_t raw =
        (static_cast<std::uint32_t>(bytes[0]) << 24) |
        (static_cast<std::uint32_t>(bytes[1]) << 16) |
        (static_cast<std::uint32_t>(bytes[2]) << 8) |
        static_cast<std::uint32_t>(bytes[3]);
    return std::bit_cast<std::int32_t>(raw);
  }

  std::uint32_t be_u32() {
    std::array<std::uint8_t, 4> bytes{};
    read_exact(bytes);
    return (static_cast<std::uint32_t>(bytes[0]) << 24) |
           (static_cast<std::uint32_t>(bytes[1]) << 16) |
           (static_cast<std::uint32_t>(bytes[2]) << 8) |
           static_cast<std::uint32_t>(bytes[3]);
  }

  /// Big-endian IEEE-754 binary64.
  double be_f64() {
    std::array<std::uint8_t, 8> bytes{};
    read_exact(bytes);
    std::uint64_t raw = 0;
    for (std::size_t i = 0; i < 8; ++i) raw = (raw << 8) | bytes[i];
    return std::bit_cast<double>(raw);
  }

  /// Read exactly n bytes into a freshly allocated string (used for strings/XML).
  std::string read_bytes(std::size_t n) {
    std::string result;
    result.resize(n);
    std::size_t written = 0;
    read_payload(n, [&](std::span<const std::uint8_t> piece) {
      std::memcpy(result.data() + written, piece.data(), piece.size());
      written += piece.size();
    });
    return result;
  }

  /// Stream exactly n payload bytes as zero-copy spans, stitching chunk gaps.
  /// The callback must not retain the span after it returns.
  template <class Fn>
  void read_payload(std::uint64_t n, Fn&& consume) {
    std::uint64_t remaining = n;
    while (remaining > 0) {
      if (index_ >= chunk_.size()) refill();
      if (chunk_.empty()) {
        throw ParseError(make_diagnostic(
            ErrorCode::TruncatedMessage, offset(),
            "truncated payload: need " + std::to_string(remaining) +
                " more byte(s) at offset " + std::to_string(offset())));
      }
      const std::size_t available = chunk_.size() - index_;
      const std::size_t take = static_cast<std::size_t>(
          std::min<std::uint64_t>(remaining, available));
      consume(std::span<const std::uint8_t>(chunk_.data() + index_, take));
      index_ += take;
      consumed_ += take;
      remaining -= take;
    }
  }

  /// Read exactly `dst.size()` bytes, transparently crossing chunk boundaries.
  void read_exact(std::span<std::uint8_t> dst) {
    std::size_t written = 0;
    read_payload(dst.size(), [&](std::span<const std::uint8_t> piece) {
      std::memcpy(dst.data() + written, piece.data(), piece.size());
      written += piece.size();
    });
  }

private:
  void refill() {
    chunk_ = source_.next_chunk();
    index_ = 0;
  }

  IChunkSource& source_;
  std::span<const std::uint8_t> chunk_;
  std::size_t index_ = 0;
  std::uint64_t base_offset_;
  std::uint64_t consumed_ = 0;
};

/// Callback for declared externalizable classes. The cursor is positioned at the
/// class-specific custom payload immediately after the trait description.
/// Implementations must consume exactly their external data so the surrounding
/// message stream stays aligned.
class ExternalizableHandler {
public:
  virtual ~ExternalizableHandler() = default;
  virtual void read_external(Cursor& cursor, std::string_view class_name) = 0;
};

}  // namespace amf3
