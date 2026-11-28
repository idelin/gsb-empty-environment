#pragma once

#include "btree/page_store.hpp"

#include <cstddef>
#include <cstdint>
#include <iterator>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <utility>

namespace btree {

class BPlusTree {
public:
    static constexpr std::size_t kPageSize = btree::kPageSize;

    using key_type = std::string;
    using mapped_type = std::string;
    using value_type = std::pair<std::string, std::string>;

    class Iterator {
    public:
        using iterator_category = std::bidirectional_iterator_tag;
        using value_type = BPlusTree::value_type;
        using difference_type = std::ptrdiff_t;
        using pointer = const value_type*;
        using reference = BPlusTree::value_type;

        Iterator() = default;

        reference operator*() const;
        pointer operator->() const;
        std::string key() const;
        std::string value() const;

        Iterator& operator++();
        Iterator operator++(int);
        Iterator& operator--();
        Iterator operator--(int);

        friend bool operator==(const Iterator& lhs, const Iterator& rhs) {
            return lhs.tree_ == rhs.tree_ && lhs.page_id_ == rhs.page_id_ &&
                   lhs.slot_ == rhs.slot_;
        }

        friend bool operator!=(const Iterator& lhs, const Iterator& rhs) {
            return !(lhs == rhs);
        }

    private:
        Iterator(const BPlusTree* tree, PageId page_id, std::uint16_t slot);

        const BPlusTree* tree_ = nullptr;
        PageId page_id_ = 0;
        std::uint16_t slot_ = 0;
        mutable std::optional<value_type> arrow_cache_;

        friend class BPlusTree;
    };

    class ReverseIterator {
    public:
        using iterator_category = std::bidirectional_iterator_tag;
        using value_type = BPlusTree::value_type;
        using difference_type = std::ptrdiff_t;
        using pointer = const value_type*;
        using reference = const value_type&;

        ReverseIterator() = default;

        reference operator*() const;
        pointer operator->() const;
        std::string key() const;
        std::string value() const;

        ReverseIterator& operator++();
        ReverseIterator operator++(int);
        ReverseIterator& operator--();
        ReverseIterator operator--(int);

        friend bool operator==(const ReverseIterator& lhs,
                               const ReverseIterator& rhs) {
            return lhs.base_ == rhs.base_;
        }

        friend bool operator!=(const ReverseIterator& lhs,
                               const ReverseIterator& rhs) {
            return !(lhs == rhs);
        }

    private:
        explicit ReverseIterator(Iterator base);

        Iterator base_;
        mutable std::optional<value_type> cache_;

        friend class BPlusTree;
    };

    using const_iterator = Iterator;
    using reverse_iterator = ReverseIterator;

    struct Stats {
        std::uint64_t entries = 0;
        std::uint32_t height = 0;
        std::uint32_t leaf_pages = 0;
        std::uint32_t internal_pages = 0;
        std::uint32_t free_pages = 0;
        std::uint32_t total_pages = 0;
        double leaf_fill_ratio = 0.0;
    };

    explicit BPlusTree(PageStore& store, std::size_t min_fill_bytes = 1024);
    ~BPlusTree();

    BPlusTree(const BPlusTree&) = delete;
    BPlusTree& operator=(const BPlusTree&) = delete;
    BPlusTree(BPlusTree&&) noexcept;
    BPlusTree& operator=(BPlusTree&&) noexcept;

    bool insert(std::string_view key, std::string_view value);
    bool update(std::string_view key, std::string_view value);
    bool upsert(std::string_view key, std::string_view value);
    bool put(std::string_view key, std::string_view value) {
        return upsert(key, value);
    }

    bool erase(std::string_view key);
    bool remove(std::string_view key) { return erase(key); }

    std::optional<std::string> get(std::string_view key) const;
    bool contains(std::string_view key) const;

    std::uint64_t size() const;
    bool empty() const;
    std::uint32_t height() const;
    PageId rootPage() const;
    void clear();
    void sync();

    Iterator begin() const;
    Iterator end() const;
    Iterator lowerBound(std::string_view key) const;
    Iterator upperBound(std::string_view key) const;
    Iterator find(std::string_view key) const;
    Iterator last() const;

    reverse_iterator rbegin() const;
    reverse_iterator rend() const;

    bool verify(std::string* error = nullptr) const;
    Stats stats() const;

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;

    std::pair<std::string, std::string> entryAt(PageId page_id,
                                                std::uint16_t slot) const;
    std::string keyAt(PageId page_id, std::uint16_t slot) const;
    PageId nextLeaf(PageId page_id, std::uint16_t slot) const;
    PageId previousLeaf(PageId page_id, std::uint16_t slot) const;
    Iterator firstIterator() const;
    Iterator lastIterator() const;

    friend class Iterator;
};

}  // namespace btree
