#ifndef HEIF_GUARD_BOX_TREE_HPP
#define HEIF_GUARD_BOX_TREE_HPP

#include "heif_guard/heif_guard.hpp"

#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

namespace heif_guard::detail {

constexpr std::uint32_t make_tag(char a, char b, char c, char d) {
  return (static_cast<std::uint32_t>(static_cast<unsigned char>(a)) << 24) |
         (static_cast<std::uint32_t>(static_cast<unsigned char>(b)) << 16) |
         (static_cast<std::uint32_t>(static_cast<unsigned char>(c)) << 8) |
         static_cast<std::uint32_t>(static_cast<unsigned char>(d));
}

std::string tag_to_string(std::uint32_t tag);

// Known ISO BMFF container boxes whose payload is a sequence of child boxes.
bool is_container_tag(std::uint32_t tag);

// FullBox containers: after the 8-byte box header there are 4 bytes
// (version + flags) before the first child box.
bool is_fullbox_container_tag(std::uint32_t tag);

struct BoxNode {
  std::uint32_t tag = 0;
  std::string tag_text;

  std::uint64_t start = 0;        // absolute offset of the size field
  std::uint64_t header_size = 8;  // 8 or 16 for size == 1
  std::uint64_t payload_start = 0;
  std::uint64_t declared_end = 0; // end implied by the size field (may wrap/overrun)
  std::uint64_t usable_end = 0;   // min(declared_end, enclosing range end)

  std::uint32_t size_field = 0;  // raw 32-bit size
  std::uint64_t large_size = 0;  // valid when size_field == 1
  bool size_zero = false;        // size == 0 => extends to range end
  bool large_form = false;       // size == 1
  bool header_complete = true;   // full header bytes were present

  int parent = -1;               // index into BoxTree::nodes, -1 for top level
  std::vector<int> children;
  std::string path;              // e.g. "/meta[0]/iloc[0]"

  std::size_t payload_size() const {
    return usable_end >= payload_start
               ? static_cast<std::size_t>(usable_end - payload_start)
               : 0;
  }
};

struct BoxTree {
  std::vector<BoxNode> nodes;
};

// Walks the whole file and builds the box tree. Every framing violation is
// recorded as a Diagnostic; the walk is strictly bounded by the input buffer
// and never follows a declared size outside the enclosing range.
void build_box_tree(const std::uint8_t* data, std::size_t size,
                    const Limits& limits, std::vector<Diagnostic>& diags,
                    BoxTree& tree);

} // namespace heif_guard::detail

#endif // HEIF_GUARD_BOX_TREE_HPP
