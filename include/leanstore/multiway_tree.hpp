#pragma once

#include "leanstore/buffer_pool.hpp"

#include <algorithm>
#include <cstdint>
#include <cstring>
#include <memory>
#include <new>
#include <optional>
#include <string>
#include <utility>
#include <vector>

namespace leanstore::tree {

inline constexpr std::uint64_t kTreeMagic = 0x4C53545245453155ULL;  // "LSTREE1U"
inline constexpr std::uint32_t kLeafFlag = 1U;

template <std::uint32_t Fanout = 8>
class MultiwayTree {
  static_assert(Fanout >= 2, "multiway tree fanout must be at least two");

public:
  static constexpr std::uint32_t kFanout = Fanout;
  static constexpr std::uint32_t kMaxKeys = Fanout - 1;

  struct PageImage {
    std::uint64_t magic = 0;
    PageId pid = kInvalidPageId;
    std::uint32_t key_count = 0;
    std::uint32_t flags = 0;
    std::uint64_t keys[kMaxKeys]{};
    std::uint64_t values[kMaxKeys]{};
    std::uint64_t child_bits[kFanout]{};
  };

  static_assert(sizeof(PageImage) <= kPageSize, "tree page image exceeds frame");

  struct TreeNode {
    std::uint64_t magic = kTreeMagic;
    PageId pid = kInvalidPageId;
    std::uint32_t key_count = 0;
    std::uint32_t flags = 0;
    std::uint64_t keys[kMaxKeys]{};
    std::uint64_t values[kMaxKeys]{};
    SwizzleSlot children[kFanout];

    bool isLeaf() const noexcept { return (flags & kLeafFlag) != 0; }

    void setLeaf(bool leaf) noexcept {
      if (leaf) {
        flags |= kLeafFlag;
      } else {
        flags &= ~kLeafFlag;
      }
    }
  };

  class TreeCodec final : public PageCodec {
  public:
    void decode(PageFrame& frame, const std::byte* image_bytes) override {
      PageImage image{};
      std::memcpy(&image, image_bytes, sizeof(PageImage));

      auto* node = new (static_cast<void*>(frame.data.data())) TreeNode();
      node->magic = image.magic;
      node->pid = image.pid;
      node->key_count = image.key_count;
      node->flags = image.flags;
      for (std::uint32_t index = 0; index < kMaxKeys; ++index) {
        node->keys[index] = image.keys[index];
        node->values[index] = image.values[index];
      }
      for (std::uint32_t index = 0; index < kFanout; ++index) {
        std::uint64_t child_bits = image.child_bits[index];
        if (child_bits == 0) {
          child_bits = TaggedPointer::fromPid(kInvalidPageId).bits();
        }
        node->children[index].store(child_bits);
      }
    }

    void encode(const PageFrame& frame, std::byte* image_bytes) const override {
      const TreeNode& node = nodeOf(frame);
      PageImage image{};
      image.magic = node.magic;
      image.pid = node.pid;
      image.key_count = node.key_count;
      image.flags = node.flags;
      for (std::uint32_t index = 0; index < kMaxKeys; ++index) {
        image.keys[index] = node.keys[index];
        image.values[index] = node.values[index];
      }
      for (std::uint32_t index = 0; index < kFanout; ++index) {
        const std::uint64_t raw = node.children[index].load();
        const TaggedPointer tagged(raw);
        if (tagged.isPid()) {
          image.child_bits[index] = raw;
        } else {
          const PageFrame* child = tagged.constFrame();
          image.child_bits[index] =
              TaggedPointer::fromPid(child->pid).bits();
        }
      }
      std::memcpy(image_bytes, &image, sizeof(PageImage));
    }
  };

  struct BuiltSubtree {
    PageId pid;
    std::uint64_t min_key;
  };

  MultiwayTree(SimulatedDisk& disk, BufferPool& pool,
               std::uint64_t key_count, std::uint64_t value_base = 1000)
      : disk_(disk),
        pool_(pool),
        codec_(std::make_unique<TreeCodec>()),
        value_base_(value_base) {
    pool_.setCodec(codec_.get());
    build(key_count);
  }

  SwizzleSlot& rootSlot() noexcept { return root_slot_; }
  PageId rootPid() const noexcept { return root_pid_; }
  TreeCodec& codec() noexcept { return *codec_; }

  static TreeNode& nodeOf(PageFrame& frame) noexcept {
    return *reinterpret_cast<TreeNode*>(frame.data.data());
  }

  static const TreeNode& nodeOf(const PageFrame& frame) noexcept {
    return *reinterpret_cast<const TreeNode*>(frame.data.data());
  }

  static bool isLeafFrame(const PageFrame& frame) noexcept {
    return nodeOf(frame).isLeaf();
  }

  std::optional<std::uint64_t> lookup(std::uint64_t key) {
    PageHandle current = pool_.resolveRoot(root_slot_);
    while (true) {
      TreeNode& node = nodeOf(current.frame());
      if (node.isLeaf()) {
        for (std::uint32_t index = 0; index < node.key_count; ++index) {
          if (node.keys[index] == key) {
            return node.values[index];
          }
        }
        return std::nullopt;
      }

      std::uint32_t child_index = 0;
      while (child_index < node.key_count && key >= node.keys[child_index]) {
        ++child_index;
      }
      SwizzleSlot& child_slot = node.children[child_index];
      PageFrame& parent_frame = current.frame();
      PageHandle child = pool_.resolve(child_slot, &parent_frame);
      current = std::move(child);
    }
  }

  bool update(std::uint64_t key, std::uint64_t value) {
    PageHandle current = pool_.resolveRoot(root_slot_);
    while (true) {
      TreeNode& node = nodeOf(current.frame());
      if (node.isLeaf()) {
        for (std::uint32_t index = 0; index < node.key_count; ++index) {
          if (node.keys[index] == key) {
            node.values[index] = value;
            current.markDirty();
            return true;
          }
        }
        return false;
      }

      std::uint32_t child_index = 0;
      while (child_index < node.key_count && key >= node.keys[child_index]) {
        ++child_index;
      }
      SwizzleSlot& child_slot = node.children[child_index];
      PageFrame& parent_frame = current.frame();
      PageHandle child = pool_.resolve(child_slot, &parent_frame);
      current = std::move(child);
    }
  }

  // Returns a stable frame pointer after the temporary traversal handle has
  // been released. Intended for deterministic cooling tests.
  PageFrame* leafFrameForTesting(std::uint64_t key) {
    PageHandle current = pool_.resolveRoot(root_slot_);
    while (true) {
      TreeNode& node = nodeOf(current.frame());
      if (node.isLeaf()) {
        return current.get();
      }
      std::uint32_t child_index = 0;
      while (child_index < node.key_count && key >= node.keys[child_index]) {
        ++child_index;
      }
      SwizzleSlot& child_slot = node.children[child_index];
      PageFrame& parent_frame = current.frame();
      PageHandle child = pool_.resolve(child_slot, &parent_frame);
      current = std::move(child);
    }
  }

  // Verifies every runtime edge reachable from resident frames. Logical PID
  // slots must not alias an active frame; swizzled slots must have exact
  // reverse parent references and must never target EVICTED frames.
  bool verifyEdges(std::string* error = nullptr) const {
    for (PageFrame* frame : pool_.activeFrames()) {
      const TreeNode& node = nodeOf(*frame);
      std::uint32_t observed_swizzled_children = 0;

      for (std::uint32_t index = 0; index < kFanout; ++index) {
        const TaggedPointer tagged(node.children[index].load());
        if (tagged.isPid()) {
          if (pool_.findFrameByPid(tagged.pid()) != nullptr) {
            if (error != nullptr) {
              *error = "PID slot references an active frame";
            }
            return false;
          }
          continue;
        }

        ++observed_swizzled_children;
        PageFrame* child = tagged.frame();
        if (child == nullptr || child->isEvicted()) {
          if (error != nullptr) {
            *error = "swizzled slot points to an EVICTED frame";
          }
          return false;
        }
        if (child->parent_slot != &node.children[index]) {
          if (error != nullptr) {
            *error = "child parent_slot does not point to its edge slot";
          }
          return false;
        }
        if (child->parent_frame != frame) {
          if (error != nullptr) {
            *error = "child parent_frame does not match owning node frame";
          }
          return false;
        }
      }

      if (frame->swizzled_children.load(std::memory_order_acquire) !=
          observed_swizzled_children) {
        if (error != nullptr) {
          *error = "frame swizzled-child counter disagrees with node slots";
        }
        return false;
      }
    }

    return pool_.checkReversePointers(error);
  }

private:
  PageId writeImage(PageImage& image) {
    image.pid = disk_.allocatePage();
    if (!disk_.write(image.pid, &image, sizeof(PageImage))) {
      throw BufferPoolError("failed to write tree page image");
    }
    return image.pid;
  }

  BuiltSubtree buildLeafRange(std::uint64_t begin, std::uint64_t end) {
    PageImage image{};
    image.magic = kTreeMagic;
    image.key_count = static_cast<std::uint32_t>(end - begin);
    image.flags = kLeafFlag;

    for (std::uint32_t index = 0; index < image.key_count; ++index) {
      const std::uint64_t key = begin + static_cast<std::uint64_t>(index);
      image.keys[index] = key;
      image.values[index] = value_base_ + key;
    }
    for (std::uint32_t index = 0; index < kFanout; ++index) {
      image.child_bits[index] =
          TaggedPointer::fromPid(kInvalidPageId).bits();
    }

    const PageId pid = writeImage(image);
    return {pid, begin};
  }

  BuiltSubtree buildInternalGroup(const std::vector<BuiltSubtree>& level,
                                  std::size_t begin, std::size_t end) {
    const std::uint32_t child_count =
        static_cast<std::uint32_t>(end - begin);
    PageImage image{};
    image.magic = kTreeMagic;
    image.key_count = child_count - 1;
    image.flags = 0;
    for (std::uint32_t index = 0; index < kFanout; ++index) {
      image.child_bits[index] =
          TaggedPointer::fromPid(kInvalidPageId).bits();
    }

    for (std::uint32_t index = 0; index < child_count; ++index) {
      image.child_bits[index] =
          TaggedPointer::fromPid(level[begin + index].pid).bits();
    }
    for (std::uint32_t index = 0; index < child_count - 1; ++index) {
      image.keys[index] = level[begin + index + 1].min_key;
    }

    const PageId pid = writeImage(image);
    return {pid, level[begin].min_key};
  }

  void build(std::uint64_t key_count) {
    if (key_count == 0) {
      throw BufferPoolError("MultiwayTree requires at least one key");
    }

    std::vector<BuiltSubtree> level;
    level.reserve(static_cast<std::size_t>(
        (key_count + kMaxKeys - 1) / kMaxKeys));

    for (std::uint64_t begin = 0; begin < key_count;
         begin += static_cast<std::uint64_t>(kMaxKeys)) {
      const std::uint64_t end =
          std::min(key_count, begin + static_cast<std::uint64_t>(kMaxKeys));
      level.push_back(buildLeafRange(begin, end));
    }

    while (level.size() > 1) {
      std::vector<BuiltSubtree> next_level;
      next_level.reserve((level.size() + kFanout - 1) / kFanout);
      for (std::size_t begin = 0; begin < level.size();
           begin += static_cast<std::size_t>(kFanout)) {
        const std::size_t end =
            std::min(level.size(), begin + static_cast<std::size_t>(kFanout));
        next_level.push_back(buildInternalGroup(level, begin, end));
      }
      level.swap(next_level);
    }

    root_pid_ = level.front().pid;
    root_slot_.storePid(root_pid_);
  }

  SimulatedDisk& disk_;
  BufferPool& pool_;
  std::unique_ptr<TreeCodec> codec_;
  SwizzleSlot root_slot_;
  PageId root_pid_ = kInvalidPageId;
  std::uint64_t value_base_;
};

}  // namespace leanstore::tree
