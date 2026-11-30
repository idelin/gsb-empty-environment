#pragma once

#include <cstddef>
#include <cstdint>

namespace rdma_sim {

// Interval tree keyed on half-open virtual address ranges [start, end).
// Each range carries an active-invalidation reference count, mirroring the
// per-range nested invalidate_range_start/end accounting used by the kernel's
// mmu_notifier subsystem. Overlap queries are O(log n) amortized thanks to a
// treap augmented with each subtree's maximum end address.
class IntervalTree {
public:
    IntervalTree() = default;
    IntervalTree(const IntervalTree&) = delete;
    IntervalTree& operator=(const IntervalTree&) = delete;

    ~IntervalTree() { clear(); }

    void add(std::uint64_t start, std::uint64_t end) {
        Node* node = find_equal(root_, start, end);
        if (node != nullptr) {
            ++node->ref_count;
            return;
        }
        node = new Node(start, end, next_priority());
        insert(root_, node);
    }

    void remove(std::uint64_t start, std::uint64_t end) {
        Node* node = find_equal(root_, start, end);
        if (node == nullptr) {
            return;
        }
        --node->ref_count;
        if (node->ref_count == 0U) {
            erase(root_, start, end);
        }
    }

    bool overlaps_any(std::uint64_t start, std::uint64_t end) const {
        return overlaps_impl(root_, start, end);
    }

    std::uint32_t active_count(std::uint64_t start,
                               std::uint64_t end) const {
        std::uint32_t count = 0;
        count_active_impl(root_, start, end, count);
        return count;
    }

    bool empty() const noexcept { return root_ == nullptr; }

    void clear() {
        destroy(root_);
        root_ = nullptr;
    }

private:
    struct Node {
        std::uint64_t start{0};
        std::uint64_t end{0};
        std::uint64_t max_end{0};
        std::uint64_t priority{0};
        std::uint32_t ref_count{1};
        Node* left{nullptr};
        Node* right{nullptr};

        Node(std::uint64_t s, std::uint64_t e, std::uint64_t p)
            : start(s), end(e), max_end(e), priority(p) {}
    };

    static bool less(std::uint64_t a_start, std::uint64_t a_end,
                     std::uint64_t b_start, std::uint64_t b_end) {
        return (a_start < b_start) || (a_start == b_start && a_end < b_end);
    }

    static bool intersects(std::uint64_t a_start, std::uint64_t a_end,
                           std::uint64_t b_start, std::uint64_t b_end) {
        return a_start < b_end && b_start < a_end;
    }

    static std::uint64_t max3(std::uint64_t a, std::uint64_t b,
                              std::uint64_t c) {
        std::uint64_t m = (a > b) ? a : b;
        return (m > c) ? m : c;
    }

    static void pull(Node* node) {
        if (node == nullptr) {
            return;
        }
        std::uint64_t m = node->end;
        if (node->left != nullptr && node->left->max_end > m) {
            m = node->left->max_end;
        }
        if (node->right != nullptr && node->right->max_end > m) {
            m = node->right->max_end;
        }
        node->max_end = m;
    }

    static void rotate_right(Node*& node) {
        Node* pivot = node->left;
        node->left = pivot->right;
        pivot->right = node;
        pull(node);
        pull(pivot);
        node = pivot;
    }

    static void rotate_left(Node*& node) {
        Node* pivot = node->right;
        node->right = pivot->left;
        pivot->left = node;
        pull(node);
        pull(pivot);
        node = pivot;
    }

    static void insert(Node*& node, Node* in) {
        if (node == nullptr) {
            node = in;
            return;
        }
        if (less(in->start, in->end, node->start, node->end)) {
            insert(node->left, in);
            if (node->left->priority > node->priority) {
                rotate_right(node);
                return;
            }
        } else {
            insert(node->right, in);
            if (node->right->priority > node->priority) {
                rotate_left(node);
                return;
            }
        }
        pull(node);
    }

    static Node* find_equal(Node* node, std::uint64_t start,
                            std::uint64_t end) {
        while (node != nullptr) {
            if (node->start == start && node->end == end) {
                return node;
            }
            if (less(start, end, node->start, node->end)) {
                node = node->left;
            } else {
                node = node->right;
            }
        }
        return nullptr;
    }

    static void erase(Node*& node, std::uint64_t start, std::uint64_t end) {
        if (node == nullptr) {
            return;
        }
        if (node->start == start && node->end == end) {
            if (node->left == nullptr || node->right == nullptr) {
                Node* child = (node->left != nullptr) ? node->left : node->right;
                delete node;
                node = child;
                return;
            }
            if (node->left->priority > node->right->priority) {
                rotate_right(node);
            } else {
                rotate_left(node);
            }
        }
        if (less(start, end, node->start, node->end)) {
            erase(node->left, start, end);
        } else {
            erase(node->right, start, end);
        }
        pull(node);
    }

    static bool overlaps_impl(const Node* node, std::uint64_t start,
                              std::uint64_t end) {
        // Interval overlap cannot be pruned by BST key order: a matching
        // interval can live in either subtree regardless of where the query
        // starts. The only valid pruning rule is the augmented max_end.
        if (node == nullptr || start >= node->max_end) {
            return false;
        }
        if (intersects(node->start, node->end, start, end)) {
            return true;
        }
        return overlaps_impl(node->left, start, end) ||
               overlaps_impl(node->right, start, end);
    }

    static void count_active_impl(const Node* node, std::uint64_t start,
                                  std::uint64_t end,
                                  std::uint32_t& count) {
        if (node == nullptr || start >= node->max_end) {
            return;
        }
        if (intersects(node->start, node->end, start, end)) {
            count += node->ref_count;
        }
        count_active_impl(node->left, start, end, count);
        count_active_impl(node->right, start, end, count);
    }

    static void destroy(Node* node) {
        if (node == nullptr) {
            return;
        }
        destroy(node->left);
        destroy(node->right);
        delete node;
    }

    std::uint64_t next_priority() {
        std::uint64_t z = (++counter_ += 0x9e3779b97f4a7c15ULL);
        z = (z ^ (z >> 30U)) * 0xbf58476d1ce4e5b9ULL;
        z = (z ^ (z >> 27U)) * 0x94d049bb133111ebULL;
        return z ^ (z >> 31U);
    }

    Node* root_{nullptr};
    std::uint64_t counter_{0};
};

}  // namespace rdma_sim
