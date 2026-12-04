#include "fastpfor/fastpfor.h"

#include <array>
#include <algorithm>
#include <cstring>
#include <limits>

namespace fastpfor {

namespace {

constexpr std::uint32_t kHeaderMagic = 0x31465046u;  // "FPF1", little endian
constexpr std::uint32_t kFooterMagic = 0x544f4f46u;  // "FOOT", little endian
constexpr std::uint32_t kVersion = 1u;
constexpr std::uint32_t kFlagDelta1 = 1u;
constexpr std::size_t kHeaderSize = 20;
constexpr std::size_t kBlockHeaderSize = 3;
constexpr std::size_t kFooterMetaSize = 16;
constexpr std::size_t kVByteMaxBytes = 5;
constexpr std::uint64_t kU32Mask = 0xFFFFFFFFULL;
constexpr std::size_t kMaxPackedWords =
    (kBlockSize * 32U + 31U) / 32U;

std::uint64_t mask_for_width(unsigned width) noexcept {
  if (width == 0U) {
    return 0ULL;
  }
  if (width >= 64U) {
    return std::numeric_limits<std::uint64_t>::max();
  }
  return (1ULL << width) - 1ULL;
}

unsigned bits_needed(std::uint32_t value) noexcept {
  if (value == 0U) {
    return 0U;
  }
  return static_cast<unsigned>(32 - __builtin_clz(value));
}

constexpr std::size_t words_for_packed(std::size_t value_count,
                                       unsigned width) noexcept {
  if (width == 0U || value_count == 0U) {
    return 0U;
  }
  return (value_count * static_cast<std::size_t>(width) + 31U) / 32U;
}

void pack_fixed(const std::uint32_t* values,
                std::size_t count,
                unsigned width,
                std::uint32_t* output) noexcept {
  if (width == 0U) {
    return;
  }
  std::uint64_t accumulator = 0;
  unsigned bit_position = 0;
  std::size_t word_index = 0;
  for (std::size_t i = 0; i < count; ++i) {
    accumulator |= static_cast<std::uint64_t>(
                       values[i] & static_cast<std::uint32_t>(
                                       mask_for_width(width)))
                   << bit_position;
    bit_position += width;
    if (bit_position >= 32U) {
      output[word_index] =
          static_cast<std::uint32_t>(accumulator & kU32Mask);
      ++word_index;
      accumulator >>= 32;
      bit_position -= 32U;
    }
  }
  if (bit_position > 0U) {
    output[word_index] =
        static_cast<std::uint32_t>(accumulator & kU32Mask);
  }
}

void unpack_fixed(const std::uint32_t* packed,
                  std::size_t count,
                  unsigned width,
                  std::uint32_t* output) {
  if (width == 0U) {
    for (std::size_t i = 0; i < count; ++i) {
      output[i] = 0U;
    }
    return;
  }
  std::uint64_t accumulator = 0;
  unsigned bit_position = 0;
  std::size_t word_index = 0;
  const std::uint64_t value_mask = mask_for_width(width);
  for (std::size_t i = 0; i < count; ++i) {
    while (bit_position < width) {
      accumulator |= static_cast<std::uint64_t>(packed[word_index])
                     << bit_position;
      ++word_index;
      bit_position += 32U;
    }
    output[i] = static_cast<std::uint32_t>(accumulator & value_mask);
    accumulator >>= width;
    bit_position -= width;
  }
}

}  // namespace

BlockPlan plan_block(const std::uint32_t* values,
                     std::size_t count) noexcept {
  std::array<unsigned, 33> histogram{};
  unsigned max_width = 0;
  for (std::size_t i = 0; i < count; ++i) {
    const unsigned width = bits_needed(values[i]);
    ++histogram[width];
    if (width > max_width) {
      max_width = width;
    }
  }

  BlockPlan best{};
  best.main_width = 0U;
  best.patch_width = max_width;
  best.exception_count = static_cast<std::uint32_t>(count);
  best.max_width = max_width;
  std::uint64_t best_cost = std::numeric_limits<std::uint64_t>::max();
  std::uint32_t exceptions =
      static_cast<std::uint32_t>(count) - histogram[0];

  for (unsigned width = 0; width <= 32U; ++width) {
    if (width > 0U) {
      exceptions -= histogram[width];
    }
    if (width > max_width) {
      break;
    }
    const std::uint64_t cost =
        static_cast<std::uint64_t>(count) * width +
        static_cast<std::uint64_t>(exceptions) *
            (8ULL + static_cast<std::uint64_t>(max_width - width));
    if (cost < best_cost) {
      best_cost = cost;
      best.main_width = width;
      best.patch_width = max_width - width;
      best.exception_count = exceptions;
      best.max_width = max_width;
    }
  }
  return best;
}

namespace {

class ByteWriter {
 public:
  ByteWriter(std::uint8_t* buffer, std::size_t capacity)
      : buffer_(buffer), capacity_(capacity) {}

  std::size_t offset() const noexcept { return offset_; }

  void u8(std::uint8_t value) {
    check(1);
    buffer_[offset_] = value;
    ++offset_;
  }

  void u32(std::uint32_t value) {
    check(4);
    buffer_[offset_] = static_cast<std::uint8_t>(value & 0xFFU);
    buffer_[offset_ + 1] =
        static_cast<std::uint8_t>((value >> 8) & 0xFFU);
    buffer_[offset_ + 2] =
        static_cast<std::uint8_t>((value >> 16) & 0xFFU);
    buffer_[offset_ + 3] =
        static_cast<std::uint8_t>((value >> 24) & 0xFFU);
    offset_ += 4;
  }

  void u64(std::uint64_t value) {
    check(8);
    for (unsigned shift = 0; shift < 64U; shift += 8U) {
      buffer_[offset_] =
          static_cast<std::uint8_t>((value >> shift) & 0xFFULL);
      ++offset_;
    }
  }

 private:
  void check(std::size_t extra) const {
    if (offset_ > capacity_ || extra > capacity_ - offset_) {
      throw OutputTooSmallError("FastPFOR output buffer is too small");
    }
  }

  std::uint8_t* buffer_;
  std::size_t capacity_;
  std::size_t offset_ = 0;
};

class ByteReader {
 public:
  ByteReader(const std::uint8_t* buffer, std::size_t size)
      : buffer_(buffer), size_(size) {}

  std::size_t offset() const noexcept { return offset_; }
  std::size_t remaining() const noexcept { return size_ - offset_; }

  std::uint8_t u8() {
    check(1);
    return buffer_[offset_++];
  }

  std::uint32_t u32() {
    check(4);
    std::uint32_t value = 0;
    for (unsigned index = 0; index < 4U; ++index) {
      value |= static_cast<std::uint32_t>(buffer_[offset_ + index])
               << (8U * index);
    }
    offset_ += 4;
    return value;
  }

  std::uint64_t u64() {
    check(8);
    std::uint64_t value = 0;
    for (unsigned index = 0; index < 8U; ++index) {
      value |= static_cast<std::uint64_t>(buffer_[offset_ + index])
               << (8U * index);
    }
    offset_ += 8;
    return value;
  }

  void check(std::size_t extra) const {
    if (offset_ > size_ || extra > size_ - offset_) {
      throw CorruptStreamException(
          "FastPFOR stream is truncated or references an out-of-range byte");
    }
  }

 private:
  const std::uint8_t* buffer_;
  std::size_t size_;
  std::size_t offset_ = 0;
};

void write_vbyte(ByteWriter& writer, std::uint32_t value) {
  while (value >= 0x80U) {
    writer.u8(static_cast<std::uint8_t>((value & 0x7FU) | 0x80U));
    value >>= 7;
  }
  writer.u8(static_cast<std::uint8_t>(value & 0x7FU));
}

std::uint32_t read_vbyte(ByteReader& reader) {
  std::uint32_t value = 0;
  for (std::size_t byte_index = 0; byte_index < kVByteMaxBytes;
       ++byte_index) {
    const std::uint8_t byte = reader.u8();
    if (byte_index == 4U && (byte & 0x70U) != 0U) {
      throw CorruptStreamException(
          "FastPFOR VByte integer exceeds 32 bits");
    }
    value |= static_cast<std::uint32_t>(byte & 0x7FU)
             << static_cast<unsigned>(7U * byte_index);
    if ((byte & 0x80U) == 0U) {
      return value;
    }
  }
  throw CorruptStreamException("FastPFOR VByte integer is over-long");
}

void encode_block(ByteWriter& writer,
                  const std::uint32_t* values,
                  const BlockPlan& plan) {
  writer.u8(static_cast<std::uint8_t>(plan.main_width));
  writer.u8(static_cast<std::uint8_t>(plan.patch_width));
  writer.u8(static_cast<std::uint8_t>(plan.exception_count));

  std::array<std::uint32_t, kBlockSize> lows{};
  std::array<std::uint8_t, kBlockSize> exception_indices{};
  std::array<std::uint32_t, kBlockSize> exception_highs{};
  std::uint32_t exception_count = 0;
  const std::uint64_t low_mask = mask_for_width(plan.main_width);

  for (std::uint32_t i = 0; i < kBlockSize; ++i) {
    const std::uint32_t value = values[i];
    lows[i] = static_cast<std::uint32_t>(value & low_mask);
    if (bits_needed(value) > plan.main_width) {
      exception_indices[exception_count] =
          static_cast<std::uint8_t>(i);
      exception_highs[exception_count] =
          static_cast<std::uint32_t>(value >> plan.main_width);
      ++exception_count;
    }
  }

  if (exception_count != plan.exception_count) {
    throw FastPFORError("FastPFOR block plan is internally inconsistent");
  }

  const std::size_t main_words =
      words_for_packed(kBlockSize, plan.main_width);
  std::array<std::uint32_t, kMaxPackedWords> packed_lows{};
  pack_fixed(lows.data(), kBlockSize, plan.main_width, packed_lows.data());
  for (std::size_t i = 0; i < main_words; ++i) {
    writer.u32(packed_lows[i]);
  }

  for (std::uint32_t i = 0; i < exception_count; ++i) {
    writer.u8(exception_indices[i]);
  }

  if (plan.patch_width > 0U && exception_count > 0U) {
    const std::size_t patch_words =
        words_for_packed(exception_count, plan.patch_width);
    std::array<std::uint32_t, kMaxPackedWords>
        packed_patches{};
    pack_fixed(exception_highs.data(), exception_count, plan.patch_width,
               packed_patches.data());
    for (std::size_t i = 0; i < patch_words; ++i) {
      writer.u32(packed_patches[i]);
    }
  }
}

void decode_block(ByteReader& reader,
                  const std::uint32_t* previous_value,
                  bool delta1,
                  std::uint32_t* output) {
  const unsigned main_width = reader.u8();
  const unsigned patch_width = reader.u8();
  const std::uint32_t exception_count = reader.u8();

  if (main_width > 32U || patch_width > 32U ||
      main_width + patch_width > 32U || exception_count > kBlockSize) {
    throw CorruptStreamException("FastPFOR block header is invalid");
  }

  const std::size_t main_words =
      words_for_packed(kBlockSize, main_width);
  std::array<std::uint32_t, kMaxPackedWords> packed{};
  for (std::size_t i = 0; i < main_words; ++i) {
    packed[i] = reader.u32();
  }

  std::array<std::uint32_t, kBlockSize> values{};
  unpack_fixed(packed.data(), kBlockSize, main_width, values.data());

  std::array<std::uint8_t, kBlockSize> indices{};
  for (std::uint32_t i = 0; i < exception_count; ++i) {
    indices[i] = reader.u8();
    if (indices[i] >= kBlockSize ||
        (i > 0U && indices[i] <= indices[i - 1U])) {
      throw CorruptStreamException(
          "FastPFOR exception indices must be unique and sorted");
    }
  }

  if (patch_width == 0U) {
    if (exception_count != 0U) {
      throw CorruptStreamException(
          "FastPFOR exception without high bits is invalid");
    }
  } else {
    const std::size_t patch_words =
        words_for_packed(exception_count, patch_width);
    std::array<std::uint32_t, kMaxPackedWords>
        packed_patches{};
    for (std::size_t i = 0; i < patch_words; ++i) {
      packed_patches[i] = reader.u32();
    }
    std::array<std::uint32_t, kBlockSize> highs{};
    unpack_fixed(packed_patches.data(), exception_count, patch_width,
                 highs.data());
    const std::uint64_t high_mask = mask_for_width(patch_width);
    for (std::uint32_t i = 0; i < exception_count; ++i) {
      if ((static_cast<std::uint64_t>(highs[i]) & ~high_mask) != 0ULL) {
        throw CorruptStreamException(
            "FastPFOR patch value exceeds its width");
      }
      const std::uint32_t index = indices[i];
      values[index] = static_cast<std::uint32_t>(
          static_cast<std::uint64_t>(values[index]) |
          (static_cast<std::uint64_t>(highs[i]) << main_width));
    }
  }

  if (main_width < 32U) {
    const std::uint64_t allowed_mask =
        mask_for_width(main_width) |
        (mask_for_width(patch_width) << main_width);
    for (std::uint32_t i = 0; i < exception_count; ++i) {
      if ((static_cast<std::uint64_t>(values[indices[i]]) &
           ~allowed_mask) != 0ULL) {
        throw CorruptStreamException(
            "FastPFOR reconstructed value exceeds its declared width");
      }
    }
  }

  if (!delta1) {
    for (std::uint32_t i = 0; i < kBlockSize; ++i) {
      output[i] = values[i];
    }
    return;
  }

  std::uint64_t prefix = previous_value == nullptr
                             ? 0ULL
                             : static_cast<std::uint64_t>(*previous_value);
  for (std::uint32_t i = 0; i < kBlockSize; ++i) {
    prefix += values[i];
    if (prefix > kU32Mask) {
      throw CorruptStreamException(
          "FastPFOR delta prefix exceeds 32 bits");
    }
    output[i] = static_cast<std::uint32_t>(prefix);
  }
}

}  // namespace

std::size_t max_compressed_size(std::size_t count,
                                DeltaMode mode) noexcept {
  const std::size_t full_blocks = count / kBlockSize;
  const std::size_t tail_length = count - full_blocks * kBlockSize;
  const std::size_t per_block =
      kBlockHeaderSize + 128U * 4U + 128U + 128U * 4U;
  const std::size_t tail_bytes =
      tail_length * kVByteMaxBytes + sizeof(std::uint32_t);
  const std::size_t directory_bytes =
      full_blocks * (sizeof(std::uint64_t) + sizeof(std::uint32_t));
  const std::size_t mode_bytes =
      mode == DeltaMode::kRaw ? 0U : count * sizeof(std::uint32_t);
  return kHeaderSize + full_blocks * per_block + tail_bytes +
         kFooterMetaSize + directory_bytes + mode_bytes + 64U;
}

void encode_stream(const std::uint32_t* data,
                   std::size_t count,
                   DeltaMode mode,
                   ByteWriter& writer) {
  const bool delta1 = mode == DeltaMode::kDelta1;
  const std::size_t full_blocks = count / kBlockSize;
  const std::size_t tail_length = count - full_blocks * kBlockSize;

  writer.u32(kHeaderMagic);
  writer.u32(kVersion);
  writer.u32(delta1 ? kFlagDelta1 : 0U);
  writer.u32(static_cast<std::uint32_t>(full_blocks));
  writer.u32(static_cast<std::uint32_t>(tail_length));

  struct BlockRecord {
    std::uint64_t offset;
    std::uint32_t max_value;
  };
  std::vector<BlockRecord> records;
  records.reserve(full_blocks);

  std::array<std::uint32_t, kBlockSize> block{};
  const std::uint32_t* previous = nullptr;

  for (std::size_t block_index = 0; block_index < full_blocks;
       ++block_index) {
    const std::uint32_t* source = data + block_index * kBlockSize;
    if (delta1) {
      for (std::uint32_t i = 0; i < kBlockSize; ++i) {
        const std::uint32_t current = source[i];
        if (previous != nullptr && current < *previous) {
          throw InvalidInputError(
              "FastPFOR delta1 input must be non-decreasing");
        }
        const std::uint32_t base = previous == nullptr ? 0U : *previous;
        block[i] = current - base;
        previous = &source[i];
      }
    } else {
      std::memcpy(block.data(), source,
                  kBlockSize * sizeof(std::uint32_t));
      previous = &source[kBlockSize - 1U];
    }

    const BlockPlan plan = plan_block(block.data(), kBlockSize);
    records.push_back(
        BlockRecord{static_cast<std::uint64_t>(writer.offset()),
                    source[kBlockSize - 1U]});
    encode_block(writer, block.data(), plan);
  }

  std::uint32_t tail_prefix = 0;
  if (tail_length > 0U) {
    const std::uint32_t* tail_source = data + full_blocks * kBlockSize;
    if (delta1) {
      if (previous != nullptr && tail_source[0] < *previous) {
        throw InvalidInputError(
            "FastPFOR delta1 input must be non-decreasing");
      }
      tail_prefix = previous == nullptr ? 0U : *previous;
      std::uint32_t base = tail_prefix;
      for (std::size_t i = 0; i < tail_length; ++i) {
        if (i > 0U && tail_source[i] < tail_source[i - 1U]) {
          throw InvalidInputError(
              "FastPFOR delta1 input must be non-decreasing");
        }
        write_vbyte(writer, tail_source[i] - base);
        base = tail_source[i];
      }
    } else {
      for (std::size_t i = 0; i < tail_length; ++i) {
        write_vbyte(writer, tail_source[i]);
      }
    }
  }

  writer.u32(kFooterMagic);
  writer.u32(static_cast<std::uint32_t>(records.size()));
  writer.u32(static_cast<std::uint32_t>(tail_length));
  writer.u32(tail_prefix);
  for (const BlockRecord& record : records) {
    writer.u64(record.offset);
    writer.u32(record.max_value);
  }

}

std::vector<std::uint8_t> encode(const std::uint32_t* data,
                                 std::size_t count,
                                 DeltaMode mode) {
  std::vector<std::uint8_t> output(max_compressed_size(count, mode));
  ByteWriter writer(output.data(), output.size());
  encode_stream(data, count, mode, writer);
  output.resize(writer.offset());
  output.shrink_to_fit();
  return output;
}

std::vector<std::uint8_t> encode(const std::vector<std::uint32_t>& data,
                                 DeltaMode mode) {
  return encode(data.data(), data.size(), mode);
}

std::size_t encode(const std::uint32_t* data,
                   std::size_t count,
                   DeltaMode mode,
                   std::uint8_t* output,
                   std::size_t output_size) {
  ByteWriter writer(output, output_size);
  encode_stream(data, count, mode, writer);
  return writer.offset();
}

void decode(const std::uint8_t* stream,
            std::size_t stream_size,
            std::vector<std::uint32_t>& output) {
  if (stream == nullptr || stream_size < kHeaderSize) {
    throw CorruptStreamException("FastPFOR stream header is truncated");
  }
  ByteReader reader(stream, stream_size);
  const std::uint32_t magic = reader.u32();
  const std::uint32_t version = reader.u32();
  const std::uint32_t flags = reader.u32();
  const std::uint32_t full_blocks = reader.u32();
  const std::uint32_t tail_length = reader.u32();
  if (magic != kHeaderMagic || version != kVersion ||
      (flags & ~kFlagDelta1) != 0U) {
    throw CorruptStreamException("FastPFOR stream header is invalid");
  }
  if (tail_length >= kBlockSize) {
    throw CorruptStreamException("FastPFOR tail length is invalid");
  }

  const bool delta1 = (flags & kFlagDelta1) != 0U;
  output.resize(static_cast<std::size_t>(full_blocks) * kBlockSize +
                tail_length);

  const std::uint32_t* previous = nullptr;
  for (std::uint32_t block_index = 0; block_index < full_blocks;
       ++block_index) {
    std::uint32_t* target =
        output.data() + static_cast<std::size_t>(block_index) * kBlockSize;
    decode_block(reader, previous, delta1, target);
    previous = &target[kBlockSize - 1U];
  }

  if (tail_length > 0U) {
    std::uint32_t base = 0;
    if (delta1) {
      base = previous == nullptr ? 0U : *previous;
    }
    for (std::uint32_t i = 0; i < tail_length; ++i) {
      std::uint32_t value = read_vbyte(reader);
      if (delta1) {
        const std::uint64_t absolute =
            static_cast<std::uint64_t>(base) + value;
        if (absolute > kU32Mask) {
          throw CorruptStreamException(
              "FastPFOR tail delta exceeds 32 bits");
        }
        base = static_cast<std::uint32_t>(absolute);
        value = base;
      }
      output[static_cast<std::size_t>(full_blocks) * kBlockSize + i] =
          value;
    }
  }

  if (reader.remaining() < kFooterMetaSize) {
    throw CorruptStreamException("FastPFOR footer is truncated");
  }
  if (reader.u32() != kFooterMagic || reader.u32() != full_blocks ||
      reader.u32() != tail_length) {
    throw CorruptStreamException("FastPFOR footer metadata is invalid");
  }
  const std::uint32_t footer_prefix = reader.u32();
  std::uint32_t expected_prefix = 0;
  if (delta1 && tail_length > 0U) {
    expected_prefix = previous == nullptr ? 0U : *previous;
  }
  if (footer_prefix != expected_prefix) {
    throw CorruptStreamException("FastPFOR tail prefix is invalid");
  }
  for (std::uint32_t block_index = 0; block_index < full_blocks;
       ++block_index) {
    reader.u64();
    reader.u32();
  }
}

std::vector<std::uint32_t> decode(const std::uint8_t* stream,
                                  std::size_t stream_size) {
  std::vector<std::uint32_t> output;
  decode(stream, stream_size, output);
  return output;
}

Reader::Reader(const std::uint8_t* stream, std::size_t stream_size)
    : stream_(stream),
      stream_size_(stream_size),
      flags_(0),
      value_count_(0),
      tail_offset_(0),
      tail_prefix_(0),
      cached_block_(std::numeric_limits<std::size_t>::max()) {
  if (stream == nullptr || stream_size < kHeaderSize) {
    throw CorruptStreamException("FastPFOR stream header is truncated");
  }
  ByteReader reader(stream, stream_size);
  const std::uint32_t magic = reader.u32();
  const std::uint32_t version = reader.u32();
  flags_ = reader.u32();
  const std::uint32_t full_blocks = reader.u32();
  const std::uint32_t tail_length = reader.u32();
  if (magic != kHeaderMagic || version != kVersion ||
      (flags_ & ~kFlagDelta1) != 0U || tail_length >= kBlockSize) {
    throw CorruptStreamException("FastPFOR stream header is invalid");
  }

  value_count_ = static_cast<std::uint64_t>(full_blocks) * kBlockSize +
                 tail_length;
  const std::size_t directory_bytes =
      static_cast<std::size_t>(full_blocks) *
      (sizeof(std::uint64_t) + sizeof(std::uint32_t));
  if (stream_size < kHeaderSize + kFooterMetaSize + directory_bytes) {
    throw CorruptStreamException("FastPFOR footer is truncated");
  }

  const std::size_t footer_start =
      stream_size - kFooterMetaSize - directory_bytes;
  ByteReader footer(stream + footer_start,
                    stream_size - footer_start);
  if (footer.u32() != kFooterMagic || footer.u32() != full_blocks ||
      footer.u32() != tail_length) {
    throw CorruptStreamException("FastPFOR footer metadata is invalid");
  }
  tail_prefix_ = footer.u32();

  blocks_.resize(full_blocks);
  std::uint64_t previous_offset = kHeaderSize;
  for (std::uint32_t i = 0; i < full_blocks; ++i) {
    blocks_[i].offset = footer.u64();
    blocks_[i].max_value = footer.u32();
    if (blocks_[i].offset < previous_offset ||
        blocks_[i].offset >= footer_start) {
      throw CorruptStreamException("FastPFOR block directory is invalid");
    }
    previous_offset = blocks_[i].offset;
  }
  if (full_blocks > 0U && blocks_.front().offset != kHeaderSize) {
    throw CorruptStreamException("FastPFOR first block offset is invalid");
  }

  const std::size_t region_start =
      full_blocks == 0U ? kHeaderSize
                        : static_cast<std::size_t>(blocks_.back().offset);
  if (tail_length == 0U) {
    tail_offset_ = footer_start;
  } else {
    std::size_t cursor = footer_start;
    for (std::uint32_t i = 0; i < tail_length; ++i) {
      if (cursor <= region_start) {
        throw CorruptStreamException(
            "FastPFOR tail VByte region is invalid");
      }
      do {
        --cursor;
      } while (cursor > region_start &&
               (stream[cursor] & 0x80U) != 0U);
      if ((stream[cursor] & 0x80U) != 0U) {
        throw CorruptStreamException(
            "FastPFOR tail VByte region is invalid");
      }
    }
    if (cursor < region_start) {
      throw CorruptStreamException(
          "FastPFOR tail length does not match its encoded bytes");
    }
    tail_offset_ = cursor;
  }
}

std::size_t Reader::size() const noexcept {
  return static_cast<std::size_t>(value_count_);
}

bool Reader::delta1() const noexcept {
  return (flags_ & kFlagDelta1) != 0U;
}

const std::uint32_t* Reader::load_block(std::size_t block_index) const {
  if (cached_block_ == block_index) {
    return cached_values_.data();
  }
  const std::uint64_t end = block_index + 1U < blocks_.size()
                                ? blocks_[block_index + 1U].offset
                                : tail_offset_;
  ByteReader block_reader(
      stream_ + blocks_[block_index].offset,
      static_cast<std::size_t>(end - blocks_[block_index].offset));
  const std::uint32_t* previous = nullptr;
  std::uint32_t previous_value = 0;
  if (delta1() && block_index > 0U) {
    previous_value = blocks_[block_index - 1U].max_value;
    previous = &previous_value;
  }
  decode_block(block_reader, previous, delta1(), cached_values_.data());
  if (block_reader.remaining() != 0U) {
    throw CorruptStreamException("FastPFOR block contains trailing bytes");
  }
  cached_block_ = block_index;
  return cached_values_.data();
}

std::vector<std::uint32_t> Reader::load_tail() const {
  const std::uint32_t tail_length = static_cast<std::uint32_t>(
      value_count_ -
      static_cast<std::uint64_t>(blocks_.size()) * kBlockSize);
  if (tail_length == 0U) {
    return {};
  }
  const std::size_t directory_bytes =
      blocks_.size() * (sizeof(std::uint64_t) + sizeof(std::uint32_t));
  const std::size_t footer_start =
      stream_size_ - kFooterMetaSize - directory_bytes;
  ByteReader reader(
      stream_ + tail_offset_,
      footer_start - static_cast<std::size_t>(tail_offset_));
  std::vector<std::uint32_t> values(tail_length);
  std::uint32_t base = tail_prefix_;
  for (std::uint32_t i = 0; i < tail_length; ++i) {
    std::uint32_t value = read_vbyte(reader);
    if (delta1()) {
      const std::uint64_t absolute =
          static_cast<std::uint64_t>(base) + value;
      if (absolute > kU32Mask) {
        throw CorruptStreamException(
            "FastPFOR tail delta exceeds 32 bits");
      }
      base = static_cast<std::uint32_t>(absolute);
      value = base;
    }
    values[i] = value;
  }
  if (reader.remaining() != 0U) {
    throw CorruptStreamException("FastPFOR tail contains trailing bytes");
  }
  return values;
}

std::uint32_t Reader::at(std::size_t index) const {
  if (index >= size()) {
    throw InvalidInputError("FastPFOR reader index is out of range");
  }
  const std::size_t block_index = index / kBlockSize;
  if (block_index < blocks_.size()) {
    return load_block(block_index)[index % kBlockSize];
  }
  const std::vector<std::uint32_t> tail = load_tail();
  return tail[index - blocks_.size() * kBlockSize];
}

std::size_t Reader::advance_to(std::uint32_t target) const {
  if (value_count_ == 0U) {
    return 0U;
  }

  const auto it = std::lower_bound(
      blocks_.begin(), blocks_.end(), target,
      [](const BlockEntry& entry, std::uint32_t value) {
        return entry.max_value < value;
      });

  if (it != blocks_.end()) {
    const std::size_t block_index =
        static_cast<std::size_t>(it - blocks_.begin());
    const std::uint32_t* values = load_block(block_index);
    for (std::uint32_t i = 0; i < kBlockSize; ++i) {
      if (values[i] >= target) {
        return block_index * kBlockSize + i;
      }
    }
    throw CorruptStreamException(
        "FastPFOR block directory maximum is inconsistent with its block");
  }

  const std::vector<std::uint32_t> tail = load_tail();
  if (!tail.empty()) {
    for (std::size_t i = 0; i < tail.size(); ++i) {
      if (tail[i] >= target) {
        return blocks_.size() * kBlockSize + i;
      }
    }
  }
  return size();
}

void Reader::decode_all(std::vector<std::uint32_t>& output) const {
  output.resize(size());
  if (output.empty()) {
    return;
  }
  for (std::size_t block_index = 0; block_index < blocks_.size();
       ++block_index) {
    const std::uint32_t* values = load_block(block_index);
    std::memcpy(output.data() + block_index * kBlockSize, values,
                kBlockSize * sizeof(std::uint32_t));
  }
  const std::vector<std::uint32_t> tail = load_tail();
  std::memcpy(output.data() + blocks_.size() * kBlockSize, tail.data(),
              tail.size() * sizeof(std::uint32_t));
}

}  // namespace fastpfor
