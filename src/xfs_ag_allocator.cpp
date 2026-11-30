#include "xfs_ag_allocator.hpp"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <limits>
#include <map>
#include <memory>
#include <numeric>
#include <optional>
#include <sstream>
#include <stdexcept>
#include <string>
#include <type_traits>
#include <utility>
#include <vector>

namespace xfs_ag {

namespace {

using u64 = std::uint64_t;
using u32 = std::uint32_t;

struct BnoKey {
    u64 start = 0;
    u64 length = 0;

    friend bool operator<(const BnoKey& lhs, const BnoKey& rhs) noexcept {
        if (lhs.start != rhs.start) {
            return lhs.start < rhs.start;
        }
        return lhs.length < rhs.length;
    }

    friend bool operator==(const BnoKey& lhs, const BnoKey& rhs) noexcept {
        return lhs.start == rhs.start && lhs.length == rhs.length;
    }
};

struct CntKey {
    u64 length = 0;
    u64 start = 0;

    friend bool operator<(const CntKey& lhs, const CntKey& rhs) noexcept {
        if (lhs.length != rhs.length) {
            return lhs.length < rhs.length;
        }
        return lhs.start < rhs.start;
    }

    friend bool operator==(const CntKey& lhs, const CntKey& rhs) noexcept {
        return lhs.length == rhs.length && lhs.start == rhs.start;
    }
};

struct BnoOf {
    BnoKey operator()(const Extent& extent) const noexcept {
        return BnoKey{extent.start, extent.length};
    }
};

struct CntOf {
    CntKey operator()(const Extent& extent) const noexcept {
        return CntKey{extent.length, extent.start};
    }
};

class AgflEmpty final : public std::runtime_error {
public:
    AgflEmpty() : std::runtime_error("AGFL reserve exhausted") {}
};

template <typename Key, typename KeyOf>
class BPlusTree {
private:
    struct Node {
        bool leaf = true;
        bool owns_metadata_block = false;
        u64 metadata_block = 0;
        std::vector<Key> keys;
        std::vector<Extent> values;
        std::vector<std::unique_ptr<Node>> children;
    };

    struct Split {
        bool split = false;
        Key separator{};
        std::unique_ptr<Node> right;
    };

public:
    BPlusTree(std::size_t order, std::function<u64()> allocate_metadata,
              std::function<void(u64)> release_metadata)
        : order_(order),
          max_keys_(order - 1U),
          min_keys_((order - 1U) / 2U),
          min_children_((order + 1U) / 2U),
          allocate_metadata_(std::move(allocate_metadata)),
          release_metadata_(std::move(release_metadata)) {
        if (order_ < 3U) {
            throw std::invalid_argument("B+ tree order must be at least 3");
        }
    }

    [[nodiscard]] bool insert(const Extent& extent) {
        const Key key = KeyOf{}(extent);
        if (contains(key)) {
            return false;
        }
        if (!root_) {
            root_ = make_leaf();
            root_->keys.push_back(key);
            root_->values.push_back(extent);
            return true;
        }

        Split split = insert_rec(*root_, key, extent);
        if (split.split) {
            auto new_root = std::make_unique<Node>();
            new_root->leaf = false;
            new_root->keys.push_back(split.separator);
            new_root->children.push_back(std::move(root_));
            new_root->children.push_back(std::move(split.right));
            root_ = std::move(new_root);
        }
        return true;
    }

    [[nodiscard]] bool erase(const Key& key) {
        if (!root_) {
            return false;
        }
        const bool erased = erase_rec(*root_, key);
        if (!erased) {
            return false;
        }
        while (!root_->leaf && root_->children.size() == 1U) {
            NodePtr old_root = std::move(root_);
            root_ = std::move(old_root->children.front());
            release_node_metadata(*old_root);
        }
        if (root_->leaf && root_->keys.empty()) {
            release_node_metadata(*root_);
            root_.reset();
        }
        return true;
    }

    [[nodiscard]] bool contains(const Key& key) const {
        const Node* node = root_.get();
        while (node != nullptr && !node->leaf) {
            node = node->children[child_index(*node, key)].get();
        }
        if (node == nullptr) {
            return false;
        }
        const auto it =
            std::lower_bound(node->keys.begin(), node->keys.end(), key);
        return it != node->keys.end() && *it == key;
    }

    [[nodiscard]] std::optional<Extent> lower_bound(const Key& key) const {
        std::vector<std::pair<const Node*, std::size_t>> path;
        const Node* node = descend_to_leaf(key, path);
        if (node == nullptr) {
            return std::nullopt;
        }
        const auto it =
            std::lower_bound(node->keys.begin(), node->keys.end(), key);
        if (it != node->keys.end()) {
            const std::size_t index = static_cast<std::size_t>(
                std::distance(node->keys.begin(), it));
            return node->values[index];
        }
        return next_leaf_value(path);
    }

    // Strictly less than key.
    [[nodiscard]] std::optional<Extent> predecessor(const Key& key) const {
        std::vector<std::pair<const Node*, std::size_t>> path;
        const Node* node = descend_to_leaf(key, path);
        if (node == nullptr) {
            return std::nullopt;
        }
        const auto it =
            std::lower_bound(node->keys.begin(), node->keys.end(), key);
        if (it != node->keys.begin()) {
            const std::size_t index = static_cast<std::size_t>(
                std::distance(node->keys.begin(), it));
            return node->values[index - 1U];
        }
        return previous_leaf_value(path);
    }

    [[nodiscard]] std::optional<Extent> first() const {
        const Node* node = root_.get();
        if (node == nullptr) {
            return std::nullopt;
        }
        while (!node->leaf) {
            node = node->children.front().get();
        }
        if (node->values.empty()) {
            return std::nullopt;
        }
        return node->values.front();
    }

    [[nodiscard]] std::vector<Extent> extents() const {
        std::vector<Extent> result;
        if (root_) {
            append_extents(*root_, result);
        }
        return result;
    }

    [[nodiscard]] std::size_t node_count() const {
        return root_ ? count_nodes(*root_) : 0U;
    }

    [[nodiscard]] u32 height() const {
        u32 result = 0;
        const Node* node = root_.get();
        while (node != nullptr) {
            ++result;
            if (node->leaf) {
                break;
            }
            node = node->children.front().get();
        }
        return result;
    }

    [[nodiscard]] u64 split_count() const noexcept { return split_count_; }
    [[nodiscard]] u64 merge_count() const noexcept { return merge_count_; }

    [[nodiscard]] bool validate(std::string* error) const {
        if (!root_) {
            return true;
        }
        if (root_->leaf) {
            if (root_->keys.size() != root_->values.size()) {
                set_error(error, "leaf key/value size mismatch");
                return false;
            }
            return validate_leaf(*root_, error);
        }
        return validate_internal(*root_, true, error);
    }

private:
    using NodePtr = std::unique_ptr<Node>;

    static void set_error(std::string* error, std::string message) {
        if (error != nullptr) {
            *error = std::move(message);
        }
    }

    [[nodiscard]] static std::string key_debug(const Key& key) {
        std::ostringstream stream;
        if constexpr (std::is_same_v<Key, BnoKey>) {
            stream << '(' << key.start << ',' << key.length << ')';
        } else {
            stream << '(' << key.length << ',' << key.start << ')';
        }
        return stream.str();
    }

    [[nodiscard]] static NodePtr make_leaf() {
        auto node = std::make_unique<Node>();
        node->leaf = true;
        return node;
    }

    [[nodiscard]] static Key min_key(const Node& node) {
        const Node* cursor = &node;
        while (!cursor->leaf) {
            cursor = cursor->children.front().get();
        }
        return cursor->keys.front();
    }

    [[nodiscard]] static std::size_t child_index(const Node& node,
                                                 const Key& key) {
        const auto it =
            std::upper_bound(node.keys.begin(), node.keys.end(), key);
        return static_cast<std::size_t>(
                std::distance(node.keys.begin(), it));
    }

    [[nodiscard]] const Node* descend_to_leaf(
        const Key& key,
        std::vector<std::pair<const Node*, std::size_t>>& path) const {
        const Node* node = root_.get();
        while (node != nullptr && !node->leaf) {
            const std::size_t index = child_index(*node, key);
            path.emplace_back(node, index);
            node = node->children[index].get();
        }
        return node;
    }

    [[nodiscard]] static std::optional<Extent> next_leaf_value(
        const std::vector<std::pair<const Node*, std::size_t>>& path) {
        for (auto it = path.rbegin(); it != path.rend(); ++it) {
            const Node& parent = *it->first;
            const std::size_t index = it->second;
            if (index + 1U < parent.children.size()) {
                const Node* node = parent.children[index + 1U].get();
                while (!node->leaf) {
                    node = node->children.front().get();
                }
                if (!node->values.empty()) {
                    return node->values.front();
                }
                return std::nullopt;
            }
        }
        return std::nullopt;
    }

    [[nodiscard]] static std::optional<Extent> previous_leaf_value(
        const std::vector<std::pair<const Node*, std::size_t>>& path) {
        for (auto it = path.rbegin(); it != path.rend(); ++it) {
            const Node& parent = *it->first;
            const std::size_t index = it->second;
            if (index > 0U) {
                const Node* node = parent.children[index - 1U].get();
                while (!node->leaf) {
                    node = node->children.back().get();
                }
                if (!node->values.empty()) {
                    return node->values.back();
                }
                return std::nullopt;
            }
        }
        return std::nullopt;
    }

    [[nodiscard]] Split insert_rec(Node& node, const Key& key,
                                   const Extent& extent) {
        Split result;
        if (node.leaf) {
            const auto position =
                std::lower_bound(node.keys.begin(), node.keys.end(), key);
            const std::size_t index = static_cast<std::size_t>(
                std::distance(node.keys.begin(), position));
            node.keys.insert(position, key);
            node.values.insert(node.values.begin() +
                                   static_cast<std::ptrdiff_t>(index),
                               extent);
            if (node.keys.size() > max_keys_) {
                result = split_node(node);
            }
            return result;
        }

        const std::size_t index = child_index(node, key);
        Split child_split =
            insert_rec(*node.children[index], key, extent);
        if (!child_split.split) {
            refresh_separators(node);
            return result;
        }

        node.keys.insert(
            node.keys.begin() + static_cast<std::ptrdiff_t>(index),
            child_split.separator);
        node.children.insert(
            node.children.begin() +
                static_cast<std::ptrdiff_t>(index + 1U),
            std::move(child_split.right));
        refresh_separators(node);
        if (node.children.size() > order_) {
            result = split_node(node);
        }
        return result;
    }

    [[nodiscard]] Split split_node(Node& node) {
        const u64 metadata_block = allocate_metadata_();
        ++split_count_;
        Split result;
        result.split = true;
        result.right = std::make_unique<Node>();
        result.right->leaf = node.leaf;
        result.right->owns_metadata_block = true;
        result.right->metadata_block = metadata_block;

        if (node.leaf) {
            const std::size_t middle = node.keys.size() / 2U;
            result.right->keys.assign(
                node.keys.begin() + static_cast<std::ptrdiff_t>(middle),
                node.keys.end());
            result.right->values.assign(
                node.values.begin() + static_cast<std::ptrdiff_t>(middle),
                node.values.end());
            node.keys.erase(
                node.keys.begin() + static_cast<std::ptrdiff_t>(middle),
                node.keys.end());
            node.values.erase(
                node.values.begin() + static_cast<std::ptrdiff_t>(middle),
                node.values.end());
            result.separator = result.right->keys.front();
            return result;
        }

        const std::size_t middle = node.keys.size() / 2U;
        result.separator = node.keys[middle];
        result.right->keys.assign(
            node.keys.begin() +
                static_cast<std::ptrdiff_t>(middle + 1U),
            node.keys.end());
        result.right->children.reserve(node.children.size() - middle - 1U);
        for (std::size_t i = middle + 1U; i < node.children.size(); ++i) {
            result.right->children.push_back(
                std::move(node.children[i]));
        }
        node.keys.erase(
            node.keys.begin() + static_cast<std::ptrdiff_t>(middle),
            node.keys.end());
        node.children.erase(
            node.children.begin() +
                static_cast<std::ptrdiff_t>(middle + 1U),
            node.children.end());
        return result;
    }

    [[nodiscard]] bool erase_rec(Node& node, const Key& key) {
        if (node.leaf) {
            const auto it =
                std::lower_bound(node.keys.begin(), node.keys.end(), key);
            if (it == node.keys.end() || !(*it == key)) {
                return false;
            }
            const std::size_t index = static_cast<std::size_t>(
                std::distance(node.keys.begin(), it));
            node.keys.erase(it);
            node.values.erase(node.values.begin() +
                              static_cast<std::ptrdiff_t>(index));
            return true;
        }

        const std::size_t index = child_index(node, key);
        if (!erase_rec(*node.children[index], key)) {
            return false;
        }

        // The erased child's minimum may have changed. Refresh its boundary
        // before a borrow/merge, because those operations use the separator.
        // An empty leaf has no minimum yet; leaf borrow/merge does not consult
        // the old separator, and the post-rebalance refresh handles it.
        if (index > 0U) {
            const Node& child = *node.children[index];
            if (!child.leaf || !child.keys.empty()) {
                node.keys[index - 1U] = min_key(child);
            }
        }
        if (!is_root_with_one_child(node) &&
            is_underflow(*node.children[index])) {
            rebalance_child(node, index);
        }
        refresh_separators(node);
        return true;
    }

    [[nodiscard]] bool is_root_with_one_child(const Node& node) const {
        return &node == root_.get() && node.children.size() == 1U;
    }

    [[nodiscard]] bool is_underflow(const Node& node) const {
        if (node.leaf) {
            return node.keys.size() < min_keys_;
        }
        return node.children.size() < min_children_;
    }

    void rebalance_child(Node& parent, std::size_t index) {
        if (index > 0U) {
            Node& left = *parent.children[index - 1U];
            if (has_spare(left)) {
                borrow_from_left(parent, index);
                return;
            }
        }
        if (index + 1U < parent.children.size()) {
            Node& right = *parent.children[index + 1U];
            if (has_spare(right)) {
                borrow_from_right(parent, index);
                return;
            }
        }

        if (index > 0U) {
            merge_children(parent, index - 1U);
        } else {
            merge_children(parent, index);
        }
    }

    [[nodiscard]] bool has_spare(const Node& node) const {
        if (node.leaf) {
            return node.keys.size() > min_keys_;
        }
        return node.children.size() > min_children_;
    }

    void borrow_from_left(Node& parent, std::size_t index) {
        Node& left = *parent.children[index - 1U];
        Node& child = *parent.children[index];
        if (child.leaf) {
            child.keys.insert(child.keys.begin(), left.keys.back());
            child.values.insert(child.values.begin(),
                                left.values.back());
            left.keys.pop_back();
            left.values.pop_back();
        } else {
            const Key old_separator = parent.keys[index - 1U];
            child.keys.insert(child.keys.begin(), old_separator);
            child.children.insert(child.children.begin(),
                                  std::move(left.children.back()));
            left.keys.pop_back();
            left.children.pop_back();
        }
        refresh_separators(parent);
    }

    void borrow_from_right(Node& parent, std::size_t index) {
        Node& child = *parent.children[index];
        Node& right = *parent.children[index + 1U];
        if (child.leaf) {
            child.keys.push_back(right.keys.front());
            child.values.push_back(right.values.front());
            right.keys.erase(right.keys.begin());
            right.values.erase(right.values.begin());
        } else {
            const Key old_separator = parent.keys[index];
            child.keys.push_back(old_separator);
            child.children.push_back(
                std::move(right.children.front()));
            right.keys.erase(right.keys.begin());
            right.children.erase(right.children.begin());
        }
        refresh_separators(parent);
    }

    void merge_children(Node& parent, std::size_t left_index) {
        Node& left = *parent.children[left_index];
        Node& right = *parent.children[left_index + 1U];
        ++merge_count_;
        release_node_metadata(right);
        if (left.leaf) {
            left.keys.insert(left.keys.end(), right.keys.begin(),
                             right.keys.end());
            left.values.insert(left.values.end(), right.values.begin(),
                               right.values.end());
        } else {
            left.keys.push_back(parent.keys[left_index]);
            left.keys.insert(left.keys.end(), right.keys.begin(),
                             right.keys.end());
            for (auto& child : right.children) {
                left.children.push_back(std::move(child));
            }
        }
        parent.keys.erase(
            parent.keys.begin() + static_cast<std::ptrdiff_t>(left_index));
        parent.children.erase(
            parent.children.begin() +
            static_cast<std::ptrdiff_t>(left_index + 1U));
        refresh_separators(parent);
    }

    void refresh_separators(Node& parent) {
        for (std::size_t i = 0; i < parent.keys.size(); ++i) {
            parent.keys[i] = min_key(*parent.children[i + 1U]);
        }
    }

    void release_node_metadata(Node& node) {
        if (node.owns_metadata_block) {
            release_metadata_(node.metadata_block);
            node.owns_metadata_block = false;
            node.metadata_block = 0U;
        }
    }

    [[nodiscard]] bool validate_leaf(const Node& node,
                                     std::string* error) const {
        if (node.keys.size() != node.values.size()) {
            set_error(error, "leaf key/value size mismatch");
            return false;
        }
        for (std::size_t i = 0; i < node.keys.size(); ++i) {
            if (!(KeyOf{}(node.values[i]) == node.keys[i])) {
                set_error(error, "leaf value does not match key");
                return false;
            }
            if (i > 0U && !(node.keys[i - 1U] < node.keys[i])) {
                set_error(error, "leaf keys are not strictly ordered");
                return false;
            }
        }
        return true;
    }

    [[nodiscard]] bool validate_internal(const Node& node, bool is_root,
                                         std::string* error) const {
        if (node.leaf) {
            return validate_leaf(node, error);
        }
        if (node.children.size() != node.keys.size() + 1U) {
            set_error(error, "internal child/key cardinality mismatch");
            return false;
        }
        if (!is_root && node.children.size() < min_children_) {
            set_error(error, "internal node underfull");
            return false;
        }
        if (node.children.size() > order_) {
            set_error(error, "internal node overfull");
            return false;
        }
        if (node.children.empty()) {
            set_error(error, "internal node has no children");
            return false;
        }
        for (std::size_t i = 0; i < node.children.size(); ++i) {
            const Node& child = *node.children[i];
            if (!child.leaf &&
                child.children.size() > order_) {
                set_error(error, "child internal node overfull");
                return false;
            }
            if (!child.leaf && !is_root &&
                child.children.size() < min_children_) {
                set_error(error, "child internal node underfull");
                return false;
            }
            if (child.leaf && child.keys.size() > max_keys_) {
                set_error(error, "leaf node overfull");
                return false;
            }
            if (child.leaf && child.keys.size() < min_keys_) {
                set_error(error, "leaf node underfull");
                return false;
            }
            if (i > 0U) {
                const Key separator = node.keys[i - 1U];
                if (!(min_key(child) == separator)) {
                    std::ostringstream stream;
                    stream << "separator does not match child minimum at "
                           << i << ": sep=" << key_debug(separator)
                           << " min=" << key_debug(min_key(child));
                    set_error(error, stream.str());
                    return false;
                }
            }
            if (!validate_internal(child, false, error)) {
                return false;
            }
            if (i > 0U) {
                const Key previous_max = max_key(*node.children[i - 1U]);
                const Key current_min = min_key(child);
                if (!(previous_max < current_min)) {
                    set_error(error, "subtrees overlap");
                    return false;
                }
            }
        }
        return true;
    }

    [[nodiscard]] static Key max_key(const Node& node) {
        const Node* cursor = &node;
        while (!cursor->leaf) {
            cursor = cursor->children.back().get();
        }
        return cursor->keys.back();
    }

    static void append_extents(const Node& node,
                               std::vector<Extent>& output) {
        if (node.leaf) {
            output.insert(output.end(), node.values.begin(),
                          node.values.end());
            return;
        }
        for (const auto& child : node.children) {
            append_extents(*child, output);
        }
    }

    [[nodiscard]] static std::size_t count_nodes(const Node& node) {
        std::size_t total = 1U;
        if (!node.leaf) {
            for (const auto& child : node.children) {
                total += count_nodes(*child);
            }
        }
        return total;
    }

    std::size_t order_;
    std::size_t max_keys_;
    std::size_t min_keys_;
    std::size_t min_children_;
    std::function<u64()> allocate_metadata_;
    std::function<void(u64)> release_metadata_;
    NodePtr root_;
    u64 split_count_ = 0;
    u64 merge_count_ = 0;
};

[[nodiscard]] bool add_overflow(u64 lhs, u64 rhs, u64* result) {
    if (lhs > std::numeric_limits<u64>::max() - rhs) {
        return true;
    }
    *result = lhs + rhs;
    return false;
}

[[nodiscard]] bool checked_round_up(u64 value, u64 alignment, u64* result) {
    if (alignment <= 1U) {
        *result = value;
        return true;
    }
    const u64 remainder = value % alignment;
    if (remainder == 0U) {
        *result = value;
        return true;
    }
    const u64 delta = alignment - remainder;
    if (value > std::numeric_limits<u64>::max() - delta) {
        return false;
    }
    *result = value + delta;
    return true;
}

[[nodiscard]] u64 round_down(u64 value, u64 alignment) {
    if (alignment <= 1U) {
        return value;
    }
    return value - (value % alignment);
}

[[nodiscard]] bool checked_lcm(u64 lhs, u64 rhs, u64* result) {
    if (lhs == 0U || rhs == 0U) {
        return false;
    }
    const u64 divisor = std::gcd(lhs, rhs);
    const u64 factor = lhs / divisor;
    if (factor > std::numeric_limits<u64>::max() / rhs) {
        return false;
    }
    *result = factor * rhs;
    return true;
}

[[nodiscard]] u64 abs_difference(u64 lhs, u64 rhs) {
    return lhs > rhs ? lhs - rhs : rhs - lhs;
}

}  // namespace

class Allocator::Impl {
public:
    explicit Impl(const Config& config)
        : total_blocks_(config.block_count),
          free_blocks_(config.block_count),
          margin_(config.agfl_margin),
          bno_tree_(config.order,
                    [this]() { return allocate_metadata_block(); },
                    [this](u64 block) { release_metadata_block(block); }),
          cnt_tree_(config.order,
                    [this]() { return allocate_metadata_block(); },
                    [this](u64 block) { release_metadata_block(block); }) {
        if (total_blocks_ == 0U) {
            throw std::invalid_argument("block_count must be positive");
        }
        if (config.order < 3U) {
            throw std::invalid_argument("tree order must be at least 3");
        }
        if (bno_tree_.insert(Extent{0U, total_blocks_}) != true ||
            cnt_tree_.insert(Extent{0U, total_blocks_}) != true) {
            throw std::runtime_error("failed to seed free-space trees");
        }
        try {
            rebalance_agfl_impl();
        } catch (const std::exception&) {
            throw std::runtime_error("failed to initialize AGFL reserve");
        }
    }

    [[nodiscard]] std::optional<Extent> allocate_exact(u64 start, u64 len) {
        if (len == 0U) {
            status_ = Status::invalid_argument;
            return std::nullopt;
        }
        u64 end = 0U;
        if (add_overflow(start, len, &end) || end > total_blocks_) {
            status_ = Status::out_of_bounds;
            return std::nullopt;
        }
        if (!prepare_operation(2U)) {
            return std::nullopt;
        }
        const auto containing = find_free_containing(start, end);
        if (!containing.has_value()) {
            status_ = Status::no_space;
            return std::nullopt;
        }
        if (!carve(*containing, start, end)) {
            return std::nullopt;
        }
        allocated_.emplace(start, len);
        allocated_blocks_ += len;
        status_ = Status::ok;
        return Extent{start, len};
    }

    [[nodiscard]] std::optional<Extent> allocate_near(
        u64 target, u64 min_len, u64 max_len, u64 align) {
        if (min_len == 0U || max_len < min_len || align == 0U) {
            status_ = Status::invalid_argument;
            return std::nullopt;
        }
        if (!prepare_operation(2U)) {
            return std::nullopt;
        }

        struct Candidate {
            Extent allocation;
            u64 distance = 0U;
            u64 split_fragments = 0U;
        };
        std::optional<Candidate> best;
        for (const Extent& free : bno_tree_.extents()) {
            const u64 free_end = free.end();
            std::vector<u64> starts;
            u64 aligned_free_start = 0U;
            if (!checked_round_up(free.start, align, &aligned_free_start)) {
                continue;
            }
            starts.push_back(aligned_free_start);
            const u64 aligned_target = round_down(target, align);
            if (aligned_target >= free.start &&
                aligned_target < free_end) {
                starts.push_back(aligned_target);
            }
            u64 target_up = 0U;
            if (checked_round_up(target, align, &target_up) &&
                target_up >= free.start && target_up < free_end) {
                starts.push_back(target_up);
            }
            std::sort(starts.begin(), starts.end());
            starts.erase(std::unique(starts.begin(), starts.end()),
                         starts.end());

            for (const u64 candidate_start : starts) {
                if (candidate_start < free.start ||
                    candidate_start >= free_end) {
                    continue;
                }
                const u64 available = free_end - candidate_start;
                const u64 candidate_len =
                    std::min(available, max_len);
                if (candidate_len < min_len) {
                    continue;
                }
                const Extent candidate{candidate_start, candidate_len};
                const u64 distance =
                    target >= candidate.start && target < candidate.end()
                        ? 0U
                        : abs_difference(target, candidate.start);
                const u64 fragments =
                    (candidate.start > free.start ? 1U : 0U) +
                    (candidate.end() < free_end ? 1U : 0U);
                const Candidate current{candidate, distance, fragments};
                if (!best.has_value() ||
                    current.distance < best->distance ||
                    (current.distance == best->distance &&
                     current.split_fragments <
                         best->split_fragments) ||
                    (current.distance == best->distance &&
                     current.split_fragments ==
                         best->split_fragments &&
                     current.allocation.length >
                         best->allocation.length) ||
                    (current.distance == best->distance &&
                     current.split_fragments ==
                         best->split_fragments &&
                     current.allocation.length ==
                         best->allocation.length &&
                     current.allocation.start <
                         best->allocation.start)) {
                    best = current;
                }
            }
        }

        if (!best.has_value()) {
            status_ = Status::no_space;
            return std::nullopt;
        }
        const Extent& chosen = best->allocation;
        const auto containing =
            find_free_containing(chosen.start, chosen.end());
        if (!containing.has_value() ||
            !carve(*containing, chosen.start, chosen.end())) {
            status_ = Status::no_space;
            return std::nullopt;
        }
        allocated_.emplace(chosen.start, chosen.length);
        allocated_blocks_ += chosen.length;
        status_ = Status::ok;
        return chosen;
    }

    [[nodiscard]] std::optional<Extent> allocate_size_aligned(
        u64 min_len, u64 max_len, u64 sunit, u64 swidth) {
        if (min_len == 0U || max_len < min_len || sunit == 0U ||
            swidth == 0U) {
            status_ = Status::invalid_argument;
            return std::nullopt;
        }
        if (!prepare_operation(2U)) {
            return std::nullopt;
        }
        u64 length_alignment = 0U;
        if (!checked_lcm(sunit, swidth, &length_alignment)) {
            status_ = Status::invalid_argument;
            return std::nullopt;
        }

        struct Candidate {
            Extent allocation;
            u64 leftover = 0U;
            u64 fragments = 0U;
        };
        std::optional<Candidate> best;

        // cnt_tree_.extents() is length ordered, then start ordered.
        for (const Extent& free : cnt_tree_.extents()) {
            const u64 free_end = free.end();
            u64 aligned_start = 0U;
            if (!checked_round_up(free.start, sunit, &aligned_start)) {
                continue;
            }
            if (aligned_start >= free_end) {
                continue;
            }
            const u64 available = free_end - aligned_start;
            if (available < min_len) {
                continue;
            }

            // Prefer the smallest length that still satisfies the request;
            // this minimizes fragmentation while the cnt tree preserves the
            // length ordering.
            u64 candidate_len = 0U;
            if (!checked_round_up(min_len, length_alignment,
                                  &candidate_len) ||
                candidate_len > max_len || candidate_len > available) {
                continue;
            }

            const Extent candidate{aligned_start, candidate_len};
            const u64 leftover = free.length - candidate.length;
            const u64 fragments =
                (candidate.start > free.start ? 1U : 0U) +
                (candidate.end() < free_end ? 1U : 0U);
            const Candidate current{candidate, leftover, fragments};
            if (!best.has_value() || current.leftover < best->leftover ||
                (current.leftover == best->leftover &&
                 current.fragments < best->fragments) ||
                (current.leftover == best->leftover &&
                 current.fragments == best->fragments &&
                 current.allocation.start <
                     best->allocation.start)) {
                best = current;
            }
        }

        if (!best.has_value()) {
            status_ = Status::no_space;
            return std::nullopt;
        }
        const Extent& chosen = best->allocation;
        const auto containing =
            find_free_containing(chosen.start, chosen.end());
        if (!containing.has_value() ||
            !carve(*containing, chosen.start, chosen.end())) {
            status_ = Status::no_space;
            return std::nullopt;
        }
        allocated_.emplace(chosen.start, chosen.length);
        allocated_blocks_ += chosen.length;
        status_ = Status::ok;
        return chosen;
    }

    [[nodiscard]] bool free_extent(u64 start, u64 len) {
        if (len == 0U) {
            status_ = Status::invalid_argument;
            return false;
        }
        u64 end = 0U;
        if (add_overflow(start, len, &end) || end > total_blocks_) {
            status_ = Status::out_of_bounds;
            return false;
        }
        if (!prepare_operation(1U)) {
            return false;
        }

        auto cursor = allocated_.upper_bound(start);
        if (cursor != allocated_.begin()) {
            --cursor;
        }
        if (cursor == allocated_.end() || cursor->first > start ||
            cursor->first + cursor->second <= start) {
            status_ = find_free_containing(start, end).has_value()
                          ? Status::duplicate_free
                          : Status::not_allocated;
            return false;
        }

        // Verify full coverage before mutating either the allocation map or
        // the free-space trees.
        u64 covered = start;
        auto scan = cursor;
        while (covered < end) {
            if (scan == allocated_.end() || scan->first > covered) {
                status_ = (scan != allocated_.end() &&
                           scan->first > covered &&
                           scan->first < end)
                              ? Status::duplicate_free
                              : Status::not_allocated;
                return false;
            }
            const u64 allocation_end = scan->first + scan->second;
            if (allocation_end <= covered) {
                ++scan;
                continue;
            }
            covered = std::min(allocation_end, end);
            if (covered < end) {
                ++scan;
            }
        }

        // Carry out the allocation-map split only after validation succeeded.
        auto erase_begin = cursor;
        auto erase_end = scan;
        if (erase_end != allocated_.end() &&
            erase_end->first < end) {
            ++erase_end;
        }
        std::vector<std::pair<u64, u64>> replacements;
        for (auto it = erase_begin; it != erase_end; ++it) {
            const u64 allocation_start = it->first;
            const u64 allocation_end = allocation_start + it->second;
            if (allocation_start < start) {
                replacements.emplace_back(
                    allocation_start, start - allocation_start);
            }
            if (allocation_end > end) {
                replacements.emplace_back(end, allocation_end - end);
            }
        }
        allocated_.erase(erase_begin, erase_end);
        allocated_blocks_ -= len;
        for (const auto& replacement : replacements) {
            allocated_.emplace(replacement.first, replacement.second);
        }

        if (!add_free_range(start, end)) {
            status_ = Status::invariant_violation;
            return false;
        }
        status_ = Status::ok;
        return true;
    }

    [[nodiscard]] bool rebalance_agfl() {
        try {
            rebalance_agfl_impl();
            status_ = Status::ok;
            return true;
        } catch (const AgflEmpty&) {
            status_ = Status::agfl_exhausted;
            return false;
        } catch (const std::exception&) {
            status_ = Status::internal_error;
            return false;
        }
    }

    [[nodiscard]] Status status() const noexcept { return status_; }
    [[nodiscard]] u64 total_blocks() const noexcept { return total_blocks_; }
    [[nodiscard]] u64 free_block_count() const noexcept {
        return free_blocks_;
    }
    [[nodiscard]] u64 allocated_block_count() const noexcept {
        return allocated_blocks_;
    }
    [[nodiscard]] u64 agfl_block_count() const noexcept {
        return static_cast<u64>(agfl_.size());
    }
    [[nodiscard]] u64 metadata_block_count() const noexcept {
        return metadata_blocks_;
    }
    [[nodiscard]] u64 agfl_min() const noexcept {
        return 2U * (static_cast<u64>(bno_tree_.height()) +
                     static_cast<u64>(cnt_tree_.height()));
    }
    [[nodiscard]] u64 agfl_high() const noexcept {
        return agfl_min() + static_cast<u64>(margin_);
    }
    [[nodiscard]] u32 agfl_margin() const noexcept { return margin_; }

    [[nodiscard]] u32 bno_height() const noexcept {
        return bno_tree_.height();
    }
    [[nodiscard]] u32 cnt_height() const noexcept {
        return cnt_tree_.height();
    }
    [[nodiscard]] std::size_t bno_node_count() const noexcept {
        return bno_tree_.node_count();
    }
    [[nodiscard]] std::size_t cnt_node_count() const noexcept {
        return cnt_tree_.node_count();
    }
    [[nodiscard]] u64 bno_split_count() const noexcept {
        return bno_tree_.split_count();
    }
    [[nodiscard]] u64 cnt_split_count() const noexcept {
        return cnt_tree_.split_count();
    }
    [[nodiscard]] u64 bno_merge_count() const noexcept {
        return bno_tree_.merge_count();
    }
    [[nodiscard]] u64 cnt_merge_count() const noexcept {
        return cnt_tree_.merge_count();
    }

    [[nodiscard]] std::vector<Extent> bno_extents() const {
        return bno_tree_.extents();
    }
    [[nodiscard]] std::vector<Extent> cnt_extents() const {
        return cnt_tree_.extents();
    }
    [[nodiscard]] std::vector<Extent> allocated_extents() const {
        std::vector<Extent> result;
        result.reserve(allocated_.size());
        for (const auto& item : allocated_) {
            result.push_back(Extent{item.first, item.second});
        }
        return result;
    }
    [[nodiscard]] std::vector<u64> agfl_blocks() const { return agfl_; }

    [[nodiscard]] bool trees_mirrored() const {
        std::vector<Extent> bno = bno_tree_.extents();
        std::vector<Extent> cnt = cnt_tree_.extents();
        std::sort(cnt.begin(), cnt.end(),
                  [](const Extent& lhs, const Extent& rhs) {
                      return lhs.start < rhs.start ||
                             (lhs.start == rhs.start &&
                              lhs.length < rhs.length);
                  });
        return bno == cnt;
    }

    [[nodiscard]] bool no_adjacent_free_extents() const {
        const auto extents = bno_tree_.extents();
        for (std::size_t i = 1; i < extents.size(); ++i) {
            if (extents[i - 1U].end() >= extents[i].start) {
                return false;
            }
        }
        return true;
    }

    [[nodiscard]] bool audit(std::string* error) const {
        std::string tree_error;
        if (!bno_tree_.validate(&tree_error)) {
            set_audit_error(error, "bno tree: " + tree_error);
            return false;
        }
        if (!cnt_tree_.validate(&tree_error)) {
            set_audit_error(error, "cnt tree: " + tree_error);
            return false;
        }
        if (!trees_mirrored()) {
            set_audit_error(error, "bno and cnt trees are not mirrors");
            return false;
        }
        if (!no_adjacent_free_extents()) {
            set_audit_error(error,
                            "adjacent free extents were not coalesced");
            return false;
        }

        u64 free_total = 0U;
        std::vector<Extent> occupied;
        const auto free = bno_tree_.extents();
        for (const Extent& extent : free) {
            if (extent.length == 0U || extent.end() < extent.start ||
                extent.end() > total_blocks_) {
                set_audit_error(error, "invalid free extent");
                return false;
            }
            free_total += extent.length;
            occupied.push_back(extent);
        }
        for (const auto& item : allocated_) {
            if (item.second == 0U ||
                item.first > total_blocks_ ||
                item.second > total_blocks_ - item.first) {
                set_audit_error(error, "invalid allocated extent");
                return false;
            }
            occupied.push_back(Extent{item.first, item.second});
        }
        for (const u64 block : agfl_) {
            if (block >= total_blocks_) {
                set_audit_error(error, "AGFL block outside AG");
                return false;
            }
            occupied.push_back(Extent{block, 1U});
        }
        std::sort(occupied.begin(), occupied.end(),
                  [](const Extent& lhs, const Extent& rhs) {
                      return lhs.start < rhs.start ||
                             (lhs.start == rhs.start &&
                              lhs.length < rhs.length);
                  });
        for (std::size_t i = 1; i < occupied.size(); ++i) {
            if (occupied[i - 1U].end() > occupied[i].start) {
                set_audit_error(error,
                                "free, allocated, or AGFL ranges overlap");
                return false;
            }
        }

        const u64 allocated_total = allocated_block_count();
        const u64 agfl_total = static_cast<u64>(agfl_.size());
        if (free_total != free_blocks_) {
            set_audit_error(error, "cached free block count is stale");
            return false;
        }
        if (allocated_total != allocated_blocks_) {
            set_audit_error(error, "cached allocated block count is stale");
            return false;
        }
        u64 known_total = 0U;
        if (add_overflow(free_total, allocated_total, &known_total) ||
            add_overflow(known_total, agfl_total, &known_total) ||
            add_overflow(known_total, metadata_blocks_, &known_total)) {
            set_audit_error(error, "block accounting overflow");
            return false;
        }
        if (known_total != total_blocks_) {
            std::ostringstream stream;
            stream << "block conservation failed: free=" << free_total
                   << " allocated=" << allocated_total
                   << " agfl=" << agfl_total
                   << " metadata=" << metadata_blocks_
                   << " total=" << total_blocks_;
            set_audit_error(error, stream.str());
            return false;
        }
        return true;
    }

private:
    static void set_audit_error(std::string* error, std::string message) {
        if (error != nullptr) {
            *error = std::move(message);
        }
    }

    [[nodiscard]] u64 allocate_metadata_block() {
        if (!recycled_metadata_.empty()) {
            const u64 block = recycled_metadata_.back();
            recycled_metadata_.pop_back();
            return block;
        }
        if (agfl_.empty()) {
            throw AgflEmpty();
        }
        const u64 block = agfl_.back();
        agfl_.pop_back();
        ++metadata_blocks_;
        return block;
    }

    void release_metadata_block(u64 block) {
        recycled_metadata_.push_back(block);
    }

    [[nodiscard]] bool prepare_operation(std::size_t inserts_per_tree) {
        try {
            rebalance_agfl_impl();
            const u64 split_reserve =
                static_cast<u64>(inserts_per_tree) *
                (static_cast<u64>(bno_tree_.height()) +
                 static_cast<u64>(cnt_tree_.height()));
            if (!top_up_to(split_reserve)) {
                status_ = Status::agfl_exhausted;
                return false;
            }
            status_ = Status::ok;
            return true;
        } catch (const AgflEmpty&) {
            status_ = Status::agfl_exhausted;
            return false;
        } catch (const std::exception&) {
            status_ = Status::internal_error;
            return false;
        }
    }

    [[nodiscard]] bool insert_free_extent(const Extent& extent) {
        if (!bno_tree_.insert(extent)) {
            return false;
        }
        if (!cnt_tree_.insert(extent)) {
            const auto bno_key = BnoOf{}(extent);
            (void)bno_tree_.erase(bno_key);
            return false;
        }
        return true;
    }

    [[nodiscard]] std::optional<Extent> find_free_containing(
        u64 start, u64 end) const {
        if (start >= end) {
            return std::nullopt;
        }
        std::optional<Extent> candidate;
        const auto lower = bno_tree_.lower_bound(BnoKey{start, 0U});
        if (lower.has_value() && lower->start == start) {
            candidate = lower;
        } else {
            candidate = bno_tree_.predecessor(BnoKey{start, 0U});
        }
        if (!candidate.has_value() || start < candidate->start ||
            end > candidate->end()) {
            return std::nullopt;
        }
        return candidate;
    }

    [[nodiscard]] bool add_free_range(u64 start, u64 end) {
        if (start >= end) {
            return false;
        }
        u64 merged_start = start;
        u64 merged_end = end;
        const auto left = bno_tree_.predecessor(BnoKey{start, 0U});
        if (left.has_value() && left->end() == start) {
            merged_start = left->start;
            (void)bno_tree_.erase(BnoOf{}(*left));
            (void)cnt_tree_.erase(CntOf{}(*left));
        }
        const auto right = bno_tree_.lower_bound(BnoKey{end, 0U});
        if (right.has_value() && right->start == end) {
            merged_end = right->end();
            (void)bno_tree_.erase(BnoOf{}(*right));
            (void)cnt_tree_.erase(CntOf{}(*right));
        }
        if (!insert_free_extent(
                Extent{merged_start, merged_end - merged_start})) {
            return false;
        }
        free_blocks_ += end - start;
        return true;
    }

    [[nodiscard]] bool carve(const Extent& containing, u64 start, u64 end) {
        (void)bno_tree_.erase(BnoOf{}(containing));
        (void)cnt_tree_.erase(CntOf{}(containing));
        const u64 containing_end = containing.end();
        free_blocks_ -= end - start;
        if (start > containing.start) {
            if (!insert_free_extent(
                    Extent{containing.start, start - containing.start})) {
                return false;
            }
        }
        if (end < containing_end) {
            if (!insert_free_extent(Extent{end, containing_end - end})) {
                return false;
            }
        }
        return true;
    }

    [[nodiscard]] bool top_up_to(u64 target) {
        u64 guard = 0U;
        while (agfl_block_count() < target) {
            if (++guard > total_blocks_ + 64U) {
                return false;
            }
            const u64 before = agfl_block_count();
            if (!take_blocks_from_free_tree(target - before)) {
                return false;
            }
            if (agfl_block_count() == before && target > before) {
                return false;
            }
        }
        return true;
    }

    [[nodiscard]] bool take_blocks_from_free_tree(u64 count) {
        if (count == 0U) {
            return true;
        }
        const auto source_optional = bno_tree_.first();
        if (!source_optional.has_value()) {
            return false;
        }

        // Remove one extent first, reserve enough blocks, and only then put
        // the remainder back. This intentionally avoids recursively invoking
        // ordinary allocation while the reserve is being replenished.
        const Extent source = *source_optional;
        (void)bno_tree_.erase(BnoOf{}(source));
        (void)cnt_tree_.erase(CntOf{}(source));
        const u64 taken = std::min(count, source.length);
        for (u64 i = 0U; i < taken; ++i) {
            agfl_.push_back(source.end() - 1U - i);
        }
        free_blocks_ -= taken;
        if (taken < source.length) {
            if (!insert_free_extent(
                    Extent{source.start, source.length - taken})) {
                return false;
            }
        }
        return true;
    }

    void rebalance_agfl_impl() {
        u64 guard = 0U;
        while (true) {
            if (++guard > total_blocks_ + 128U) {
                throw std::runtime_error("AGFL rebalance did not converge");
            }
            const u64 minimum = agfl_min();
            const u64 high = minimum + static_cast<u64>(margin_);
            if (agfl_block_count() < minimum) {
                const u64 needed = minimum - agfl_block_count();
                if (!take_blocks_from_free_tree(needed)) {
                    break;
                }
                continue;
            }
            if (agfl_block_count() > high) {
                // Moving the final blocks out of an empty tree raises min_fl
                // by four. Do not start a drain that cannot both populate
                // the trees and retain the new reserve.
                const u64 minimum_after = minimum + 4U;
                const u64 total_free_blocks =
                    free_blocks_ + agfl_block_count();
                if (total_free_blocks <= minimum_after) {
                    break;
                }
                if (agfl_.empty()) {
                    throw std::runtime_error(
                        "AGFL watermark accounting is inconsistent");
                }
                const u64 block = agfl_.back();
                agfl_.pop_back();
                if (!add_free_range(block, block + 1U)) {
                    break;
                }
                continue;
            }
            break;
        }
    }

    u64 total_blocks_ = 0U;
    u64 free_blocks_ = 0U;
    u64 allocated_blocks_ = 0U;
    u32 margin_ = 0U;
    BPlusTree<BnoKey, BnoOf> bno_tree_;
    BPlusTree<CntKey, CntOf> cnt_tree_;
    std::map<u64, u64> allocated_;
    std::vector<u64> agfl_;
    std::vector<u64> recycled_metadata_;
    u64 metadata_blocks_ = 0U;
    mutable Status status_ = Status::ok;
};

std::string_view to_string(Status status) noexcept {
    switch (status) {
        case Status::ok:
            return "ok";
        case Status::invalid_argument:
            return "invalid argument";
        case Status::out_of_bounds:
            return "out of bounds";
        case Status::no_space:
            return "no space";
        case Status::not_allocated:
            return "not allocated";
        case Status::duplicate_free:
            return "duplicate free";
        case Status::agfl_exhausted:
            return "AGFL exhausted";
        case Status::invariant_violation:
            return "invariant violation";
        case Status::internal_error:
            return "internal error";
    }
    return "unknown";
}

Allocator::Allocator(const Config& config)
    : impl_(std::make_unique<Impl>(config)) {}

Allocator::Allocator(u64 block_count, u32 order, u32 agfl_margin)
    : Allocator(Config{block_count, order, agfl_margin}) {}

Allocator::~Allocator() = default;

Allocator::Allocator(Allocator&&) noexcept = default;

Allocator& Allocator::operator=(Allocator&&) noexcept = default;

std::optional<Extent> Allocator::allocate_exact(u64 blk, u64 len) {
    return impl_->allocate_exact(blk, len);
}

std::optional<Extent> Allocator::allocate_near(u64 target, u64 min_len,
                                               u64 max_len, u64 align) {
    return impl_->allocate_near(target, min_len, max_len, align);
}

std::optional<Extent> Allocator::allocate_size_aligned(u64 min_len,
                                                       u64 max_len,
                                                       u64 sunit, u64 swidth) {
    return impl_->allocate_size_aligned(min_len, max_len, sunit, swidth);
}

std::optional<Extent> Allocator::EXACT_AT(u64 blk, u64 len) {
    return allocate_exact(blk, len);
}

std::optional<Extent> Allocator::NEAR_BNO(u64 target, u64 min_len,
                                          u64 max_len, u64 align) {
    return allocate_near(target, min_len, max_len, align);
}

std::optional<Extent> Allocator::SIZE_ALIGNED(u64 min_len, u64 max_len,
                                              u64 sunit, u64 swidth) {
    return allocate_size_aligned(min_len, max_len, sunit, swidth);
}

bool Allocator::free_extent(u64 start, u64 len) {
    return impl_->free_extent(start, len);
}

bool Allocator::free_extent(const Extent& extent) {
    return free_extent(extent.start, extent.length);
}

bool Allocator::rebalance_agfl() { return impl_->rebalance_agfl(); }

Status Allocator::status() const noexcept { return impl_->status(); }

u64 Allocator::total_blocks() const noexcept { return impl_->total_blocks(); }

u64 Allocator::free_block_count() const noexcept {
    return impl_->free_block_count();
}

u64 Allocator::allocated_block_count() const noexcept {
    return impl_->allocated_block_count();
}

u64 Allocator::agfl_block_count() const noexcept {
    return impl_->agfl_block_count();
}

u64 Allocator::metadata_block_count() const noexcept {
    return impl_->metadata_block_count();
}

u64 Allocator::agfl_size() const noexcept { return impl_->agfl_block_count(); }

u64 Allocator::agfl_min() const noexcept { return impl_->agfl_min(); }

u64 Allocator::agfl_high() const noexcept { return impl_->agfl_high(); }

u32 Allocator::agfl_margin() const noexcept { return impl_->agfl_margin(); }

u32 Allocator::bno_height() const noexcept { return impl_->bno_height(); }

u32 Allocator::cnt_height() const noexcept { return impl_->cnt_height(); }

std::size_t Allocator::bno_node_count() const noexcept {
    return impl_->bno_node_count();
}

std::size_t Allocator::cnt_node_count() const noexcept {
    return impl_->cnt_node_count();
}

u64 Allocator::bno_split_count() const noexcept {
    return impl_->bno_split_count();
}

u64 Allocator::cnt_split_count() const noexcept {
    return impl_->cnt_split_count();
}

u64 Allocator::bno_merge_count() const noexcept {
    return impl_->bno_merge_count();
}

u64 Allocator::cnt_merge_count() const noexcept {
    return impl_->cnt_merge_count();
}

std::vector<Extent> Allocator::bno_extents() const {
    return impl_->bno_extents();
}

std::vector<Extent> Allocator::cnt_extents() const {
    return impl_->cnt_extents();
}

std::vector<Extent> Allocator::allocated_extents() const {
    return impl_->allocated_extents();
}

std::vector<u64> Allocator::agfl_blocks() const { return impl_->agfl_blocks(); }

bool Allocator::audit(std::string* error) const { return impl_->audit(error); }

bool Allocator::trees_mirrored() const { return impl_->trees_mirrored(); }

bool Allocator::no_adjacent_free_extents() const {
    return impl_->no_adjacent_free_extents();
}

}  // namespace xfs_ag
