#include "cbt/dirty_bitmap.hpp"
#include "cbt/persistence_format.hpp"

#include <cstring>
#include <limits>
#include <stdexcept>

namespace cbt {
namespace {

void appendLittleEndian32(std::vector<uint8_t>& output, uint32_t value) {
    uint8_t bytes[4] = {};
    persistence::writeLittleEndian32(bytes, value);
    output.insert(output.end(), bytes, bytes + sizeof(bytes));
}

void appendLittleEndian64(std::vector<uint8_t>& output, uint64_t value) {
    uint8_t bytes[8] = {};
    persistence::writeLittleEndian64(bytes, value);
    output.insert(output.end(), bytes, bytes + sizeof(bytes));
}

uint32_t readLittleEndian32At(const std::vector<uint8_t>& input, std::size_t& position) {
    if (position + sizeof(uint32_t) > input.size()) {
        throw CbtPersistenceError("truncated DirtyBitmap serialization");
    }
    const uint32_t value = persistence::readLittleEndian32(input.data() + position);
    position += sizeof(uint32_t);
    return value;
}

uint64_t readLittleEndian64At(const std::vector<uint8_t>& input, std::size_t& position) {
    if (position + sizeof(uint64_t) > input.size()) {
        throw CbtPersistenceError("truncated DirtyBitmap serialization");
    }
    const uint64_t value = persistence::readLittleEndian64(input.data() + position);
    position += sizeof(uint64_t);
    return value;
}

uint64_t calculateBlockCount(uint64_t volume_size, uint32_t block_size) {
    if (volume_size == 0) {
        throw CbtError("volume size must be non-zero");
    }
    if (block_size == 0) {
        throw CbtError("block size must be non-zero");
    }
    return (volume_size - 1) / static_cast<uint64_t>(block_size) + 1ULL;
}

uint64_t calculateWordCount(uint64_t block_count) {
    return block_count / 64ULL + ((block_count % 64ULL) == 0ULL ? 0ULL : 1ULL);
}

} // namespace

DirtyBitmap::DirtyBitmap(uint64_t volume_size, uint32_t block_size)
    : volume_size_(volume_size),
      block_size_(block_size),
      block_count_(calculateBlockCount(volume_size, block_size)) {
    allocateWords();
}

uint64_t DirtyBitmap::volumeSize() const noexcept {
    return volume_size_;
}

uint32_t DirtyBitmap::blockSize() const noexcept {
    return block_size_;
}

uint64_t DirtyBitmap::blockCount() const noexcept {
    return block_count_;
}

std::size_t DirtyBitmap::wordCount() const noexcept {
    return dirty_words_.size();
}

const std::vector<uint64_t>& DirtyBitmap::dirtyWords() const noexcept {
    return dirty_words_;
}

const std::vector<uint64_t>& DirtyBitmap::zeroWords() const noexcept {
    return zero_words_;
}

void DirtyBitmap::allocateWords() {
    const uint64_t word_count = calculateWordCount(block_count_);
    dirty_words_.assign(static_cast<std::size_t>(word_count), 0ULL);
    zero_words_.assign(static_cast<std::size_t>(word_count), 0ULL);
}

uint64_t DirtyBitmap::blockStart(uint64_t block) const {
    const uint64_t block_size = static_cast<uint64_t>(block_size_);
    if (block != 0ULL &&
        block_size > std::numeric_limits<uint64_t>::max() / block) {
        throw CbtError("block offset exceeds uint64 range");
    }
    return block * block_size;
}

uint64_t DirtyBitmap::blockEndExclusive(uint64_t block) const {
    if (block == std::numeric_limits<uint64_t>::max()) {
        throw CbtError("block end exceeds uint64 range");
    }
    const uint64_t next_block = block + 1ULL;
    const uint64_t block_size = static_cast<uint64_t>(block_size_);
    if (block_size > std::numeric_limits<uint64_t>::max() / next_block) {
        throw CbtError("block end exceeds uint64 range");
    }
    return next_block * block_size;
}

DirtyBitmap::BlockState DirtyBitmap::blockState(uint64_t block) const {
    if (block >= block_count_) {
        throw CbtError("block index out of range");
    }
    const std::size_t word_index = static_cast<std::size_t>(block / 64ULL);
    const uint64_t mask = 1ULL << (block % 64ULL);
    const bool dirty = (dirty_words_[word_index] & mask) != 0ULL;
    if (!dirty) {
        return BlockState::Clean;
    }
    const bool zero = (zero_words_[word_index] & mask) != 0ULL;
    return zero ? BlockState::Zero : BlockState::Data;
}

bool DirtyBitmap::isBlockDirty(uint64_t block) const {
    return blockState(block) != BlockState::Clean;
}

bool DirtyBitmap::isBlockZero(uint64_t block) const {
    return blockState(block) == BlockState::Zero;
}

void DirtyBitmap::setBlockState(uint64_t block, BlockState state) {
    if (block >= block_count_) {
        throw CbtError("block index out of range");
    }
    const std::size_t word_index = static_cast<std::size_t>(block / 64ULL);
    const uint64_t mask = 1ULL << (block % 64ULL);

    switch (state) {
    case BlockState::Clean:
        dirty_words_[word_index] &= ~mask;
        zero_words_[word_index] &= ~mask;
        break;
    case BlockState::Data:
        dirty_words_[word_index] |= mask;
        zero_words_[word_index] &= ~mask;
        break;
    case BlockState::Zero:
        dirty_words_[word_index] |= mask;
        zero_words_[word_index] |= mask;
        break;
    }
}

void DirtyBitmap::markRange(uint64_t offset, uint64_t length, BlockState state) {
    if (length == 0) {
        return;
    }
    if (offset > volume_size_ || length > volume_size_ - offset) {
        throw CbtError("byte range exceeds tracked volume");
    }

    const uint64_t first_block = offset / static_cast<uint64_t>(block_size_);
    const uint64_t last_block = (offset + length - 1ULL) /
                                static_cast<uint64_t>(block_size_);
    for (uint64_t block = first_block; block <= last_block; ++block) {
        setBlockState(block, state);
        if (block == last_block) {
            break;
        }
    }
}

void DirtyBitmap::markWrite(uint64_t offset, uint64_t length) {
    markRange(offset, length, BlockState::Data);
}

void DirtyBitmap::markTrim(uint64_t offset, uint64_t length) {
    markRange(offset, length, BlockState::Zero);
}

void DirtyBitmap::markZeroRange(uint64_t offset, uint64_t length) {
    markRange(offset, length, BlockState::Zero);
}

void DirtyBitmap::markAllData() {
    dirty_words_.assign(dirty_words_.size(), std::numeric_limits<uint64_t>::max());
    zero_words_.assign(zero_words_.size(), 0ULL);
    const uint64_t tail_bits = block_count_ % 64ULL;
    if (tail_bits != 0ULL) {
        dirty_words_.back() &= (1ULL << tail_bits) - 1ULL;
    }
}

void DirtyBitmap::markAllZero() {
    dirty_words_.assign(dirty_words_.size(), std::numeric_limits<uint64_t>::max());
    zero_words_.assign(zero_words_.size(), std::numeric_limits<uint64_t>::max());
    const uint64_t tail_bits = block_count_ % 64ULL;
    const uint64_t tail_mask = (tail_bits == 0ULL)
                                   ? std::numeric_limits<uint64_t>::max()
                                   : ((1ULL << tail_bits) - 1ULL);
    if (tail_bits != 0ULL) {
        dirty_words_.back() &= tail_mask;
        zero_words_.back() &= tail_mask;
    }
}

void DirtyBitmap::resizeVolume(uint64_t new_volume_size) {
    if (new_volume_size < volume_size_) {
        throw CbtError("DirtyBitmap does not support shrinking");
    }
    if (new_volume_size == volume_size_) {
        return;
    }

    volume_size_ = new_volume_size;
    const uint64_t new_block_count = calculateBlockCount(volume_size_, block_size_);
    if (new_block_count <= block_count_) {
        return;
    }

    block_count_ = new_block_count;
    const uint64_t new_word_count = calculateWordCount(block_count_);
    dirty_words_.resize(static_cast<std::size_t>(new_word_count), 0ULL);
    zero_words_.resize(static_cast<std::size_t>(new_word_count), 0ULL);
}

void DirtyBitmap::markExpansion(uint64_t old_volume_size, uint64_t new_volume_size) {
    if (new_volume_size < old_volume_size) {
        throw CbtError("expansion size must not shrink");
    }
    resizeVolume(new_volume_size);

    const uint64_t old_block_count =
        (old_volume_size == 0ULL)
            ? 0ULL
            : calculateBlockCount(old_volume_size, block_size_);

    for (uint64_t block = old_block_count; block < block_count_; ++block) {
        setBlockState(block, BlockState::Zero);
    }

    if (old_volume_size != 0ULL && old_volume_size % static_cast<uint64_t>(block_size_) != 0ULL) {
        const uint64_t boundary_block = old_block_count - 1ULL;
        if (blockState(boundary_block) == BlockState::Clean) {
            setBlockState(boundary_block, BlockState::Data);
        }
    }
}

void DirtyBitmap::mergeFromEarlier(const DirtyBitmap& earlier) {
    if (block_size_ != earlier.block_size_) {
        throw CbtError("cannot merge bitmaps with different block sizes");
    }
    if (earlier.block_count_ > block_count_) {
        resizeVolume(earlier.volume_size_);
    }

    for (uint64_t block = 0; block < earlier.block_count_; ++block) {
        const BlockState source_state = earlier.blockState(block);
        if (source_state == BlockState::Clean) {
            continue;
        }
        const BlockState target_state = blockState(block);
        if (target_state == BlockState::Clean) {
            setBlockState(block, source_state);
        }
        // A dirty target represents a later interval. Its kind is the newest
        // operation in the chronological sequence and therefore wins.
    }
}

void DirtyBitmap::appendLater(const DirtyBitmap& later) {
    if (block_size_ != later.block_size_) {
        throw CbtError("cannot merge bitmaps with different block sizes");
    }
    if (later.block_count_ > block_count_) {
        resizeVolume(later.volume_size_);
    }

    for (uint64_t block = 0; block < later.block_count_; ++block) {
        const BlockState later_state = later.blockState(block);
        if (later_state != BlockState::Clean) {
            setBlockState(block, later_state);
        }
    }
}

std::vector<ChangeRange> DirtyBitmap::buildRanges() const {
    std::vector<ChangeRange> ranges;
    if (block_count_ == 0ULL) {
        return ranges;
    }

    uint64_t run_start = 0;
    BlockState run_state = blockState(0);

    for (uint64_t block = 1; block <= block_count_; ++block) {
        const BlockState next_state =
            (block == block_count_) ? BlockState::Clean : blockState(block);
        if (next_state == run_state) {
            continue;
        }

        if (run_state != BlockState::Clean) {
            const uint64_t first_block = run_start;
            const uint64_t last_block = block - 1ULL;
            const uint64_t offset = blockStart(first_block);
            const uint64_t end_exclusive =
                (last_block == block_count_ - 1ULL)
                    ? volume_size_
                    : blockEndExclusive(last_block);
            ranges.push_back(ChangeRange{
                offset,
                end_exclusive - offset,
                run_state == BlockState::Zero,
            });
        }

        run_start = block;
        run_state = next_state;
    }

    return ranges;
}

std::vector<uint8_t> DirtyBitmap::serialize() const {
    std::vector<uint8_t> bytes;
    bytes.reserve(24 + dirty_words_.size() * sizeof(uint64_t) +
                  zero_words_.size() * sizeof(uint64_t));
    appendLittleEndian64(bytes, volume_size_);
    appendLittleEndian32(bytes, block_size_);
    appendLittleEndian64(bytes, block_count_);
    appendLittleEndian64(bytes, static_cast<uint64_t>(dirty_words_.size()));
    appendLittleEndian64(bytes, static_cast<uint64_t>(zero_words_.size()));
    for (uint64_t word : dirty_words_) {
        appendLittleEndian64(bytes, word);
    }
    for (uint64_t word : zero_words_) {
        appendLittleEndian64(bytes, word);
    }
    return bytes;
}

DirtyBitmap DirtyBitmap::deserialize(const std::vector<uint8_t>& bytes) {
    std::size_t position = 0;
    const uint64_t volume_size = readLittleEndian64At(bytes, position);
    const uint32_t block_size = readLittleEndian32At(bytes, position);
    const uint64_t block_count = readLittleEndian64At(bytes, position);
    const uint64_t dirty_word_count = readLittleEndian64At(bytes, position);
    const uint64_t zero_word_count = readLittleEndian64At(bytes, position);

    DirtyBitmap bitmap(volume_size, block_size);
    const uint64_t expected_word_count = calculateWordCount(block_count);
    if (block_count != bitmap.blockCount() ||
        dirty_word_count != expected_word_count ||
        zero_word_count != expected_word_count) {
        throw CbtPersistenceError("invalid DirtyBitmap header");
    }

    for (std::size_t i = 0; i < bitmap.dirty_words_.size(); ++i) {
        bitmap.dirty_words_[i] = readLittleEndian64At(bytes, position);
    }
    for (std::size_t i = 0; i < bitmap.zero_words_.size(); ++i) {
        bitmap.zero_words_[i] = readLittleEndian64At(bytes, position);
    }
    if (position != bytes.size()) {
        throw CbtPersistenceError("trailing bytes in DirtyBitmap serialization");
    }
    return bitmap;
}

const char* recoveryStatusName(RecoveryStatus status) {
    switch (status) {
    case RecoveryStatus::CleanShutdown:
        return "clean-shutdown";
    case RecoveryStatus::UnsafeInUseInvalidated:
        return "unsafe-in-use-invalidated";
    case RecoveryStatus::ChecksumInvalidated:
        return "checksum-invalidated";
    }
    return "unknown";
}

} // namespace cbt
