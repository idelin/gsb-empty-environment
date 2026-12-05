#include "box_tree.hpp"

#include "byte_reader.hpp"

namespace heif_guard::detail {

using heif_guard::Diagnostic;
using heif_guard::DiagnosticCode;
using heif_guard::Severity;

std::string tag_to_string(std::uint32_t tag) {
  char text[5] = {
      static_cast<char>((tag >> 24) & 0xFFu),
      static_cast<char>((tag >> 16) & 0xFFu),
      static_cast<char>((tag >> 8) & 0xFFu),
      static_cast<char>(tag & 0xFFu),
      '\0',
  };
  return std::string(text, 4);
}

bool is_container_tag(std::uint32_t tag) {
  return tag == make_tag('m', 'e', 't', 'a') ||
         tag == make_tag('i', 'i', 'n', 'f') ||
         tag == make_tag('i', 'r', 'e', 'f') ||
         tag == make_tag('i', 'p', 'r', 'p') ||
         tag == make_tag('i', 'p', 'c', 'o');
}

bool is_fullbox_container_tag(std::uint32_t tag) {
  return tag == make_tag('m', 'e', 't', 'a') ||
         tag == make_tag('i', 'i', 'n', 'f') ||
         tag == make_tag('i', 'r', 'e', 'f');
}

namespace {

void emit(std::vector<Diagnostic>& diags, DiagnosticCode code, Severity sev,
          std::string location, std::string message, std::uint64_t offset,
          std::uint64_t length) {
  Diagnostic diag;
  diag.code = code;
  diag.severity = sev;
  diag.code_text = heif_guard::code_token(code);
  diag.message = std::move(message);
  diag.location = std::move(location);
  diag.offset = offset;
  diag.length = length;
  diags.push_back(std::move(diag));
}

class Walker {
public:
  Walker(const std::uint8_t* data, std::size_t size, const Limits& limits,
         std::vector<Diagnostic>& diags, BoxTree& tree)
      : data_(data), size_(size), limits_(limits), diags_(diags), tree_(tree) {}

  void run() { walk_range(0, static_cast<std::uint64_t>(size_), -1, ""); }

private:
  const std::uint8_t* data_;
  std::size_t size_;
  const Limits& limits_;
  std::vector<Diagnostic>& diags_;
  BoxTree& tree_;
  bool limit_hit_ = false;

  // Walks the sequence of boxes whose bytes lie in [lo, hi). `parent` is the
  // index of the enclosing BoxNode (-1 for the top level).
  void walk_range(std::uint64_t lo, std::uint64_t hi, int parent,
                  const std::string& parent_path) {
    std::uint64_t cursor = lo;
    int sibling = 0;

    while (cursor < hi) {
      if (limit_hit_ || tree_.nodes.size() >= limits_.max_boxes) {
        if (!limit_hit_) {
          limit_hit_ = true;
          emit(diags_, DiagnosticCode::kBoxCountLimit, Severity::kError,
               parent_path.empty() ? "/" : parent_path,
               "box count exceeded safety limit " +
                   std::to_string(limits_.max_boxes),
               cursor, 0);
        }
        return;
      }

      // A box header always needs the 4-byte size plus the 4-byte type.
      if (hi - cursor < 8) {
        emit(diags_, DiagnosticCode::kTruncatedBoxHeader, Severity::kError,
             parent_path.empty() ? "/<trailing-bytes>"
                                  : parent_path + "/<truncated>",
             "only " + std::to_string(hi - cursor) +
                 " byte(s) remain for an 8-byte box header",
             cursor, hi - cursor);
        return;
      }

      const std::uint64_t box_start = cursor;
      const std::uint32_t size_field = read_u32_be(data_ + cursor);
      const std::uint32_t tag = read_u32_be(data_ + cursor + 4);
      const std::string tag_text = tag_to_string(tag);

      BoxNode node;
      node.tag = tag;
      node.tag_text = tag_text;
      node.start = box_start;
      node.size_field = size_field;
      node.parent = parent;
      node.path = (parent_path.empty() ? std::string("/") : parent_path) +
                  "/" + tag_text + "[" + std::to_string(sibling) + "]";
      ++sibling;

      bool trust_boundary = true;
      std::uint64_t declared_end = 0;

      if (size_field == 0) {
        // size 0: box extends to the end of the enclosing range (file for a
        // top-level box, parent payload for a child).
        node.size_zero = true;
        node.header_size = 8;
        node.payload_start = box_start + 8;
        declared_end = hi;
      } else if (size_field == 1) {
        // 64-bit largesize form: 8-byte header prefix + 8-byte largesize.
        node.large_form = true;
        node.header_size = 16;
        node.payload_start = box_start + 16;
        if (hi - box_start < 16) {
          node.header_complete = false;
          node.usable_end = hi;
          commit(node);
          emit(diags_, DiagnosticCode::kLargeSizeTruncated, Severity::kError,
               node.path,
               "size=1 but the 8-byte largesize field is truncated",
               box_start + 8, hi - (box_start + 8));
          return;
        }
        const std::uint64_t large_size = read_u64_be(data_ + box_start + 8);
        node.large_size = large_size;
        if (large_size < 16) {
          emit(diags_, DiagnosticCode::kBoxSizeTooSmall, Severity::kError,
               node.path,
               "largesize " + std::to_string(large_size) +
                   " is smaller than the 16-byte large-box header",
               box_start + 8, 8);
          trust_boundary = false;
        }
        std::uint64_t summed = 0;
        if (checked_add_u64(box_start, large_size, summed)) {
          emit(diags_, DiagnosticCode::kLargeSizeWrap, Severity::kError,
               node.path,
               "box start " + std::to_string(box_start) + " + largesize " +
                   std::to_string(large_size) +
                   " wraps the 64-bit address counter",
               box_start + 8, 8);
          trust_boundary = false;
          declared_end = hi;
        } else {
          declared_end = summed;
        }
      } else {
        node.header_size = 8;
        node.payload_start = box_start + 8;
        if (size_field < 8) {
          emit(diags_, DiagnosticCode::kBoxSizeTooSmall, Severity::kError,
               node.path,
               "box size " + std::to_string(size_field) +
                   " is smaller than the 8-byte box header",
               box_start, 4);
          trust_boundary = false;
        }
        std::uint64_t summed = 0;
        if (checked_add_u64(box_start, static_cast<std::uint64_t>(size_field),
                            summed)) {
          emit(diags_, DiagnosticCode::kBoxEndOverflow, Severity::kError,
               node.path,
               "box start + size overflows uint64", box_start, 4);
          trust_boundary = false;
          declared_end = hi;
        } else {
          declared_end = summed;
        }
      }

      node.declared_end = declared_end;

      if (trust_boundary && declared_end > hi) {
        const bool top_level = (parent == -1);
        emit(diags_,
             top_level ? DiagnosticCode::kBoxDeclaredEndBeyondFile
                       : DiagnosticCode::kChildBoxOutOfParent,
             Severity::kError, node.path,
             (top_level ? "box end " : "child box end ") +
                 std::to_string(declared_end) + (top_level ? " exceeds file size "
                                                           : " exceeds parent end ") +
                 std::to_string(hi),
             box_start, declared_end - box_start);
        node.usable_end = hi;
        commit(node);
        return; // the overrunning box consumes the rest of this range
      }

      node.usable_end = trust_boundary ? declared_end : hi;
      const int node_index = commit(node);

      // Recurse into known containers using the bytes actually available.
      if (trust_boundary && is_container_tag(tag)) {
        std::uint64_t child_lo = node.payload_start;
        const std::uint64_t child_hi = node.usable_end;
        if (is_fullbox_container_tag(tag)) {
          // Skip version(1)+flags(3).
          if (node.payload_size() < 4) {
            child_lo = child_hi; // not enough room for the FullBox header
          } else {
            child_lo = node.payload_start + 4;
            // iinf carries entry_count (u16 for version 0, u32 for version 1)
            // between the FullBox header and the first infe child.
            if (tag == make_tag('i', 'i', 'n', 'f')) {
              const std::uint8_t iinf_version = data_[node.payload_start];
              child_lo += (iinf_version == 1) ? 4u : 2u;
            }
          }
        }
        if (child_lo < child_hi &&
            child_lo <= static_cast<std::uint64_t>(size_)) {
          walk_range(child_lo, child_hi, node_index, node.path);
        }
      }

      if (!trust_boundary) {
        // The declared boundary is unusable; do not attempt sibling resync.
        return;
      }
      cursor = declared_end;
    }
  }

  int commit(BoxNode& node) {
    const int index = static_cast<int>(tree_.nodes.size());
    tree_.nodes.push_back(node);
    if (node.parent >= 0) {
      tree_.nodes[static_cast<std::size_t>(node.parent)].children.push_back(index);
    }
    return index;
  }
};

} // namespace

void build_box_tree(const std::uint8_t* data, std::size_t size,
                    const Limits& limits, std::vector<Diagnostic>& diags,
                    BoxTree& tree) {
  Walker walker(data, size, limits, diags, tree);
  walker.run();
}

} // namespace heif_guard::detail
