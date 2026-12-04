#ifndef FASTPFOR_FASTPFOR_H_
#define FASTPFOR_FASTPFOR_H_

#include <array>
#include <cstddef>
#include <cstdint>
#include <stdexcept>
#include <vector>

namespace fastpfor {

inline constexpr std::size_t kBlockSize = 128;

enum class DeltaMode : std::uint8_t {
  kRaw = 0,
  kDelta1 = 1,
};

struct FastPFORError : std::runtime_error {
  explicit FastPFORError(const char* message) : std::runtime_error(message) {}
};

struct CorruptStreamException : FastPFORError {
  explicit CorruptStreamException(const char* message) : FastPFORError(message) {}
};

struct InvalidInputError : FastPFORError {
  explicit InvalidInputError(const char* message) : FastPFORError(message) {}
};

struct OutputTooSmallError : FastPFORError {
  explicit OutputTooSmallError(const char* message) : FastPFORError(message) {}
};

struct BlockPlan {
  unsigned main_width;
  unsigned patch_width;
  std::uint32_t exception_count;
  unsigned max_width;
};

BlockPlan plan_block(const std::uint32_t* values, std::size_t count) noexcept;

std::size_t max_compressed_size(std::size_t count, DeltaMode mode) noexcept;

std::vector<std::uint8_t> encode(const std::uint32_t* data,
                                 std::size_t count,
                                 DeltaMode mode);

std::vector<std::uint8_t> encode(const std::vector<std::uint32_t>& data,
                                 DeltaMode mode);

std::size_t encode(const std::uint32_t* data,
                   std::size_t count,
                   DeltaMode mode,
                   std::uint8_t* output,
                   std::size_t output_size);

std::vector<std::uint32_t> decode(const std::uint8_t* stream,
                                  std::size_t stream_size);

void decode(const std::uint8_t* stream,
            std::size_t stream_size,
            std::vector<std::uint32_t>& output);

class Reader {
 public:
  Reader(const std::uint8_t* stream, std::size_t stream_size);

  std::size_t size() const noexcept;
  bool delta1() const noexcept;

  std::uint32_t at(std::size_t index) const;

  std::size_t advance_to(std::uint32_t target) const;

  void decode_all(std::vector<std::uint32_t>& output) const;

 private:
  struct BlockEntry {
    std::uint64_t offset;
    std::uint32_t max_value;
  };

  const std::uint32_t* load_block(std::size_t block_index) const;
  std::vector<std::uint32_t> load_tail() const;

  const std::uint8_t* stream_;
  std::size_t stream_size_;
  std::uint32_t flags_;
  std::uint64_t value_count_;
  std::vector<BlockEntry> blocks_;
  std::uint64_t tail_offset_;
  std::uint32_t tail_prefix_;

  mutable std::size_t cached_block_;
  mutable std::array<std::uint32_t, kBlockSize> cached_values_;
};

}  // namespace fastpfor

#endif
