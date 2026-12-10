#include "prefix_index.hpp"

#include <algorithm>
#include <cassert>
#include <cstring>
#include <limits>
#include <memory>
#include <stdexcept>
#include <utility>

namespace prefix_index {

namespace {

std::uint32_t bit_length_pow2(std::uint32_t capacity) {
    std::uint32_t n = 0;
    while ((1u << n) < capacity) ++n;
    return n;
}

}  // namespace

BinaryPrefixIndex::BinaryPrefixIndex() { init_root(); }

BinaryPrefixIndex::~BinaryPrefixIndex() = default;

BinaryPrefixIndex::BinaryPrefixIndex(BinaryPrefixIndex&& other) noexcept = default;

BinaryPrefixIndex& BinaryPrefixIndex::operator=(BinaryPrefixIndex&& other) noexcept = default;

void BinaryPrefixIndex::init_root() {
    internal_nodes_.push_back(InternalNode{});
}

void BinaryPrefixIndex::release_memory() {
    internal_nodes_.clear();
    free_internal_.clear();

    leaf_label_off_.clear();
    leaf_label_len_.clear();
    leaf_value_.clear();
    free_leaf_.clear();

    edge_target_.clear();
    edge_first_.clear();
    edge_next_ = 0;
    for (auto& list : free_edges_) list.clear();
    accel_entries_.clear();
    accel_epoch_ = 1;

    label_chunks_.clear();
    label_chunk_index_ = 0;
    label_chunk_used_ = 0;
    for (auto& list : free_small_) list.clear();
    free_large_.clear();
    labels_live_ = 0;

    key_count_ = 0;
    init_root();
}

void BinaryPrefixIndex::clear() {
    internal_nodes_.clear();
    free_internal_.clear();

    leaf_label_off_.clear();
    leaf_label_len_.clear();
    leaf_value_.clear();
    free_leaf_.clear();

    edge_target_.clear();
    edge_first_.clear();
    edge_next_ = 0;
    for (auto& list : free_edges_) list.clear();
    accel_entries_.clear();
    accel_epoch_ = 1;

    label_chunk_index_ = 0;
    label_chunk_used_ = 0;
    for (auto& list : free_small_) list.clear();
    free_large_.clear();
    labels_live_ = 0;

    key_count_ = 0;
    init_root();
}

std::uint32_t BinaryPrefixIndex::ceil_power_of_two(std::uint32_t v) {
    if (v <= 1) return v;
    v--;
    v |= v >> 1;
    v |= v >> 2;
    v |= v >> 4;
    v |= v >> 8;
    v |= v >> 16;
    return v + 1;
}

std::uint32_t BinaryPrefixIndex::label_offset(std::uint32_t target) const noexcept {
    return is_leaf(target) ? leaf_label_off_[target_index(target)]
                           : internal_nodes_[target_index(target)].label_off;
}

std::uint16_t BinaryPrefixIndex::label_length(std::uint32_t target) const noexcept {
    return is_leaf(target) ? leaf_label_len_[target_index(target)]
                           : internal_nodes_[target_index(target)].label_len;
}

void BinaryPrefixIndex::set_label(std::uint32_t target, std::uint32_t offset,
                                  std::uint32_t length) {
    if (length > max_key_length) throw std::length_error("key is too long");
    if (is_leaf(target)) {
        leaf_label_off_[target_index(target)] = offset;
        leaf_label_len_[target_index(target)] = static_cast<std::uint16_t>(length);
    } else {
        InternalNode& node = internal_nodes_[target_index(target)];
        node.label_off = offset;
        node.label_len = static_cast<std::uint16_t>(length);
    }
}

const std::uint8_t* BinaryPrefixIndex::label_data(std::uint32_t offset) const noexcept {
    const std::uint32_t chunk = offset >> kChunkShift;
    assert(chunk < label_chunks_.size());
    return label_chunks_[chunk].get() + (offset & kChunkMask);
}

std::uint32_t BinaryPrefixIndex::alloc_internal(std::uint32_t label_off,
                                                std::uint32_t label_len,
                                                value_type terminal) {
    std::uint32_t index;
    if (!free_internal_.empty()) {
        index = free_internal_.back();
        free_internal_.pop_back();
        internal_nodes_[index] = InternalNode{};
    } else {
        index = static_cast<std::uint32_t>(internal_nodes_.size());
        internal_nodes_.push_back(InternalNode{});
    }
    internal_nodes_[index].label_off = label_off;
    internal_nodes_[index].label_len = static_cast<std::uint16_t>(label_len);
    set_node_terminal(index, terminal);
    return index;
}

std::uint32_t BinaryPrefixIndex::alloc_leaf(std::uint32_t label_off,
                                            std::uint32_t label_len,
                                            value_type value) {
    std::uint32_t index;
    if (!free_leaf_.empty()) {
        index = free_leaf_.back();
        free_leaf_.pop_back();
        leaf_label_off_[index] = label_off;
        leaf_label_len_[index] = static_cast<std::uint16_t>(label_len);
        leaf_value_[index] = value;
    } else {
        index = static_cast<std::uint32_t>(leaf_label_off_.size());
        leaf_label_off_.push_back(label_off);
        leaf_label_len_.push_back(static_cast<std::uint16_t>(label_len));
        leaf_value_.push_back(value);
    }
    return index | kLeafBit;
}

void BinaryPrefixIndex::free_internal(std::uint32_t index) {
    assert(index != 0);
    free_internal_.push_back(index);
}

void BinaryPrefixIndex::free_leaf(std::uint32_t index) {
    free_leaf_.push_back(index);
}

void BinaryPrefixIndex::new_chunk() {
    label_chunks_.push_back(std::unique_ptr<std::uint8_t[]>(new std::uint8_t[kChunkSize]));
    label_chunk_index_ = static_cast<std::uint32_t>(label_chunks_.size() - 1);
    label_chunk_used_ = 0;
}

void BinaryPrefixIndex::add_free_block(std::uint32_t offset, std::uint32_t length) {
    if (length == 0) return;

    if (!label_chunks_.empty()) {
        const std::uint32_t base = label_chunk_index_ << kChunkShift;
        if (offset + length == base + label_chunk_used_) {
            label_chunk_used_ = offset - base;
            return;
        }
    }

    if (length <= kSmallLabelMax) {
        free_small_[length].push_back(offset);
    } else {
        free_large_[length].push_back(FreeBlock{offset, length});
    }
}

bool BinaryPrefixIndex::take_free_block(std::uint32_t length, std::uint32_t& offset) {
    if (length <= kSmallLabelMax) {
        for (std::uint32_t size = length; size <= kSmallLabelMax; ++size) {
            auto& list = free_small_[size];
            if (list.empty()) continue;
            offset = list.back();
            list.pop_back();
            const std::uint32_t leftover = size - length;
            if (leftover != 0) add_free_block(offset + length, leftover);
            return true;
        }
        return false;
    }

    auto it = free_large_.lower_bound(length);
    if (it == free_large_.end()) return false;

    auto& list = it->second;
    FreeBlock block = list.back();
    list.pop_back();
    if (list.empty()) free_large_.erase(it);
    offset = block.offset;
    const std::uint32_t leftover = block.length - length;
    if (leftover != 0) add_free_block(offset + length, leftover);
    return true;
}

std::uint32_t BinaryPrefixIndex::alloc_label(std::uint32_t length) {
    if (length == 0) return 0;
    if (length > max_key_length) throw std::length_error("key is too long");

    std::uint32_t offset = 0;
    if (take_free_block(length, offset)) {
        labels_live_ += length;
        return offset;
    }

    if (label_chunks_.empty() ||
        static_cast<std::uint32_t>(label_chunk_used_) + length > kChunkSize) {
        new_chunk();
    }
    offset = (label_chunk_index_ << kChunkShift) + label_chunk_used_;
    if ((offset + length - 1) >> kChunkShift != label_chunk_index_) {
        throw std::logic_error("label crossed a storage chunk");
    }
    label_chunk_used_ += length;
    labels_live_ += length;
    return offset;
}

void BinaryPrefixIndex::free_label(std::uint32_t offset, std::uint32_t length) {
    if (length == 0) return;
    assert(labels_live_ >= length);
    labels_live_ -= length;
    add_free_block(offset, length);
}

std::size_t BinaryPrefixIndex::labels_allocated() const noexcept {
    return label_chunks_.size() * static_cast<std::size_t>(kChunkSize);
}

std::uint32_t BinaryPrefixIndex::alloc_edge_span(std::uint32_t capacity) {
    assert(capacity != 0 && capacity <= 256);
    const std::uint32_t cls = bit_length_pow2(capacity);
    for (std::uint32_t c = cls; c < 9; ++c) {
        auto& list = free_edges_[c];
        if (list.empty()) continue;
        std::uint32_t begin = list.back();
        list.pop_back();
        while (c > cls) {
            --c;
            const std::uint32_t half = 1u << c;
            free_edges_[c].push_back(begin + half);
        }
        return begin;
    }

    const std::uint32_t begin = edge_next_;
    edge_next_ += capacity;
    edge_target_.resize(edge_next_, 0);
    edge_first_.resize(edge_next_, 0);
    return begin;
}

void BinaryPrefixIndex::free_edge_span(std::uint32_t begin, std::uint32_t capacity) {
    if (capacity == 0) return;
    const std::uint32_t cls = bit_length_pow2(capacity);
    free_edges_[cls].push_back(begin);
}

bool BinaryPrefixIndex::find_child(std::uint32_t node, std::uint8_t byte,
                                   std::uint32_t& edge) const noexcept {
    const InternalNode& n = internal_nodes_[node];
    const std::uint32_t begin = n.edge_begin;
    const std::uint32_t count = n.edge_count;
    std::uint32_t lo = 0, hi = count;
    while (lo < hi) {
        const std::uint32_t mid = (lo + hi) >> 1;
        if (edge_first_[begin + mid] < byte) {
            lo = mid + 1;
        } else {
            hi = mid;
        }
    }
    if (lo < count && edge_first_[begin + lo] == byte) {
        edge = begin + lo;
        return true;
    }
    return false;
}

void BinaryPrefixIndex::bump_accel_epoch() {
    ++accel_epoch_;
    if (accel_epoch_ == 0) {
        for (auto& entry : accel_entries_) entry.epoch = 0;
        accel_epoch_ = 1;
    }
}

bool BinaryPrefixIndex::fill_accel(AccelEntry& entry, std::uint8_t first,
                                   std::uint8_t second) const {
    entry = AccelEntry{};
    value_type best_value = node_terminal(0);
    std::uint16_t best_length = 0;
    if (best_value != invalid_value) entry.best_value_plus_one = best_value + 1;

    std::uint32_t edge = 0;
    if (!find_child(0, first, edge)) return false;
    const std::uint32_t first_target = edge_target_[edge];
    if (is_leaf(first_target) || label_length(first_target) != 1) return false;

    const std::uint32_t node1 = target_index(first_target);
    const value_type terminal1 = node_terminal(node1);
    if (terminal1 != invalid_value) {
        best_value = terminal1;
        best_length = 1;
    }

    if (!find_child(node1, second, edge)) {
        entry.best_value_plus_one =
            best_value == invalid_value ? 0 : best_value + 1;
        entry.best_length = best_length;
        return false;
    }
    const std::uint32_t second_target = edge_target_[edge];
    if (is_leaf(second_target) || label_length(second_target) != 1) {
        entry.best_value_plus_one =
            best_value == invalid_value ? 0 : best_value + 1;
        entry.best_length = best_length;
        return false;
    }

    entry.node = target_index(second_target);
    entry.best_value_plus_one =
        best_value == invalid_value ? 0 : best_value + 1;
    entry.best_length = best_length;
    entry.valid = 1;
    return true;
}

void BinaryPrefixIndex::add_child(std::uint32_t node, std::uint32_t target,
                                  std::uint8_t first_byte) {
    InternalNode& n = internal_nodes_[node];
    const std::uint32_t count = n.edge_count;
    const std::uint32_t old_cap = ceil_power_of_two(count);
    std::uint32_t begin = n.edge_begin;
    std::uint32_t cap = old_cap;

    if (count + 1 > cap) {
        const std::uint32_t new_cap = ceil_power_of_two(count + 1);
        const std::uint32_t new_begin = alloc_edge_span(new_cap);
        for (std::uint32_t i = 0; i < count; ++i) {
            edge_target_[new_begin + i] = edge_target_[begin + i];
            edge_first_[new_begin + i] = edge_first_[begin + i];
        }
        if (cap != 0) free_edge_span(begin, cap);
        begin = new_begin;
        cap = new_cap;
        n.edge_begin = begin;
    }

    std::uint32_t pos = 0;
    while (pos < count && edge_first_[begin + pos] < first_byte) ++pos;
    for (std::uint32_t i = count; i > pos; --i) {
        edge_target_[begin + i] = edge_target_[begin + i - 1];
        edge_first_[begin + i] = edge_first_[begin + i - 1];
    }
    edge_target_[begin + pos] = target;
    edge_first_[begin + pos] = first_byte;
    n.edge_count = static_cast<std::uint16_t>(count + 1);
}

void BinaryPrefixIndex::remove_child(std::uint32_t node, std::uint32_t edge) {
    InternalNode& n = internal_nodes_[node];
    const std::uint32_t begin = n.edge_begin;
    const std::uint32_t count = n.edge_count;
    assert(edge >= begin && edge < begin + count);
    const std::uint32_t pos = edge - begin;

    for (std::uint32_t i = pos; i + 1 < count; ++i) {
        edge_target_[begin + i] = edge_target_[begin + i + 1];
        edge_first_[begin + i] = edge_first_[begin + i + 1];
    }
    const std::uint32_t new_count = count - 1;
    const std::uint32_t old_cap = ceil_power_of_two(count);
    const std::uint32_t new_cap = ceil_power_of_two(new_count);
    if (new_cap < old_cap) {
        if (new_cap != 0) {
            const std::uint32_t new_begin = alloc_edge_span(new_cap);
            for (std::uint32_t i = 0; i < new_count; ++i) {
                edge_target_[new_begin + i] = edge_target_[begin + i];
                edge_first_[new_begin + i] = edge_first_[begin + i];
            }
            free_edge_span(begin, old_cap);
            n.edge_begin = new_begin;
        } else {
            free_edge_span(begin, old_cap);
            n.edge_begin = 0;
        }
    }
    n.edge_count = static_cast<std::uint16_t>(new_count);
}

void BinaryPrefixIndex::sort_edges(std::uint32_t node, std::uint32_t count) {
    const std::uint32_t begin = internal_nodes_[node].edge_begin;
    std::sort(edge_first_.begin() + begin, edge_first_.begin() + begin + count);
    (void)begin;
}

void BinaryPrefixIndex::replace_child_target(std::uint32_t parent, std::uint32_t edge,
                                             std::uint32_t new_target,
                                             std::uint8_t first_byte) {
    (void)parent;
    edge_target_[edge] = new_target;
    edge_first_[edge] = first_byte;
}

void BinaryPrefixIndex::insert_split(std::uint32_t parent, std::uint32_t edge,
                                     std::uint32_t child, std::uint32_t matched,
                                     std::uint32_t key_pos, KeySpan key,
                                     value_type value) {
    const std::uint32_t old_off = label_offset(child);
    const std::uint32_t old_len = label_length(child);
    assert(matched > 0 && matched < old_len);

    const std::uint8_t old_first = label_data(old_off)[0];
    const std::uint8_t suffix_first = label_data(old_off)[matched];
    set_label(child, old_off + matched, old_len - matched);

    const std::uint32_t split_pos = key_pos + matched;
    const value_type terminal =
        split_pos == key.size() ? value : invalid_value;
    const std::uint32_t node = alloc_internal(old_off, matched, terminal);
    replace_child_target(parent, edge, node, old_first);

    std::uint32_t target = child;
    if (split_pos != key.size()) {
        const std::uint32_t suffix_len = static_cast<std::uint32_t>(key.size()) - split_pos;
        const std::uint32_t suffix_off = alloc_label(suffix_len);
        std::memcpy(const_cast<std::uint8_t*>(label_data(suffix_off)),
                    key.data() + split_pos, suffix_len);
        const std::uint32_t leaf = alloc_leaf(suffix_off, suffix_len, value);
        add_child(node, leaf, key[split_pos]);
    }
    add_child(node, target, suffix_first);
    ++key_count_;
}

void BinaryPrefixIndex::extend_leaf(std::uint32_t parent, std::uint32_t edge,
                                    std::uint32_t leaf, std::uint32_t key_pos,
                                    KeySpan key, value_type value) {
    const std::uint32_t old_off = leaf_label_off_[leaf];
    const std::uint32_t old_len = leaf_label_len_[leaf];
    const value_type old_value = leaf_value_[leaf];
    assert(key_pos + old_len < key.size());

    const std::uint32_t node = alloc_internal(old_off, old_len, old_value);
    replace_child_target(parent, edge, node, label_data(old_off)[0]);
    free_leaf(leaf);

    const std::uint32_t suffix_pos = key_pos + old_len;
    const std::uint32_t suffix_len = static_cast<std::uint32_t>(key.size()) - suffix_pos;
    const std::uint32_t suffix_off = alloc_label(suffix_len);
    std::memcpy(const_cast<std::uint8_t*>(label_data(suffix_off)),
                key.data() + suffix_pos, suffix_len);
    const std::uint32_t new_leaf = alloc_leaf(suffix_off, suffix_len, value);
    add_child(node, new_leaf, key[suffix_pos]);
    ++key_count_;
}

void BinaryPrefixIndex::merge_unary(std::uint32_t node, const PathEntry& parent_entry) {
    assert(node != 0);
    assert(internal_nodes_[node].edge_count == 1);
    assert(internal_nodes_[node].terminal_plus_one == 0);

    const InternalNode& n = internal_nodes_[node];
    const std::uint32_t out_edge = n.edge_begin;
    const std::uint32_t child = edge_target_[out_edge];
    const std::uint32_t left_off = n.label_off;
    const std::uint32_t left_len = n.label_len;
    const std::uint32_t right_off = label_offset(child);
    const std::uint32_t right_len = label_length(child);
    const std::uint32_t total = left_len + right_len;
    if (total > max_key_length) throw std::length_error("key is too long");

    std::uint32_t combined_off = left_off;
    if (left_off + left_len != right_off) {
        combined_off = alloc_label(total);
        std::uint8_t* out = const_cast<std::uint8_t*>(label_data(combined_off));
        std::memcpy(out, label_data(left_off), left_len);
        std::memcpy(out + left_len, label_data(right_off), right_len);
        free_label(left_off, left_len);
        free_label(right_off, right_len);
    }
    set_label(child, combined_off, total);

    replace_child_target(parent_entry.node, parent_entry.edge, child,
                         label_data(combined_off)[0]);
    free_edge_span(n.edge_begin, 1);
    free_internal(node);
}

bool BinaryPrefixIndex::find(KeySpan key, value_type& value) const {
    std::uint32_t node = 0;
    std::uint32_t pos = 0;
    while (true) {
        if (pos == key.size()) {
            const value_type terminal = node_terminal(node);
            if (terminal == invalid_value) return false;
            value = terminal;
            return true;
        }

        std::uint32_t edge = 0;
        if (!find_child(node, key[pos], edge)) return false;
        const std::uint32_t target = edge_target_[edge];
        const std::uint32_t length = label_length(target);
        const std::uint32_t remaining = static_cast<std::uint32_t>(key.size()) - pos;
        if (remaining < length) return false;
        if (std::memcmp(label_data(label_offset(target)), key.data() + pos, length) != 0) {
            return false;
        }
        pos += length;
        if (is_leaf(target)) {
            if (pos != key.size()) return false;
            value = leaf_value_[target_index(target)];
            return true;
        }
        node = target_index(target);
    }
}

bool BinaryPrefixIndex::contains(KeySpan key) const {
    std::uint32_t ignored;
    return find(key, ignored);
}

bool BinaryPrefixIndex::insert(KeySpan key, value_type value) {
    if (key.size() > max_key_length) throw std::length_error("key is too long");
    if (value == invalid_value) throw std::invalid_argument("UINT32_MAX is reserved");
    bump_accel_epoch();

    std::uint32_t node = 0;
    std::uint32_t pos = 0;
    while (true) {
        if (pos == key.size()) {
            const value_type terminal = node_terminal(node);
            if (terminal != invalid_value) {
                set_node_terminal(node, value);
                return false;
            }
            set_node_terminal(node, value);
            ++key_count_;
            return true;
        }

        std::uint32_t edge = 0;
        if (!find_child(node, key[pos], edge)) {
            const std::uint32_t len = static_cast<std::uint32_t>(key.size()) - pos;
            const std::uint32_t off = alloc_label(len);
            std::memcpy(const_cast<std::uint8_t*>(label_data(off)),
                        key.data() + pos, len);
            const std::uint32_t leaf = alloc_leaf(off, len, value);
            add_child(node, leaf, key[pos]);
            ++key_count_;
            return true;
        }

        const std::uint32_t target = edge_target_[edge];
        const std::uint32_t length = label_length(target);
        const std::uint32_t remaining = static_cast<std::uint32_t>(key.size()) - pos;
        const std::uint32_t limit = std::min(length, remaining);
        const std::uint8_t* label = label_data(label_offset(target));

        std::uint32_t matched = 0;
        while (matched < limit && label[matched] == key[pos + matched]) ++matched;

        if (matched != limit) {
            insert_split(node, edge, target, matched, pos, key, value);
            return true;
        }

        if (limit == length) {
            if (limit == remaining) {
                if (is_leaf(target)) {
                    leaf_value_[target_index(target)] = value;
                    return false;
                }
                pos += length;
                node = target_index(target);
                continue;
            }

            if (is_leaf(target)) {
                extend_leaf(node, edge, target_index(target), pos, key, value);
                return true;
            }
            pos += length;
            node = target_index(target);
            continue;
        }

        // The query ended in the middle of this edge.
        insert_split(node, edge, target, matched, pos, key, value);
        return true;
    }
}

BinaryPrefixIndex::Match BinaryPrefixIndex::longest_prefix(KeySpan query) const {
    Match best;
    std::uint32_t node = 0;
    std::uint32_t pos = 0;

    if (query.size() >= 2) {
        if (accel_entries_.empty()) accel_entries_.resize(1u << 16);
        AccelEntry& entry =
            accel_entries_[(static_cast<std::uint32_t>(query[0]) << 8) |
                           static_cast<std::uint32_t>(query[1])];
        if (entry.epoch != accel_epoch_) {
            fill_accel(entry, query[0], query[1]);
            entry.epoch = accel_epoch_;
        }
        if (entry.valid) {
            node = entry.node;
            pos = 2;
            if (entry.best_value_plus_one != 0) {
                best.found = true;
                best.value = entry.best_value_plus_one - 1;
                best.length = entry.best_length;
            }
        }
    }

    while (true) {
        const value_type terminal = node_terminal(node);
        if (terminal != invalid_value) {
            best.found = true;
            best.value = terminal;
            best.length = pos;
        }

        if (pos == query.size()) return best;

        std::uint32_t edge = 0;
        if (!find_child(node, query[pos], edge)) return best;
        const std::uint32_t target = edge_target_[edge];
        const std::uint32_t length = label_length(target);
        const std::uint32_t remaining = static_cast<std::uint32_t>(query.size()) - pos;
        const std::uint32_t limit = std::min(length, remaining);
        const std::uint8_t* label = label_data(label_offset(target));

        if (std::memcmp(label, query.data() + pos, limit) != 0) return best;
        if (limit != length) {
            // Query ends before the edge does; no stored key ends in the edge.
            return best;
        }

        pos += length;
        if (is_leaf(target)) {
            best.found = true;
            best.value = leaf_value_[target_index(target)];
            best.length = pos;
            return best;
        }
        node = target_index(target);
    }
}

void BinaryPrefixIndex::compact_node(std::vector<PathEntry>& path, int entry_index) {
    if (entry_index < 0) return;
    const PathEntry& entry = path[static_cast<std::size_t>(entry_index)];
    const std::uint32_t node = entry.child & kIndexMask;
    if (node == 0) return;

    const InternalNode& layout = internal_nodes_[node];
    const std::uint32_t count = layout.edge_count;
    const bool terminal = layout.terminal_plus_one != 0;
    if (count == 0 && !terminal) {
        const std::uint32_t off = layout.label_off;
        const std::uint32_t len = layout.label_len;
        remove_child(entry.node, entry.edge);
        free_label(off, len);
        free_internal(node);
        compact_node(path, entry_index - 1);
        return;
    }
    if (count == 1 && !terminal) {
        merge_unary(node, entry);
    }
}

bool BinaryPrefixIndex::erase(KeySpan key) {
    bump_accel_epoch();
    std::vector<PathEntry> path;
    path.reserve(16);

    std::uint32_t node = 0;
    std::uint32_t pos = 0;
    while (true) {
        if (pos == key.size()) {
            const value_type terminal = node_terminal(node);
            if (terminal == invalid_value) return false;
            set_node_terminal(node, invalid_value);
            --key_count_;
            if (node != 0) {
                compact_node(path, static_cast<int>(path.size()) - 1);
            }
            return true;
        }

        std::uint32_t edge = 0;
        if (!find_child(node, key[pos], edge)) return false;
        const std::uint32_t target = edge_target_[edge];
        const std::uint32_t length = label_length(target);
        const std::uint32_t remaining = static_cast<std::uint32_t>(key.size()) - pos;
        if (remaining < length) return false;
        if (std::memcmp(label_data(label_offset(target)), key.data() + pos, length) != 0) {
            return false;
        }

        path.push_back(PathEntry{node, edge, target});
        pos += length;

        if (is_leaf(target)) {
            if (pos != key.size()) return false;
            const PathEntry last = path.back();
            remove_child(last.node, last.edge);
            const std::uint32_t leaf = target_index(last.child);
            free_label(leaf_label_off_[leaf], leaf_label_len_[leaf]);
            free_leaf(leaf);
            --key_count_;
            compact_node(path, static_cast<int>(path.size()) - 2);
            return true;
        }
        node = target_index(target);
    }
}

std::size_t BinaryPrefixIndex::insert_batch(std::span<const Entry> entries) {
    std::size_t created = 0;
    reserve(key_count_ + entries.size());
    for (const Entry& entry : entries) {
        if (insert(entry.key, entry.value)) ++created;
    }
    return created;
}

std::size_t BinaryPrefixIndex::erase_batch(std::span<const KeySpan> keys) {
    std::size_t erased = 0;
    for (KeySpan key : keys) {
        if (erase(key)) ++erased;
    }
    return erased;
}

void BinaryPrefixIndex::longest_prefix_batch(std::span<const KeySpan> queries,
                                             std::span<Match> results) const {
    const std::size_t n = std::min(queries.size(), results.size());
    for (std::size_t i = 0; i < n; ++i) results[i] = longest_prefix(queries[i]);
}

void BinaryPrefixIndex::scan_subtree(std::uint32_t target, std::uint32_t depth,
                                     std::vector<std::uint8_t>& path,
                                     visitor_fn visitor, void* ctx) const {
    if (is_leaf(target)) {
        const std::uint32_t leaf = target_index(target);
        visitor(ctx, KeySpan(path.data(), path.size()), leaf_value_[leaf]);
        return;
    }

    const std::uint32_t node = target_index(target);
    assert(path.size() == depth);
    const value_type terminal = node_terminal(node);
    if (terminal != invalid_value) {
        visitor(ctx, KeySpan(path.data(), path.size()), terminal);
    }

    const InternalNode& layout = internal_nodes_[node];
    const std::uint32_t begin = layout.edge_begin;
    const std::uint32_t count = layout.edge_count;
    for (std::uint32_t i = 0; i < count; ++i) {
        const std::uint32_t child = edge_target_[begin + i];
        const std::uint32_t off = label_offset(child);
        const std::uint32_t len = label_length(child);
        const std::size_t old_size = path.size();
        path.insert(path.end(), label_data(off), label_data(off) + len);
        scan_subtree(child, depth + len, path, visitor, ctx);
        path.resize(old_size);
    }
}

void BinaryPrefixIndex::scan_prefix_impl(KeySpan prefix, visitor_fn visitor,
                                         void* ctx) const {
    std::vector<std::uint8_t> path;
    if (prefix.empty()) {
        scan_subtree(0, 0, path, visitor, ctx);
        return;
    }
    path.reserve(prefix.size());

    std::uint32_t node = 0;
    std::uint32_t pos = 0;
    while (true) {
        if (pos == prefix.size()) {
            scan_subtree(node, pos, path, visitor, ctx);
            return;
        }

        std::uint32_t edge = 0;
        if (!find_child(node, prefix[pos], edge)) return;
        const std::uint32_t target = edge_target_[edge];
        const std::uint32_t length = label_length(target);
        const std::uint32_t remaining = static_cast<std::uint32_t>(prefix.size()) - pos;
        const std::uint32_t limit = std::min(length, remaining);
        const std::uint8_t* label = label_data(label_offset(target));
        if (std::memcmp(label, prefix.data() + pos, limit) != 0) return;

        if (limit != length) {
            // Prefix ends inside this edge: the whole subtree is in range.
            const std::size_t old_size = path.size();
            path.insert(path.end(), label, label + length);
            scan_subtree(target, pos + length, path, visitor, ctx);
            path.resize(old_size);
            return;
        }

        const std::size_t old_size = path.size();
        path.insert(path.end(), label, label + length);
        pos += length;
        if (is_leaf(target)) {
            if (pos == prefix.size()) {
                visitor(ctx, KeySpan(path.data(), path.size()),
                        leaf_value_[target_index(target)]);
            }
            path.resize(old_size);
            return;
        }
        node = target_index(target);
    }
}

void BinaryPrefixIndex::reserve(std::size_t expected_keys,
                                std::size_t expected_label_bytes) {
    const std::size_t internals = expected_keys / 4 + 64;
    internal_nodes_.reserve(internals);

    leaf_label_off_.reserve(expected_keys);
    leaf_label_len_.reserve(expected_keys);
    leaf_value_.reserve(expected_keys);

    // A compressed radix tree with N leaves has fewer than 2N edges.
    const std::size_t edges = expected_keys * 2 + 64;
    edge_target_.reserve(edges);
    edge_first_.reserve(edges);

    if (expected_label_bytes != 0) {
        const std::size_t chunks =
            (expected_label_bytes + kChunkSize - 1) / kChunkSize + 1;
        label_chunks_.reserve(chunks);
    }
}

std::size_t BinaryPrefixIndex::memory_bytes() const noexcept {
    const auto vec_bytes = [](const auto& v) {
        return v.capacity() * sizeof(typename std::remove_reference_t<decltype(v)>::value_type);
    };
    std::size_t total = sizeof(*this);
    total += vec_bytes(internal_nodes_);
    total += vec_bytes(free_internal_);
    total += vec_bytes(leaf_label_off_);
    total += vec_bytes(leaf_label_len_);
    total += vec_bytes(leaf_value_);
    total += vec_bytes(free_leaf_);
    total += vec_bytes(edge_target_);
    total += vec_bytes(edge_first_);
    total += vec_bytes(accel_entries_);
    for (const auto& list : free_edges_) total += vec_bytes(list);
    total += vec_bytes(label_chunks_);
    total += labels_allocated();
    for (const auto& list : free_small_) total += vec_bytes(list);
    // Large free blocks are tiny in number; include vector capacities.
    for (const auto& item : free_large_) {
        total += sizeof(item.first) + sizeof(item.second) + 32;
        total += item.second.capacity() * sizeof(FreeBlock);
    }
    return total;
}

BinaryPrefixIndex::Statistics BinaryPrefixIndex::statistics() const noexcept {
    std::size_t live_edges = 0;
    for (const auto& node : internal_nodes_) live_edges += node.edge_count;
    return Statistics{
        key_count_,
        internal_nodes_.size() - free_internal_.size(),
        internal_nodes_.capacity(),
        leaf_label_off_.size() - free_leaf_.size(),
        leaf_label_off_.capacity(),
        live_edges,
        edge_target_.capacity(),
        labels_live_,
        labels_allocated()};
}

}  // namespace prefix_index

