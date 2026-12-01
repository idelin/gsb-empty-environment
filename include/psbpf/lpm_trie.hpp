#pragma once

#include <cstdint>
#include <vector>

#include "psbpf/bpf_map.hpp"
#include "psbpf/types.hpp"

namespace psbpf {

// Binary longest-prefix-match trie over the bit stream of an IP family.
// One instance serves exactly one family (V4 = 32 bits, V6 = 128 bits);
// the policy table owns one trie per family so cross-family prefixes can
// never collide. Nodes are index-addressed into a contiguous vector, which
// makes a freshly built staging trie cheap to publish and trivial to free.
template <typename Value>
class LpmTrie {
 public:
  explicit LpmTrie(IpFamily family) : family_(family) {
    nodes_.push_back(Node{});
  }

  LpmTrie(const LpmTrie&) = delete;
  LpmTrie& operator=(const LpmTrie&) = delete;
  LpmTrie(LpmTrie&&) noexcept = default;
  LpmTrie& operator=(LpmTrie&&) noexcept = default;

  IpFamily family() const noexcept { return family_; }
  std::size_t size() const noexcept { return terminal_count_; }

  bool insert(const Cidr& prefix, const Value& value) {
    if (prefix.network.family != family_) return false;
    const uint8_t max_bits = family_ == IpFamily::V4 ? 32U : 128U;
    if (prefix.prefix_len > max_bits) return false;

    std::size_t current = 0;
    for (uint8_t bit_index = 0; bit_index < prefix.prefix_len; ++bit_index) {
      const int bit = static_cast<int>(prefix.network.bit_at(bit_index));
      const int next = nodes_[current].child[bit];
      if (next < 0) {
        const std::size_t new_index = nodes_.size();
        nodes_.push_back(Node{});
        nodes_[current].child[bit] = static_cast<int>(new_index);
        current = new_index;
      } else {
        current = static_cast<std::size_t>(next);
      }
    }

    Node& terminal = nodes_[current];
    if (!terminal.terminal) {
      terminal.terminal = true;
      ++terminal_count_;
    }
    terminal.prefix_len = prefix.prefix_len;
    terminal.value = value;
    return true;
  }

  bool erase(const Cidr& prefix) noexcept {
    if (prefix.network.family != family_) return false;
    std::size_t current = 0;
    for (uint8_t bit_index = 0; bit_index < prefix.prefix_len; ++bit_index) {
      const int bit = static_cast<int>(prefix.network.bit_at(bit_index));
      const int next = nodes_[current].child[bit];
      if (next < 0) return false;
      current = static_cast<std::size_t>(next);
    }
    if (!nodes_[current].terminal) return false;
    nodes_[current].terminal = false;
    nodes_[current].prefix_len = 0;
    --terminal_count_;
    return true;
  }

  // Returns the value of the longest matching prefix, or nullptr.
  // The returned pointer stays valid until the trie is mutated or destroyed;
  // published banks are never mutated during concurrent reads.
  const Value* longest_match(const IpAddr& address) const noexcept {
    if (address.family != family_) return nullptr;
    const uint8_t total_bits = family_ == IpFamily::V4 ? 32U : 128U;

    const Value* best = nullptr;
    std::size_t current = 0;
    if (nodes_[current].terminal) best = &nodes_[current].value;

    for (uint8_t bit_index = 0; bit_index < total_bits; ++bit_index) {
      const int bit = static_cast<int>(address.bit_at(bit_index));
      const int next = nodes_[current].child[bit];
      if (next < 0) break;
      current = static_cast<std::size_t>(next);
      if (nodes_[current].terminal) best = &nodes_[current].value;
    }
    return best;
  }

  void clear() noexcept {
    nodes_.clear();
    nodes_.push_back(Node{});
    terminal_count_ = 0;
  }

  struct Rule {
    Cidr cidr;
    Value value;
  };

  // Enumerates all terminal prefixes (used by tests and tooling).
  std::vector<Rule> rules() const {
    std::vector<Rule> result;
    result.reserve(terminal_count_);

    struct Frame {
      std::size_t node;
      uint8_t depth;
      std::array<uint8_t, 16> network{};
    };

    std::vector<Frame> stack;
    stack.push_back(Frame{0, 0, {}});
    while (!stack.empty()) {
      Frame frame = stack.back();
      stack.pop_back();
      const Node& node = nodes_[frame.node];
      if (node.terminal) {
        Rule rule;
        rule.cidr.network.bytes = frame.network;
        rule.cidr.network.family = family_;
        rule.cidr.prefix_len = node.prefix_len;
        rule.value = node.value;
        result.push_back(std::move(rule));
      }
      for (int bit = 0; bit < 2; ++bit) {
        const int child = node.child[bit];
        if (child < 0) continue;
        Frame next_frame = frame;
        next_frame.node = static_cast<std::size_t>(child);
        next_frame.depth = static_cast<uint8_t>(frame.depth + 1U);
        if (bit == 1) {
          const std::size_t byte_index = frame.depth >> 3;
          const unsigned shift = 7U - static_cast<unsigned>(frame.depth & 7U);
          next_frame.network[byte_index] =
              static_cast<uint8_t>(next_frame.network[byte_index] |
                                   static_cast<uint8_t>(1U << shift));
        }
        stack.push_back(next_frame);
      }
    }
    return result;
  }

  BpfMapInfo map_info() const {
    BpfMapInfo info;
    info.type = BpfMapType::LpmTrie;
    info.key_size = static_cast<uint32_t>(sizeof(Cidr));
    info.value_size = static_cast<uint32_t>(sizeof(Value));
    info.max_entries = static_cast<uint32_t>(terminal_count_);
    return info;
  }

 private:
  struct Node {
    int child[2] = {-1, -1};
    bool terminal = false;
    uint8_t prefix_len = 0;
    Value value{};
  };

  IpFamily family_;
  std::vector<Node> nodes_;
  std::size_t terminal_count_ = 0;
};

}  // namespace psbpf
