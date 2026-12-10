#pragma once

#include <cstddef>
#include <cstdint>
#include <map>
#include <memory>
#include <span>
#include <string_view>
#include <type_traits>
#include <vector>

namespace prefix_index {

inline std::span<const std::uint8_t> as_key(std::string_view key) noexcept {
    return {reinterpret_cast<const std::uint8_t*>(key.data()), key.size()};
}

inline std::span<const std::uint8_t> as_key(const void* data, std::size_t size) noexcept {
    return {static_cast<const std::uint8_t*>(data), size};
}

/**
 * A compact, path-compressed binary radix index.
 *
 * The index owns no external dependencies and stores arbitrary byte strings,
 * including embedded NUL bytes and the empty key.  All operations are
 * single-threaded.  Keys are limited to 65535 bytes so that the hot metadata
 * stays compact; values may use the full uint32_t range except UINT32_MAX.
 */
class BinaryPrefixIndex {
public:
    using value_type = std::uint32_t;
    using KeySpan = std::span<const std::uint8_t>;

    static constexpr std::size_t max_key_length = 65535;
    static constexpr value_type invalid_value = UINT32_MAX;

    struct Match {
        bool found = false;
        value_type value = invalid_value;
        std::uint32_t length = 0;
    };

    struct Entry {
        KeySpan key;
        value_type value;
    };

    struct Statistics {
        std::size_t keys;
        std::size_t internal_nodes;
        std::size_t internal_capacity;
        std::size_t leaf_records;
        std::size_t leaf_capacity;
        std::size_t live_edges;
        std::size_t edge_capacity;
        std::size_t live_label_bytes;
        std::size_t label_arena_bytes;
    };

    BinaryPrefixIndex();
    ~BinaryPrefixIndex();

    BinaryPrefixIndex(const BinaryPrefixIndex&) = delete;
    BinaryPrefixIndex& operator=(const BinaryPrefixIndex&) = delete;
    BinaryPrefixIndex(BinaryPrefixIndex&& other) noexcept;
    BinaryPrefixIndex& operator=(BinaryPrefixIndex&& other) noexcept;

    /**
     * Inserts a key/value or replaces the value of an existing key.
     * Returns true when a new key was created, false when an existing value was
     * replaced.
     */
    bool insert(KeySpan key, value_type value);
    bool insert(std::string_view key, value_type value) {
        return insert(as_key(key), value);
    }

    /** Erases a key and returns true if it existed. */
    bool erase(KeySpan key);
    bool erase(std::string_view key) { return erase(as_key(key)); }

    /** Exact match. */
    bool find(KeySpan key, value_type& value) const;
    bool find(std::string_view key, value_type& value) const {
        return find(as_key(key), value);
    }
    bool contains(KeySpan key) const;
    bool contains(std::string_view key) const { return contains(as_key(key)); }

    /**
     * Returns the longest stored key that is a prefix of query.
     *
     * The empty stored key is a valid match for every query.  Match::length is
     * the byte length of the matched stored key, so it also identifies the
     * chosen prefix without materialising the key.
     */
    Match longest_prefix(KeySpan query) const;
    Match longest_prefix(std::string_view query) const {
        return longest_prefix(as_key(query));
    }

    /** Alias that makes the routing use-case explicit. */
    Match route(KeySpan query) const { return longest_prefix(query); }
    Match route(std::string_view query) const { return longest_prefix(as_key(query)); }

    std::size_t insert_batch(std::span<const Entry> entries);
    std::size_t erase_batch(std::span<const KeySpan> keys);
    void longest_prefix_batch(std::span<const KeySpan> queries,
                              std::span<Match> results) const;
    void route_batch(std::span<const KeySpan> queries,
                     std::span<Match> results) const {
        longest_prefix_batch(queries, results);
    }

    /**
     * Visits every stored key that starts with prefix.  Keys are visited in
     * lexicographic order.  The key span passed to the visitor is valid only
     * for the duration of the callback.
     */
    template <class Visitor>
    void scan_prefix(KeySpan prefix, Visitor&& visitor) const {
        using visitor_type = std::remove_reference_t<Visitor>;
        scan_prefix_impl(prefix,
                         [](void* ctx, KeySpan key, value_type value) {
                             (*static_cast<visitor_type*>(ctx))(key, value);
                         },
                         &visitor);
    }

    template <class Visitor>
    void scan_prefix(std::string_view prefix, Visitor&& visitor) const {
        scan_prefix(as_key(prefix), static_cast<Visitor&&>(visitor));
    }

    /** Visits all entries in lexicographic order. */
    template <class Visitor>
    void scan_all(Visitor&& visitor) const {
        using visitor_type = std::remove_reference_t<Visitor>;
        scan_prefix_impl({}, 
                         [](void* ctx, KeySpan key, value_type value) {
                             (*static_cast<visitor_type*>(ctx))(key, value);
                         },
                         &visitor);
    }

    std::size_t size() const noexcept { return key_count_; }
    bool empty() const noexcept { return key_count_ == 0; }

    /**
     * Bytes currently owned by the index, including spare vector capacity and
     * recycled label blocks.  This is the number used by the benchmark's
     * memory-budget check.
     */
    std::size_t memory_bytes() const noexcept;
    Statistics statistics() const noexcept;

    /** Reserves metadata arrays; label storage grows lazily in chunks. */
    void reserve(std::size_t expected_keys, std::size_t expected_label_bytes = 0);

    /** Removes all keys but keeps reusable storage for the next workload. */
    void clear();

    /** Removes all keys and releases all backing memory. */
    void release_memory();

private:
    using visitor_fn = void (*)(void*, KeySpan, value_type);

    struct FreeBlock {
        std::uint32_t offset;
        std::uint32_t length;
    };

    struct InternalNode {
        std::uint32_t edge_begin;
        std::uint32_t label_off;
        std::uint32_t terminal_plus_one;
        std::uint16_t edge_count;
        std::uint16_t label_len;
    };

    struct AccelEntry {
        std::uint32_t node;
        std::uint32_t best_value_plus_one;
        std::uint32_t epoch;
        std::uint16_t best_length;
        std::uint8_t valid;
        std::uint8_t padding;
    };

    struct PathEntry {
        std::uint32_t node;
        std::uint32_t edge;
        std::uint32_t child;
    };

    static constexpr std::uint32_t kLeafBit = 0x80000000u;
    static constexpr std::uint32_t kIndexMask = 0x7fffffffu;
    static constexpr std::uint32_t kChunkShift = 20;
    static constexpr std::uint32_t kChunkSize = 1u << kChunkShift;
    static constexpr std::uint32_t kChunkMask = kChunkSize - 1u;
    static constexpr std::uint32_t kSmallLabelMax = 256;

    void init_root();
    void reset_storage();

    bool is_leaf(std::uint32_t target) const noexcept { return (target & kLeafBit) != 0; }
    std::uint32_t target_index(std::uint32_t target) const noexcept {
        return target & kIndexMask;
    }

    std::uint32_t label_offset(std::uint32_t target) const noexcept;
    std::uint16_t label_length(std::uint32_t target) const noexcept;
    void set_label(std::uint32_t target, std::uint32_t offset, std::uint32_t length);
    const std::uint8_t* label_data(std::uint32_t offset) const noexcept;

    std::uint32_t alloc_internal(std::uint32_t label_off, std::uint32_t label_len,
                                 value_type terminal = invalid_value);
    std::uint32_t alloc_leaf(std::uint32_t label_off, std::uint32_t label_len,
                             value_type value);
    void free_internal(std::uint32_t index);
    void free_leaf(std::uint32_t index);

    std::uint32_t alloc_label(std::uint32_t length);
    void free_label(std::uint32_t offset, std::uint32_t length);
    void add_free_block(std::uint32_t offset, std::uint32_t length);
    bool take_free_block(std::uint32_t length, std::uint32_t& offset);
    void new_chunk();
    std::size_t labels_allocated() const noexcept;

    std::uint32_t alloc_edge_span(std::uint32_t capacity);
    void free_edge_span(std::uint32_t begin, std::uint32_t capacity);
    static std::uint32_t ceil_power_of_two(std::uint32_t v);

    std::uint32_t node_edge_begin(std::uint32_t node) const noexcept {
        return internal_nodes_[node].edge_begin;
    }
    std::uint32_t node_edge_count(std::uint32_t node) const noexcept {
        return internal_nodes_[node].edge_count;
    }
    value_type node_terminal(std::uint32_t node) const noexcept {
        return internal_nodes_[node].terminal_plus_one == 0
                   ? invalid_value
                   : static_cast<value_type>(internal_nodes_[node].terminal_plus_one - 1);
    }
    void set_node_terminal(std::uint32_t node, value_type value) noexcept {
        internal_nodes_[node].terminal_plus_one =
            value == invalid_value ? 0 : value + 1;
    }

    bool find_child(std::uint32_t node, std::uint8_t byte, std::uint32_t& edge) const noexcept;
    void add_child(std::uint32_t node, std::uint32_t target, std::uint8_t first_byte);
    void remove_child(std::uint32_t node, std::uint32_t edge);
    void sort_edges(std::uint32_t node, std::uint32_t count);

    void insert_split(std::uint32_t parent, std::uint32_t edge, std::uint32_t child,
                      std::uint32_t matched, std::uint32_t key_pos,
                      KeySpan key, value_type value);
    void extend_leaf(std::uint32_t parent, std::uint32_t edge, std::uint32_t leaf,
                     std::uint32_t key_pos, KeySpan key, value_type value);
    void merge_unary(std::uint32_t node, const PathEntry& parent_entry);
    void compact_node(std::vector<PathEntry>& path, int entry_index);
    void replace_child_target(std::uint32_t parent, std::uint32_t edge,
                              std::uint32_t new_target, std::uint8_t first_byte);

    bool remove_key_path(std::span<const PathEntry> path, bool found_internal,
                         std::uint32_t internal_node);

    void scan_prefix_impl(KeySpan prefix, visitor_fn visitor, void* ctx) const;
    void scan_subtree(std::uint32_t target, std::uint32_t depth,
                      std::vector<std::uint8_t>& path,
                      visitor_fn visitor, void* ctx) const;

    bool fill_accel(AccelEntry& entry, std::uint8_t first,
                    std::uint8_t second) const;
    void bump_accel_epoch();

    std::vector<InternalNode> internal_nodes_;
    std::vector<std::uint32_t> free_internal_;

    std::vector<std::uint32_t> leaf_label_off_;
    std::vector<std::uint16_t> leaf_label_len_;
    std::vector<std::uint32_t> leaf_value_;
    std::vector<std::uint32_t> free_leaf_;

    std::vector<std::uint32_t> edge_target_;
    std::vector<std::uint8_t> edge_first_;
    std::uint32_t edge_next_ = 0;
    std::vector<std::uint32_t> free_edges_[9];

    mutable std::vector<AccelEntry> accel_entries_;
    std::uint32_t accel_epoch_ = 1;

    std::vector<std::unique_ptr<std::uint8_t[]>> label_chunks_;
    std::uint32_t label_chunk_index_ = 0;
    std::uint32_t label_chunk_used_ = 0;
    std::vector<std::uint32_t> free_small_[kSmallLabelMax + 1];
    std::map<std::uint32_t, std::vector<FreeBlock>> free_large_;
    std::size_t labels_live_ = 0;

    std::size_t key_count_ = 0;
};

using PrefixIndex = BinaryPrefixIndex;
using BinaryPrefixRouter = BinaryPrefixIndex;
using PrefixRouter = BinaryPrefixIndex;
using LongestPrefixMatcher = BinaryPrefixIndex;

}  // namespace prefix_index

