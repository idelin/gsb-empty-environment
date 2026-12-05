#pragma once

#include "cbt/types.hpp"

#include <cstdint>
#include <vector>

namespace cbt {

class DirtyBitmap {
public:
    DirtyBitmap(uint64_t volume_size, uint32_t block_size);

    uint64_t volumeSize() const noexcept;
    uint32_t blockSize() const noexcept;
    uint64_t blockCount() const noexcept;
    std::size_t wordCount() const noexcept;

    bool isBlockDirty(uint64_t block) const;
    bool isBlockZero(uint64_t block) const;

    void markWrite(uint64_t offset, uint64_t length);
    void markTrim(uint64_t offset, uint64_t length);
    void markZeroRange(uint64_t offset, uint64_t length);
    void markAllData();
    void markAllZero();

    void resizeVolume(uint64_t new_volume_size);
    void markExpansion(uint64_t old_volume_size, uint64_t new_volume_size);

    // this is the later interval; earlier dirty bits are OR-merged and the
    // later block kind wins when both intervals touched the same block.
    void mergeFromEarlier(const DirtyBitmap& earlier);

    // Append a chronologically later bitmap to this accumulator.
    void appendLater(const DirtyBitmap& later);

    std::vector<ChangeRange> buildRanges() const;

    std::vector<uint8_t> serialize() const;
    static DirtyBitmap deserialize(const std::vector<uint8_t>& bytes);

    const std::vector<uint64_t>& dirtyWords() const noexcept;
    const std::vector<uint64_t>& zeroWords() const noexcept;

private:
    enum class BlockState : uint8_t {
        Clean = 0,
        Data = 1,
        Zero = 2,
    };

    uint64_t blockStart(uint64_t block) const;
    uint64_t blockEndExclusive(uint64_t block) const;
    void markRange(uint64_t offset, uint64_t length, BlockState state);
    void setBlockState(uint64_t block, BlockState state);
    BlockState blockState(uint64_t block) const;
    void allocateWords();

    uint64_t volume_size_;
    uint32_t block_size_;
    uint64_t block_count_;
    std::vector<uint64_t> dirty_words_;
    std::vector<uint64_t> zero_words_;
};

} // namespace cbt
