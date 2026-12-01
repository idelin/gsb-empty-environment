#include "cowbtree/page_pool.hpp"

#include <algorithm>
#include <string>

#include "cowbtree/errors.hpp"

namespace cowbtree {

PagePool::FreeBitmap::FreeBitmap(uint32_t page_count)
    : words_((static_cast<std::size_t>(page_count) + 63U) / 64U, ~0ULL),
      page_count_(page_count),
      free_count_(page_count) {
    if (page_count == 0U) {
        throw CowBTreeError("page pool requires at least one page");
    }
    const uint32_t remainder = page_count % 64U;
    if (remainder != 0U) {
        words_.back() &= (1ULL << remainder) - 1ULL;
    }
}

bool PagePool::FreeBitmap::allocate(uint32_t& page_id) {
    for (std::size_t word_index = 0; word_index < words_.size(); ++word_index) {
        const uint64_t word = words_[word_index];
        if (word == 0ULL) {
            continue;
        }
        const unsigned bit = static_cast<unsigned>(__builtin_ctzll(word));
        const uint64_t candidate = word_index * 64ULL + static_cast<uint64_t>(bit);
        if (candidate >= page_count_) {
            return false;
        }
        page_id = static_cast<uint32_t>(candidate);
        words_[word_index] = word & (word - 1ULL);
        --free_count_;
        return true;
    }
    return false;
}

void PagePool::FreeBitmap::release(uint32_t page_id) {
    if (page_id >= page_count_) {
        throw CowBTreeError("cannot release invalid page id");
    }
    const std::size_t word_index = page_id / 64U;
    const uint64_t bit = 1ULL << (page_id % 64U);
    if ((words_[word_index] & bit) != 0ULL) {
        throw CowBTreeError("page is already free");
    }
    words_[word_index] |= bit;
    ++free_count_;
}

bool PagePool::FreeBitmap::is_free(uint32_t page_id) const {
    if (page_id >= page_count_) {
        return false;
    }
    return (words_[page_id / 64U] & (1ULL << (page_id % 64U))) != 0ULL;
}

PagePool::PagePool(uint32_t page_count)
    : page_count_(page_count),
      pages_(page_count),
      free_bitmap_(page_count),
      reference_counts_(page_count, 0) {
    for (auto& page : pages_) {
        page.fill(0);
    }
}

uint32_t PagePool::free_page_count() const noexcept {
    return free_bitmap_.free_count();
}

bool PagePool::is_free(uint32_t page_id) const noexcept {
    return free_bitmap_.is_free(page_id);
}

bool PagePool::is_allocated(uint32_t page_id) const noexcept {
    return page_id < page_count_ && !free_bitmap_.is_free(page_id);
}

std::vector<uint64_t> PagePool::free_bitmap_words() const {
    return free_bitmap_.words();
}

void PagePool::validate_page_id(uint32_t page_id) const {
    if (page_id >= page_count_) {
        throw CowBTreeError("page id out of range");
    }
}

uint32_t PagePool::allocate(uint64_t generation) {
    uint32_t page_id = INVALID_PAGE;
    if (!free_bitmap_.allocate(page_id)) {
        throw PagePoolExhausted("fixed 4096-byte page pool is exhausted");
    }
    (void)generation;
    pages_[page_id].fill(0);
    reference_counts_[page_id] = 0;
    return page_id;
}

void PagePool::write_node(uint32_t page_id, const Node& node,
                          uint64_t generation) {
    validate_page_id(page_id);
    if (free_bitmap_.is_free(page_id)) {
        throw CowBTreeError("cannot write to a free page");
    }
    encode_node(pages_[page_id].data(), page_id, generation, node);
}

Node PagePool::read_node(uint32_t page_id) const {
    validate_page_id(page_id);
    if (free_bitmap_.is_free(page_id)) {
        throw CowBTreeError("cannot read a free page");
    }
    uint64_t generation = 0;
    Node node = decode_node(pages_[page_id].data(), page_id, &generation);
    for (uint32_t child : node.children) {
        if (child >= page_count_) {
            throw PageFormatError("internal child page id out of range");
        }
    }
    return node;
}

uint64_t PagePool::generation_of(uint32_t page_id) const noexcept {
    if (page_id >= page_count_) {
        return 0;
    }
    return read_u64(pages_[page_id].data(), OFF_TXN_GENERATION);
}

const std::array<uint8_t, PAGE_SIZE>& PagePool::raw_page(
    uint32_t page_id) const {
    validate_page_id(page_id);
    return pages_[page_id];
}

void PagePool::add_reference(uint32_t page_id) {
    validate_page_id(page_id);
    ++reference_counts_[page_id];
}

void PagePool::release_reference(uint32_t page_id) {
    validate_page_id(page_id);
    if (reference_counts_[page_id] <= 0) {
        throw RefcountError("reference count underflow");
    }
    --reference_counts_[page_id];
    if (reference_counts_[page_id] == 0) {
        reclaim_queue_.push(page_id);
    }
}

int64_t PagePool::reference_count(uint32_t page_id) const {
    validate_page_id(page_id);
    return reference_counts_[page_id];
}

std::size_t PagePool::pending_reclaim_count() const noexcept {
    return reclaim_queue_.size();
}

void PagePool::free_page(uint32_t page_id) {
    validate_page_id(page_id);
    free_bitmap_.release(page_id);
    reference_counts_[page_id] = 0;
    pages_[page_id].fill(0);
}

void PagePool::drain_reclaim_queue() {
    while (!reclaim_queue_.empty()) {
        const uint32_t page_id = reclaim_queue_.front();
        reclaim_queue_.pop();

        if (free_bitmap_.is_free(page_id) || reference_counts_[page_id] != 0) {
            continue;
        }

        const Node node = read_node(page_id);
        if (node.is_internal()) {
            for (uint32_t child : node.children) {
                release_reference(child);
            }
        }
        free_page(page_id);
    }
}

void PagePool::discard_orphan_node(uint32_t page_id) {
    validate_page_id(page_id);
    if (free_bitmap_.is_free(page_id)) {
        return;
    }
    const Node node = read_node(page_id);
    for (uint32_t child : node.children) {
        release_reference(child);
    }
    free_page(page_id);
}

void PagePool::abort_generation(uint64_t generation) {
    std::vector<uint32_t> tentative_pages;
    for (uint32_t page_id = 0; page_id < page_count_; ++page_id) {
        if (free_bitmap_.is_free(page_id)) {
            continue;
        }
        if (page_has_generation(pages_[page_id].data(), page_id, generation)) {
            tentative_pages.push_back(page_id);
        }
    }

    for (uint32_t page_id : tentative_pages) {
        const Node node = read_node(page_id);
        for (uint32_t child : node.children) {
            if (reference_counts_[child] > 0) {
                --reference_counts_[child];
            }
        }
    }

    reclaim_queue_ = {};
    for (uint32_t page_id : tentative_pages) {
        free_page(page_id);
    }
}

}  // namespace cowbtree
