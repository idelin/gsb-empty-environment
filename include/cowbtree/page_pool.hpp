#pragma once

#include <array>
#include <cstdint>
#include <queue>
#include <vector>

#include "cowbtree/page_format.hpp"

namespace cowbtree {

class PagePool {
public:
    explicit PagePool(uint32_t page_count);

    uint32_t capacity() const noexcept { return page_count_; }
    uint32_t free_page_count() const noexcept;
    bool is_free(uint32_t page_id) const noexcept;
    bool is_allocated(uint32_t page_id) const noexcept;
    std::vector<uint64_t> free_bitmap_words() const;

    uint32_t allocate(uint64_t generation);
    void write_node(uint32_t page_id, const Node& node, uint64_t generation);
    Node read_node(uint32_t page_id) const;
    uint64_t generation_of(uint32_t page_id) const noexcept;
    const std::array<uint8_t, PAGE_SIZE>& raw_page(uint32_t page_id) const;

    void add_reference(uint32_t page_id);
    void release_reference(uint32_t page_id);
    int64_t reference_count(uint32_t page_id) const;
    std::size_t pending_reclaim_count() const noexcept;
    void drain_reclaim_queue();
    void discard_orphan_node(uint32_t page_id);
    void abort_generation(uint64_t generation);

private:
    class FreeBitmap {
    public:
        explicit FreeBitmap(uint32_t page_count);

        bool allocate(uint32_t& page_id);
        void release(uint32_t page_id);
        bool is_free(uint32_t page_id) const;
        uint32_t free_count() const noexcept { return free_count_; }
        std::vector<uint64_t> words() const { return words_; }

    private:
        std::vector<uint64_t> words_;
        uint32_t page_count_;
        uint32_t free_count_;
    };

    void free_page(uint32_t page_id);
    void validate_page_id(uint32_t page_id) const;

    uint32_t page_count_;
    std::vector<std::array<uint8_t, PAGE_SIZE>> pages_;
    FreeBitmap free_bitmap_;
    std::vector<int64_t> reference_counts_;
    std::queue<uint32_t> reclaim_queue_;
};

}  // namespace cowbtree
