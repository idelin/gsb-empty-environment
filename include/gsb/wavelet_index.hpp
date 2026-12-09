#pragma once

#include <algorithm>
#include <bit>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <stdexcept>
#include <span>
#include <utility>
#include <vector>

namespace gsb {

inline constexpr unsigned WAVELET_MAX_BITS = 24;

struct TopKEntry {
    uint32_t symbol = 0;
    uint32_t frequency = 0;
};

// Static, immutable wavelet matrix.
//
// Storage per level is one packed 64-bit word array, one uint32 prefix sample
// every 256 bits, and two bytes of intra-block rank hints.  At corpus scale
// the complete resident index is about 1.1875x the tight B-bit packed input,
// leaving margin below the required 1.20x cap.  Query paths are const and
// perform no heap allocation.  TopK uses caller-provided output storage as a
// bounded heap and recursion depth is at most 24.
class WaveletIndex {
private:
    static constexpr size_t BLOCK_STRIDE = 38;
    static constexpr size_t BLOCK_WORDS_OFFSET = 0;
    static constexpr size_t BLOCK_PREFIX_OFFSET = 32;
    static constexpr size_t BLOCK_INTRA_OFFSET = 36;

    static uint64_t load_unaligned_u64(const uint8_t* pointer) noexcept {
        uint64_t value;
        std::memcpy(&value, pointer, sizeof(value));
        return value;
    }

    static uint32_t load_unaligned_u32(const uint8_t* pointer) noexcept {
        uint32_t value;
        std::memcpy(&value, pointer, sizeof(value));
        return value;
    }

    static uint16_t load_unaligned_u16(const uint8_t* pointer) noexcept {
        uint16_t value;
        std::memcpy(&value, pointer, sizeof(value));
        return value;
    }

    static void store_unaligned_u64(uint8_t* pointer, uint64_t value) noexcept {
        std::memcpy(pointer, &value, sizeof(value));
    }

    static void store_unaligned_u32(uint8_t* pointer, uint32_t value) noexcept {
        std::memcpy(pointer, &value, sizeof(value));
    }

    static void store_unaligned_u16(uint8_t* pointer, uint16_t value) noexcept {
        std::memcpy(pointer, &value, sizeof(value));
    }

    const uint8_t* block_data(unsigned depth, size_t block) const noexcept {
        return storage_.data() + depth * level_bytes_ + block * BLOCK_STRIDE;
    }

    void prefetch_rank_location(unsigned depth, size_t position,
                                size_t index_size) const noexcept {
#if defined(__GNUC__) || defined(__clang__)
        if (position == 0 || position >= index_size) {
            return;
        }
        const size_t block = position >> 8;
        const uint8_t* pointer = block_data(depth, block);
        const unsigned word_offset = static_cast<unsigned>((position >> 6) & 3U);
        __builtin_prefetch(pointer + BLOCK_PREFIX_OFFSET, 0, 3);
        __builtin_prefetch(pointer + static_cast<size_t>(word_offset) * 8, 0, 3);
#endif
    }

    struct TopKHeap {
        TopKEntry* entries;
        size_t capacity;
        size_t size = 0;
    };

    // One contiguous arena for all B levels.  Each level has block_count_
    // blocks of BLOCK_STRIDE bytes.
    std::vector<uint8_t> storage_;
    std::vector<uint32_t> zero_counts_;
    size_t block_count_ = 0;
    size_t level_bytes_ = 0;
    size_t size_ = 0;
    unsigned bits_ = 0;

    static uint64_t word_mask(unsigned bit_count) noexcept {
        if (bit_count == 0) {
            return ~uint64_t{0};
        }
        return (uint64_t{1} << bit_count) - 1;
    }

    static unsigned kth_set_bit(uint64_t word, unsigned wanted) noexcept {
        unsigned base = 0;
        uint64_t current = word;

        uint64_t low32 = current & 0xffffffffULL;
        unsigned count = static_cast<unsigned>(std::popcount(low32));
        if (wanted >= count) {
            wanted -= count;
            current >>= 32;
            base += 32;
        } else {
            current = low32;
        }

        uint64_t low16 = current & 0xffffULL;
        count = static_cast<unsigned>(std::popcount(low16));
        if (wanted >= count) {
            wanted -= count;
            current >>= 16;
            base += 16;
        } else {
            current = low16;
        }

        uint64_t low8 = current & 0xffULL;
        count = static_cast<unsigned>(std::popcount(low8));
        if (wanted >= count) {
            wanted -= count;
            current >>= 8;
            base += 8;
        } else {
            current = low8;
        }

        for (unsigned bit = 0; bit < 8; ++bit) {
            if ((current & (uint64_t{1} << bit)) != 0) {
                if (wanted == 0) {
                    return base + bit;
                }
                --wanted;
            }
        }
        return base + 63; // Unreachable for a valid k.
    }

    bool valid_range(size_t left, size_t right) const noexcept {
        return left <= right && right <= size_;
    }

    size_t rank_one_in_level(unsigned level_index, size_t position) const noexcept {
        if (level_index >= zero_counts_.size()) {
            return 0;
        }

        if (position > size_) {
            position = size_;
        }
        if (position == 0) {
            return 0;
        }
        if (position == size_) {
            return static_cast<size_t>(size_) - zero_counts_[level_index];
        }

        const size_t block = position >> 8;
        const size_t word_index = position >> 6;
        const size_t first_word = block * 4;
        const unsigned word_offset = static_cast<unsigned>(word_index - first_word);
        const uint8_t* block_pointer = block_data(level_index, block);
        uint32_t result = load_unaligned_u32(block_pointer + BLOCK_PREFIX_OFFSET);
        const uint16_t intra = load_unaligned_u16(block_pointer + BLOCK_INTRA_OFFSET);

        if (word_offset == 1) {
            result += static_cast<uint32_t>(intra & 0xffU);
        } else if (word_offset == 2) {
            result += static_cast<uint32_t>(intra & 0xffU);
            result += static_cast<uint32_t>(
                std::popcount(load_unaligned_u64(block_pointer + 8)));
        } else if (word_offset == 3) {
            result += static_cast<uint32_t>(intra >> 8);
        }

        const unsigned offset_in_word = static_cast<unsigned>(position & 63U);
        if (offset_in_word != 0) {
            result += static_cast<uint32_t>(
                std::popcount(load_unaligned_u64(
                    block_pointer + static_cast<size_t>(word_offset) * 8) &
                    word_mask(offset_in_word)));
        }
        return result;
    }

    size_t rank_zero_in_level(unsigned level_index, size_t position) const noexcept {
        if (level_index >= zero_counts_.size()) {
            return position;
        }
        if (position > size_) {
            position = size_;
        }
        return position - rank_one_in_level(level_index, position);
    }

    bool select_bit_in_level(unsigned level_index, bool want_one, uint32_t wanted,
                             size_t* position) const noexcept {
        if (position == nullptr || level_index >= zero_counts_.size() || size_ == 0) {
            return false;
        }
        const uint32_t zero_count = zero_counts_[level_index];
        const uint32_t one_total = static_cast<uint32_t>(size_) - zero_count;
        const uint32_t wanted_total = want_one ? one_total : zero_count;
        if (wanted >= wanted_total) {
            return false;
        }

        const size_t block_count = block_count_;
        size_t low = 0;
        size_t high = block_count;

        // Find the first fixed 256-bit block whose prefix count exceeds k.
        while (low < high) {
            const size_t middle = low + (high - low) / 2;
            const uint32_t block_prefix = load_unaligned_u32(
                block_data(level_index, middle) + BLOCK_PREFIX_OFFSET);
            uint32_t prefix_wanted;
            if (want_one) {
                prefix_wanted = block_prefix;
            } else {
                prefix_wanted = static_cast<uint32_t>(
                    (middle << 8) - block_prefix);
            }
            if (prefix_wanted > wanted) {
                high = middle;
            } else {
                low = middle + 1;
            }
        }

        if (low == 0) {
            return false;
        }
        const size_t block = low - 1;
        const uint32_t block_prefix = load_unaligned_u32(
            block_data(level_index, block) + BLOCK_PREFIX_OFFSET);
        uint32_t prefix_before_block;
        if (want_one) {
            prefix_before_block = block_prefix;
        } else {
            prefix_before_block = static_cast<uint32_t>(
                (block << 8) - block_prefix);
        }
        uint32_t local_wanted = wanted - prefix_before_block;

        const size_t first_word = block * 4;
        const size_t total_words = (size_ + 63) / 64;
        const size_t words_in_block = std::min<size_t>(4, total_words - first_word);
        const uint8_t* block_pointer = block_data(level_index, block);
        for (size_t word_offset = 0; word_offset < words_in_block; ++word_offset) {
            const size_t word_index = first_word + word_offset;
            uint64_t valid_mask = ~uint64_t{0};
            if (word_index + 1 == total_words && (size_ & 63U) != 0) {
                valid_mask = word_mask(static_cast<unsigned>(size_ & 63U));
            }
            const uint64_t packed_word =
                load_unaligned_u64(block_pointer + word_offset * 8);
            const uint64_t candidate_bits = want_one
                ? (packed_word & valid_mask)
                : (~packed_word & valid_mask);
            const uint32_t count = static_cast<uint32_t>(std::popcount(candidate_bits));
            if (local_wanted >= count) {
                local_wanted -= count;
                continue;
            }
            const unsigned bit = kth_set_bit(candidate_bits, local_wanted);
            *position = (word_index << 6) + bit;
            return true;
        }
        return false;
    }

    std::pair<size_t, size_t> map_value_path(uint32_t symbol, size_t left,
                                             size_t right) const noexcept {
        for (unsigned depth = 0; depth < bits_; ++depth) {
            const unsigned shift = bits_ - 1 - depth;
            const bool bit = ((symbol >> shift) & 1U) != 0;

            const size_t zero_left = rank_zero_in_level(depth, left);
            const size_t zero_right = rank_zero_in_level(depth, right);
            const size_t zero_count = zero_counts_[depth];

            if (!bit) {
                left = zero_left;
                right = zero_right;
            } else {
                left = zero_count + (left - zero_left);
                right = zero_count + (right - zero_right);
            }
        }
        return {left, right};
    }

    static bool entry_better(const TopKEntry& candidate,
                             const TopKEntry& current) noexcept {
        if (candidate.frequency != current.frequency) {
            return candidate.frequency > current.frequency;
        }
        return candidate.symbol < current.symbol;
    }

    static bool entry_worse(const TopKEntry& candidate,
                            const TopKEntry& current) noexcept {
        return entry_better(current, candidate);
    }

    static void heap_push_worst_root(TopKHeap& heap, TopKEntry entry) noexcept {
        size_t index = heap.size;
        heap.entries[index] = entry;
        ++heap.size;

        while (index > 0) {
            const size_t parent = (index - 1) / 2;
            if (!entry_worse(heap.entries[index], heap.entries[parent])) {
                break;
            }
            std::swap(heap.entries[index], heap.entries[parent]);
            index = parent;
        }
    }

    static void heap_replace_worst_root(TopKHeap& heap, TopKEntry entry) noexcept {
        heap.entries[0] = entry;
        size_t index = 0;

        while (true) {
            const size_t left = index * 2 + 1;
            const size_t right = left + 1;
            size_t worst = index;

            if (left < heap.size &&
                entry_worse(heap.entries[left], heap.entries[worst])) {
                worst = left;
            }
            if (right < heap.size &&
                entry_worse(heap.entries[right], heap.entries[worst])) {
                worst = right;
            }
            if (worst == index) {
                return;
            }
            std::swap(heap.entries[index], heap.entries[worst]);
            index = worst;
        }
    }

    void topk_visit(unsigned depth, size_t left, size_t right, uint32_t prefix,
                    TopKHeap& heap, size_t requested_k) const noexcept {
        if (left >= right) {
            return;
        }

        if (heap.size == requested_k) {
            const TopKEntry& worst = heap.entries[0];
            const TopKEntry potential{prefix, static_cast<uint32_t>(right - left)};
            if (!entry_better(potential, worst)) {
                return;
            }
        }

        if (depth == bits_) {
            const TopKEntry leaf{prefix, static_cast<uint32_t>(right - left)};
            if (heap.size < requested_k) {
                heap_push_worst_root(heap, leaf);
            } else if (entry_better(leaf, heap.entries[0])) {
                heap_replace_worst_root(heap, leaf);
            }
            return;
        }

        const unsigned shift = bits_ - 1 - depth;
        const size_t zero_count = zero_counts_[depth];
        const size_t zero_left = rank_zero_in_level(depth, left);
        const size_t zero_right = rank_zero_in_level(depth, right);
        const size_t one_left = zero_count + (left - zero_left);
        const size_t one_right = zero_count + (right - zero_right);

        struct Child {
            size_t left;
            size_t right;
            uint32_t prefix;
            size_t count;
        };
        Child children[2] = {
            {zero_left, zero_right, prefix, zero_right - zero_left},
            {one_left, one_right, prefix | (uint32_t{1} << shift),
             one_right - one_left},
        };

        // Heavier branches first build a strong threshold early.  Equal counts
        // retain bit-zero (smaller symbol range) first for deterministic ties.
        if (children[0].count < children[1].count) {
            std::swap(children[0], children[1]);
        }

        for (const Child& child : children) {
            if (child.count != 0) {
                topk_visit(depth + 1, child.left, child.right, child.prefix, heap,
                          requested_k);
            }
        }
    }

public:
    WaveletIndex() noexcept = default;

    WaveletIndex(std::span<const uint32_t> values, unsigned word_bits) {
        if (word_bits > WAVELET_MAX_BITS) {
            throw std::invalid_argument("WaveletIndex: word_bits must be <= 24");
        }

        const size_t n = values.size();
        size_ = n;
        bits_ = word_bits;

        if (word_bits == 0) {
            for (uint32_t value : values) {
                if (value != 0) {
                    throw std::invalid_argument(
                        "WaveletIndex: zero-bit vocabulary only contains symbol 0");
                }
            }
            return;
        }

        const uint32_t domain_limit = uint32_t{1} << word_bits;
        for (uint32_t value : values) {
            if (value >= domain_limit) {
                throw std::invalid_argument("WaveletIndex: value outside declared bit width");
            }
        }

        std::vector<uint32_t> buffer_a(n);
        std::vector<uint32_t> buffer_b(n);
        const uint32_t* input = values.data();
        uint32_t* output = buffer_a.data();
        block_count_ = (n + 255) / 256;
        level_bytes_ = block_count_ * BLOCK_STRIDE;
        storage_.assign(static_cast<size_t>(word_bits) * level_bytes_, 0);
        zero_counts_.resize(word_bits);

        for (unsigned depth = 0; depth < word_bits; ++depth) {
            const unsigned shift = word_bits - 1 - depth;
            const size_t word_count = (n + 63) / 64;
            std::vector<uint64_t> packed_bits(word_count, uint64_t{0});

            uint32_t one_total = 0;
            const uint32_t bit_mask = uint32_t{1} << shift;
            for (size_t i = 0; i < n; ++i) {
                if ((input[i] & bit_mask) != 0) {
                    packed_bits[i >> 6] |= uint64_t{1} << (i & 63U);
                    ++one_total;
                }
            }

            zero_counts_[depth] = static_cast<uint32_t>(n - one_total);
            uint8_t* level_storage =
                storage_.data() + static_cast<size_t>(depth) * level_bytes_;

            uint32_t prefix_ones = 0;
            for (size_t block = 0; block < block_count_; ++block) {
                uint8_t* block_pointer = level_storage + block * BLOCK_STRIDE;
                store_unaligned_u32(block_pointer + BLOCK_PREFIX_OFFSET, prefix_ones);
                const size_t first_word = block * 4;
                const size_t last_word = std::min(word_count, first_word + 4);
                uint32_t word_popcounts[4] = {0, 0, 0, 0};
                for (size_t word_offset = 0; first_word + word_offset < last_word;
                     ++word_offset) {
                    const size_t word_index = first_word + word_offset;
                    const uint64_t word_value = packed_bits[word_index];
                    const uint32_t popcount_value = static_cast<uint32_t>(
                        std::popcount(word_value));
                    word_popcounts[word_offset] = popcount_value;
                    store_unaligned_u64(block_pointer + word_offset * 8, word_value);
                    prefix_ones += popcount_value;
                }
                const uint32_t prefix_before_offset3 =
                    word_popcounts[0] + word_popcounts[1] + word_popcounts[2];
                store_unaligned_u16(
                    block_pointer + BLOCK_INTRA_OFFSET,
                    static_cast<uint16_t>(
                        word_popcounts[0] | (prefix_before_offset3 << 8)));
            }

            uint32_t zero_position = 0;
            uint32_t one_position = zero_counts_[depth];
            for (size_t i = 0; i < n; ++i) {
                if ((input[i] & bit_mask) == 0) {
                    output[zero_position++] = input[i];
                } else {
                    output[one_position++] = input[i];
                }
            }

            input = output;
            output = (output == buffer_a.data()) ? buffer_b.data() : buffer_a.data();
        }
    }

    WaveletIndex(const uint32_t* data, size_t count, unsigned word_bits)
        : WaveletIndex(std::span<const uint32_t>(data, count), word_bits) {}

    static WaveletIndex infer_bit_width(std::span<const uint32_t> values) {
        unsigned required = 0;
        for (uint32_t value : values) {
            required = std::max(required, static_cast<unsigned>(std::bit_width(value)));
        }
        if (required == 0) {
            required = 1;
        }
        return WaveletIndex(values, required);
    }

    [[nodiscard]] bool empty() const noexcept { return size_ == 0; }
    [[nodiscard]] size_t size() const noexcept { return size_; }
    [[nodiscard]] unsigned bits() const noexcept { return bits_; }
    [[nodiscard]] unsigned levels() const noexcept {
        return static_cast<unsigned>(zero_counts_.size());
    }

    // Exact tight bit-packed input volume for the declared vocabulary width.
    [[nodiscard]] size_t packed_bytes() const noexcept {
        return (size_ * bits_ + 7) / 8;
    }

    // Resident heap and index-object space attributed to the immutable index.
    [[nodiscard]] size_t footprint_bytes() const noexcept {
        size_t total = sizeof(WaveletIndex);
        total += storage_.capacity() * sizeof(uint8_t);
        total += zero_counts_.capacity() * sizeof(uint32_t);
        return total;
    }

    [[nodiscard]] double footprint_ratio() const noexcept {
        const size_t packed = packed_bytes();
        return packed == 0 ? 0.0 : static_cast<double>(footprint_bytes()) /
                                    static_cast<double>(packed);
    }

    // Primitive one-count rank on one packed level.  Positions are exclusive
    // bit offsets in [0, size]; out-of-range endpoints are clamped.
    [[nodiscard]] size_t rank_one(unsigned level_index, size_t position) const noexcept {
        return rank_one_in_level(level_index, position);
    }

    [[nodiscard]] size_t rank_zero(unsigned level_index, size_t position) const noexcept {
        return rank_zero_in_level(level_index, position);
    }

    // Number of occurrences of symbol in [left, right).
    [[nodiscard]] uint32_t rank_symbol_range(uint32_t symbol, size_t left,
                                             size_t right) const noexcept {
        if (!valid_range(left, right)) {
            return 0;
        }
        if (bits_ == 0) {
            return symbol == 0 ? static_cast<uint32_t>(right - left) : 0;
        }
        const uint32_t domain_limit = uint32_t{1} << bits_;
        if (symbol >= domain_limit) {
            return 0;
        }
        const auto [mapped_left, mapped_right] = map_value_path(symbol, left, right);
        return static_cast<uint32_t>(mapped_right - mapped_left);
    }

    // Number of occurrences of symbol in prefix [0, position).
    [[nodiscard]] uint32_t rank_prefix(uint32_t symbol, size_t position) const noexcept {
        if (position > size_) {
            position = size_;
        }
        return rank_symbol_range(symbol, 0, position);
    }

    // Zero-based k-th occurrence of symbol in original sequence order.
    [[nodiscard]] bool select(uint32_t symbol, uint64_t occurrence,
                              size_t* position) const noexcept {
        if (position == nullptr) {
            return false;
        }
        if (bits_ == 0) {
            if (symbol != 0 || occurrence >= size_) {
                return false;
            }
            *position = static_cast<size_t>(occurrence);
            return true;
        }
        const uint32_t domain_limit = uint32_t{1} << bits_;
        if (symbol >= domain_limit) {
            return false;
        }

        const auto [block_left, block_right] = map_value_path(symbol, 0, size_);
        const size_t frequency = block_right - block_left;
        if (occurrence >= frequency) {
            return false;
        }

        size_t current = block_left + static_cast<size_t>(occurrence);
        for (unsigned depth = bits_; depth-- > 0;) {
            const uint32_t zero_count = zero_counts_[depth];
            if (current < zero_count) {
                if (!select_bit_in_level(depth, false,
                                          static_cast<uint32_t>(current), &current)) {
                    return false;
                }
            } else {
                const uint32_t local =
                    static_cast<uint32_t>(current - zero_count);
                if (!select_bit_in_level(depth, true, local, &current)) {
                    return false;
                }
            }
        }
        *position = current;
        return true;
    }

    // Zero-based k-th smallest value in [left, right).
    [[nodiscard]] bool range_kth(size_t left, size_t right, size_t k,
                                 uint32_t* result) const noexcept {
        if (result == nullptr || !valid_range(left, right)) {
            return false;
        }
        const size_t interval_size = right - left;
        if (k >= interval_size) {
            return false;
        }
        if (bits_ == 0) {
            *result = 0;
            return true;
        }

        size_t mapped_left = left;
        size_t mapped_right = right;
        size_t remaining_k = k;
        uint32_t value = 0;

        for (unsigned depth = 0; depth < bits_; ++depth) {
            const unsigned shift = bits_ - 1 - depth;
            const size_t zero_count = zero_counts_[depth];
            const size_t zero_left = rank_zero_in_level(depth, mapped_left);
            const size_t zero_right = rank_zero_in_level(depth, mapped_right);
            const size_t zero_count_in_interval = zero_right - zero_left;

            if (remaining_k < zero_count_in_interval) {
                mapped_left = zero_left;
                mapped_right = zero_right;
            } else {
                remaining_k -= zero_count_in_interval;
                value |= uint32_t{1} << shift;
                mapped_left = zero_count + (mapped_left - zero_left);
                mapped_right = zero_count + (mapped_right - zero_right);
            }
            if (depth + 1 < bits_) {
                prefetch_rank_location(depth + 1, mapped_left, size_);
                prefetch_rank_location(depth + 1, mapped_right, size_);
            }
        }
        *result = value;
        return true;
    }

    // Number of values in [left,right) that are less than exclusive_upper.
    // exclusive_upper may equal 2^bits for the full declared domain.
    [[nodiscard]] size_t count_less_than(size_t left, size_t right,
                                         uint32_t exclusive_upper) const noexcept {
        if (!valid_range(left, right)) {
            return 0;
        }
        if (bits_ == 0) {
            return exclusive_upper > 0 ? right - left : 0;
        }
        const uint32_t domain_limit = uint32_t{1} << bits_;
        if (exclusive_upper >= domain_limit) {
            return right - left;
        }
        if (exclusive_upper == 0) {
            return 0;
        }

        size_t mapped_left = left;
        size_t mapped_right = right;
        size_t less = 0;

        for (unsigned depth = 0; depth < bits_; ++depth) {
            const unsigned shift = bits_ - 1 - depth;
            const bool target_bit = ((exclusive_upper >> shift) & 1U) != 0;
            const size_t zero_count = zero_counts_[depth];
            const size_t zero_left = rank_zero_in_level(depth, mapped_left);
            const size_t zero_right = rank_zero_in_level(depth, mapped_right);

            if (target_bit) {
                less += zero_right - zero_left;
                mapped_left = zero_count + (mapped_left - zero_left);
                mapped_right = zero_count + (mapped_right - zero_right);
            } else {
                mapped_left = zero_left;
                mapped_right = zero_right;
            }
        }
        return less;
    }

    // Inclusive value rectangle count: symbols in [value_low, value_high].
    [[nodiscard]] uint32_t range_value_count(size_t left, size_t right,
                                             uint32_t value_low,
                                             uint32_t value_high) const noexcept {
        if (!valid_range(left, right) || value_low > value_high) {
            return 0;
        }
        if (bits_ == 0) {
            return value_low == 0 ? static_cast<uint32_t>(right - left) : 0;
        }

        const uint32_t domain_limit = uint32_t{1} << bits_;
        if (value_low >= domain_limit) {
            return 0;
        }
        const uint32_t exclusive_high =
            value_high >= domain_limit - 1 ? domain_limit : value_high + 1;

        const size_t below_high =
            count_less_than(left, right, exclusive_high);
        const size_t below_low = count_less_than(left, right, value_low);
        return static_cast<uint32_t>(below_high - below_low);
    }

    // Exact top-K frequent symbols in [left,right).  Results are ordered by
    // frequency descending and symbol ascending on ties.  `output` must point
    // to at least `capacity` entries; at most min(k, capacity) entries are
    // written.  The query allocates nothing and uses only this caller storage
    // plus a 24-frame recursion stack.
    [[nodiscard]] size_t range_topk(size_t left, size_t right, size_t k,
                                    TopKEntry* output, size_t capacity) const noexcept {
        if (output == nullptr || capacity == 0 || k == 0 || !valid_range(left, right)) {
            return 0;
        }
        k = std::min(k, capacity);

        if (bits_ == 0) {
            if (right == left) {
                return 0;
            }
            output[0] = TopKEntry{0, static_cast<uint32_t>(right - left)};
            return 1;
        }

        TopKHeap heap{output, capacity, 0};
        topk_visit(0, left, right, 0, heap, k);
        std::sort(output, output + heap.size, entry_better);
        return heap.size;
    }

    [[nodiscard]] size_t range_topk(size_t left, size_t right, size_t k,
                                   std::span<TopKEntry> output) const noexcept {
        return range_topk(left, right, k, output.data(), output.size());
    }
};

} // namespace gsb
