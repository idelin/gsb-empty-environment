#ifndef SRV6_PREFIX_TABLE_HPP
#define SRV6_PREFIX_TABLE_HPP

#include <array>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <optional>
#include <utility>

namespace srv6 {

// Longest-prefix-match table over fixed-width network-order addresses.
//
// The table is a binary radix trie: one bit of the address per level.  Lookup
// walks at most N*8 bits and remembers the deepest node that carries a value,
// which is exactly the longest matching prefix.  Inserting an existing prefix
// replaces the stored value without changing the shape of the trie.
template <std::size_t N, typename T>
class PrefixTable {
public:
    PrefixTable() = default;
    PrefixTable(const PrefixTable&) = delete;
    PrefixTable& operator=(const PrefixTable&) = delete;
    PrefixTable(PrefixTable&&) noexcept = default;
    PrefixTable& operator=(PrefixTable&&) noexcept = default;
    ~PrefixTable() = default;

    bool insert(const std::array<std::uint8_t, N>& prefix, unsigned prefix_len, T value) {
        if (prefix_len > N * 8u) {
            return false;
        }
        Node* node = &root_;
        for (std::size_t i = 0; i < static_cast<std::size_t>(prefix_len); ++i) {
            const std::size_t bit = bitAt(prefix, i);
            if (!node->child[bit]) {
                node->child[bit] = std::make_unique<Node>();
            }
            node = node->child[bit].get();
        }
        if (!node->value.has_value()) {
            ++entries_;
        }
        node->value = std::move(value);
        return true;
    }

    const T* lookup(const std::array<std::uint8_t, N>& address) const noexcept {
        const Node* node = &root_;
        const T* best = node->value ? &node->value.value() : nullptr;
        for (std::size_t i = 0; i < N * 8u; ++i) {
            const std::size_t bit = bitAt(address, i);
            node = node->child[bit].get();
            if (node == nullptr) {
                break;
            }
            if (node->value.has_value()) {
                best = &node->value.value();
            }
        }
        return best;
    }

    std::size_t size() const noexcept { return entries_; }

    void clear() noexcept {
        root_ = Node{};
        entries_ = 0;
    }

private:
    struct Node {
        std::unique_ptr<Node> child[2];
        std::optional<T> value;
    };

    static std::size_t bitAt(const std::array<std::uint8_t, N>& address,
                             std::size_t bit_index) noexcept {
        const std::size_t byte_index = bit_index / 8u;
        const unsigned shift = static_cast<unsigned>(7u - (bit_index % 8u));
        return static_cast<std::size_t>((address[byte_index] >> shift) & 1u);
    }

    Node root_;
    std::size_t entries_ = 0;
};

}  // namespace srv6

#endif  // SRV6_PREFIX_TABLE_HPP
