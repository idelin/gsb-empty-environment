#include "shadowkv/shadowkv.hpp"

#include <algorithm>
#include <cerrno>
#include <cstring>
#include <fcntl.h>
#include <functional>
#include <limits>
#include <sys/stat.h>
#include <unistd.h>

namespace shadowkv {

namespace {

using Byte = std::uint8_t;
using ByteVec = std::vector<Byte>;

constexpr std::uint32_t kPageMagic = 0x50564B53U;
constexpr std::uint32_t kPageTypeLeaf = 1U;
constexpr std::uint32_t kPageTypeInternal = 2U;
constexpr std::size_t kPageHeaderSize = 64U;

constexpr std::size_t kMagicOffset = 0U;
constexpr std::size_t kTypeOffset = 4U;
constexpr std::size_t kHeaderSizeOffset = 12U;
constexpr std::size_t kPgnoOffset = 16U;
constexpr std::size_t kTxnOffset = 24U;
constexpr std::size_t kCountOffset = 32U;
constexpr std::size_t kUsedOffset = 48U;

constexpr std::uint64_t kMetaMagic = 0x31304D564B444853ULL;
constexpr std::uint32_t kMetaVersion = 1U;
constexpr std::uint32_t kMetaHeaderSize = 64U;
constexpr std::size_t kMetaTxnOffset = 16U;
constexpr std::size_t kMetaMainRootOffset = 24U;
constexpr std::size_t kMetaFreeRootOffset = 32U;
constexpr std::size_t kMetaTotalPagesOffset = 40U;
constexpr std::size_t kMetaCrcOffset = 52U;
constexpr std::size_t kMetaCrcLength = 52U;

std::uint32_t loadU32(const Byte* data, std::size_t offset) {
  return static_cast<std::uint32_t>(data[offset]) |
         (static_cast<std::uint32_t>(data[offset + 1U]) << 8U) |
         (static_cast<std::uint32_t>(data[offset + 2U]) << 16U) |
         (static_cast<std::uint32_t>(data[offset + 3U]) << 24U);
}

std::uint64_t loadU64(const Byte* data, std::size_t offset) {
  std::uint64_t value = 0;
  for (std::size_t i = 0; i < 8U; ++i) {
    value |= static_cast<std::uint64_t>(data[offset + i]) << (8U * i);
  }
  return value;
}

void storeU32(Byte* data, std::size_t offset, std::uint32_t value) {
  data[offset] = static_cast<Byte>(value & 0xFFU);
  data[offset + 1U] = static_cast<Byte>((value >> 8U) & 0xFFU);
  data[offset + 2U] = static_cast<Byte>((value >> 16U) & 0xFFU);
  data[offset + 3U] = static_cast<Byte>((value >> 24U) & 0xFFU);
}

void storeU64(Byte* data, std::size_t offset, std::uint64_t value) {
  for (std::size_t i = 0; i < 8U; ++i) {
    data[offset + i] = static_cast<Byte>((value >> (8U * i)) & 0xFFULL);
  }
}

ByteVec encodeU64(std::uint64_t value) {
  ByteVec result(8U, 0);
  storeU64(result.data(), 0, value);
  return result;
}

void appendU32(ByteVec& output, std::uint32_t value) {
  const std::size_t start = output.size();
  output.resize(start + 4U);
  storeU32(output.data() + start, 0, value);
}

void appendU64(ByteVec& output, std::uint64_t value) {
  const std::size_t start = output.size();
  output.resize(start + 8U);
  storeU64(output.data() + start, 0, value);
}

ByteVec encodeFreePages(const std::vector<std::uint64_t>& pages) {
  ByteVec result;
  appendU32(result, static_cast<std::uint32_t>(pages.size()));
  for (std::uint64_t pgno : pages) {
    appendU64(result, pgno);
  }
  return result;
}

std::vector<std::uint64_t> decodeFreePages(const ByteVec& bytes) {
  if (bytes.size() < 4U) {
    throw ShadowKvError("FreeDB record is too short");
  }
  const std::uint32_t count = loadU32(bytes.data(), 0);
  const std::size_t expected_size = 4U + static_cast<std::size_t>(count) * 8U;
  if (bytes.size() != expected_size) {
    throw ShadowKvError("FreeDB record has invalid length");
  }
  std::vector<std::uint64_t> pages;
  pages.reserve(count);
  for (std::uint32_t i = 0; i < count; ++i) {
    pages.push_back(loadU64(bytes.data(), 4U + static_cast<std::size_t>(i) * 8U));
  }
  return pages;
}

void requirePageSize(std::size_t used) {
  if (used > kPageSize) {
    throw ShadowKvError("B+ tree page overflow");
  }
}

struct Node {
  std::uint32_t type = kPageTypeLeaf;
  std::uint64_t pgno = 0;
  std::vector<ByteVec> keys;
  std::vector<ByteVec> values;
  std::vector<std::uint64_t> children;
};

std::size_t encodedLeafSize(const Node& node) {
  std::size_t size = kPageHeaderSize + node.keys.size() * 4U;
  for (std::size_t i = 0; i < node.keys.size(); ++i) {
    size += 8U + node.keys[i].size() + node.values[i].size();
  }
  return size;
}

std::size_t encodedInternalSize(const Node& node) {
  std::size_t size = kPageHeaderSize;
  size += (node.keys.size() + 1U) * 8U;
  size += node.keys.size() * 4U;
  for (const ByteVec& key : node.keys) {
    size += 4U + key.size();
  }
  return size;
}

PageBytes encodeLeafNode(const Node& node, std::uint64_t pgno, std::uint64_t txnid) {
  if (node.type != kPageTypeLeaf || node.keys.size() != node.values.size()) {
    throw ShadowKvError("invalid leaf node");
  }
  const std::size_t used = encodedLeafSize(node);
  requirePageSize(used);

  PageBytes page{};
  storeU32(page.data(), kMagicOffset, kPageMagic);
  storeU32(page.data(), kTypeOffset, kPageTypeLeaf);
  storeU32(page.data(), kHeaderSizeOffset, static_cast<std::uint32_t>(kPageHeaderSize));
  storeU64(page.data(), kPgnoOffset, pgno);
  storeU64(page.data(), kTxnOffset, txnid);
  storeU32(page.data(), kCountOffset, static_cast<std::uint32_t>(node.keys.size()));
  storeU32(page.data(), kUsedOffset, static_cast<std::uint32_t>(used));

  std::size_t position = kPageHeaderSize + node.keys.size() * 4U;
  for (std::size_t i = 0; i < node.keys.size(); ++i) {
    const std::size_t table_offset = kPageHeaderSize + i * 4U;
    storeU32(page.data(), table_offset, static_cast<std::uint32_t>(position));
    storeU32(page.data(), position, static_cast<std::uint32_t>(node.keys[i].size()));
    position += 4U;
    storeU32(page.data(), position, static_cast<std::uint32_t>(node.values[i].size()));
    position += 4U;
    std::copy(node.keys[i].begin(), node.keys[i].end(), page.begin() + static_cast<std::ptrdiff_t>(position));
    position += node.keys[i].size();
    std::copy(node.values[i].begin(), node.values[i].end(), page.begin() + static_cast<std::ptrdiff_t>(position));
    position += node.values[i].size();
  }
  return page;
}

PageBytes encodeInternalNode(const Node& node, std::uint64_t pgno, std::uint64_t txnid) {
  if (node.type != kPageTypeInternal || node.children.size() != node.keys.size() + 1U) {
    throw ShadowKvError("invalid internal node");
  }
  const std::size_t used = encodedInternalSize(node);
  requirePageSize(used);

  PageBytes page{};
  storeU32(page.data(), kMagicOffset, kPageMagic);
  storeU32(page.data(), kTypeOffset, kPageTypeInternal);
  storeU32(page.data(), kHeaderSizeOffset, static_cast<std::uint32_t>(kPageHeaderSize));
  storeU64(page.data(), kPgnoOffset, pgno);
  storeU64(page.data(), kTxnOffset, txnid);
  storeU32(page.data(), kCountOffset, static_cast<std::uint32_t>(node.keys.size()));
  storeU32(page.data(), kUsedOffset, static_cast<std::uint32_t>(used));

  std::size_t position = kPageHeaderSize;
  for (std::uint64_t child : node.children) {
    storeU64(page.data(), position, child);
    position += 8U;
  }
  const std::size_t table_position = position;
  position += node.keys.size() * 4U;
  for (std::size_t i = 0; i < node.keys.size(); ++i) {
    storeU32(page.data(), table_position + i * 4U, static_cast<std::uint32_t>(position));
    storeU32(page.data(), position, static_cast<std::uint32_t>(node.keys[i].size()));
    position += 4U;
    std::copy(node.keys[i].begin(), node.keys[i].end(), page.begin() + static_cast<std::ptrdiff_t>(position));
    position += node.keys[i].size();
  }
  return page;
}

Node decodeNode(const PageBytes& page) {
  if (loadU32(page.data(), kMagicOffset) != kPageMagic) {
    throw ShadowKvError("corrupt B+ tree page magic");
  }
  if (loadU32(page.data(), kHeaderSizeOffset) != kPageHeaderSize) {
    throw ShadowKvError("unsupported B+ tree page header");
  }
  const std::uint32_t type = loadU32(page.data(), kTypeOffset);
  const std::uint32_t count = loadU32(page.data(), kCountOffset);
  const std::uint32_t used = loadU32(page.data(), kUsedOffset);
  if (used > kPageSize) {
    throw ShadowKvError("corrupt B+ tree page used size");
  }

  Node node;
  node.type = type;
  node.pgno = loadU64(page.data(), kPgnoOffset);

  if (type == kPageTypeLeaf) {
    node.keys.resize(count);
    node.values.resize(count);
    const std::size_t table_end = kPageHeaderSize + static_cast<std::size_t>(count) * 4U;
    if (table_end > kPageSize) {
      throw ShadowKvError("corrupt leaf offset table");
    }
    for (std::uint32_t i = 0; i < count; ++i) {
      const std::size_t table_offset = kPageHeaderSize + static_cast<std::size_t>(i) * 4U;
      const std::size_t entry_offset = loadU32(page.data(), table_offset);
      if (entry_offset < table_end || entry_offset + 8U > kPageSize) {
        throw ShadowKvError("corrupt leaf entry offset");
      }
      const std::uint32_t key_length = loadU32(page.data(), entry_offset);
      const std::uint32_t value_length = loadU32(page.data(), entry_offset + 4U);
      const std::size_t key_start = entry_offset + 8U;
      const std::size_t value_start = key_start + key_length;
      const std::size_t entry_end = value_start + value_length;
      if (entry_end > kPageSize) {
        throw ShadowKvError("corrupt leaf entry length");
      }
      node.keys[i].assign(page.begin() + static_cast<std::ptrdiff_t>(key_start),
                          page.begin() + static_cast<std::ptrdiff_t>(value_start));
      node.values[i].assign(page.begin() + static_cast<std::ptrdiff_t>(value_start),
                            page.begin() + static_cast<std::ptrdiff_t>(entry_end));
    }
    for (std::size_t i = 1; i < node.keys.size(); ++i) {
      if (node.keys[i - 1] >= node.keys[i]) {
        throw ShadowKvError("corrupt unsorted leaf keys");
      }
    }
    return node;
  }

  if (type == kPageTypeInternal) {
    const std::size_t child_bytes = (static_cast<std::size_t>(count) + 1U) * 8U;
    const std::size_t table_position = kPageHeaderSize + child_bytes;
    const std::size_t table_end = table_position + static_cast<std::size_t>(count) * 4U;
    if (table_end > kPageSize) {
      throw ShadowKvError("corrupt internal offset table");
    }
    node.children.resize(count + 1U);
    for (std::uint32_t i = 0; i <= count; ++i) {
      node.children[i] = loadU64(page.data(), kPageHeaderSize + static_cast<std::size_t>(i) * 8U);
    }
    node.keys.resize(count);
    for (std::uint32_t i = 0; i < count; ++i) {
      const std::size_t table_offset = table_position + static_cast<std::size_t>(i) * 4U;
      const std::size_t key_offset = loadU32(page.data(), table_offset);
      if (key_offset < table_end || key_offset + 4U > kPageSize) {
        throw ShadowKvError("corrupt internal key offset");
      }
      const std::uint32_t key_length = loadU32(page.data(), key_offset);
      const std::size_t key_start = key_offset + 4U;
      const std::size_t key_end = key_start + key_length;
      if (key_end > kPageSize) {
        throw ShadowKvError("corrupt internal key length");
      }
      node.keys[i].assign(page.begin() + static_cast<std::ptrdiff_t>(key_start),
                           page.begin() + static_cast<std::ptrdiff_t>(key_end));
    }
    for (std::size_t i = 1; i < node.keys.size(); ++i) {
      if (node.keys[i - 1] >= node.keys[i]) {
        throw ShadowKvError("corrupt unsorted internal keys");
      }
    }
    return node;
  }

  throw ShadowKvError("unknown B+ tree page type");
}

std::size_t chooseChild(const Node& node, const ByteVec& key) {
  std::size_t index = 0;
  while (index < node.keys.size() && node.keys[index] <= key) {
    ++index;
  }
  return index;
}

bool leafGet(const Node& node, const ByteVec& key, ByteVec* value) {
  const auto iterator = std::lower_bound(node.keys.begin(), node.keys.end(), key);
  if (iterator == node.keys.end() || *iterator != key) {
    return false;
  }
  const std::size_t index = static_cast<std::size_t>(iterator - node.keys.begin());
  if (value != nullptr) {
    *value = node.values[index];
  }
  return true;
}

void appendUniquePages(std::vector<std::uint64_t>& destination,
                       const std::vector<std::uint64_t>& source) {
  for (std::uint64_t pgno : source) {
    if (std::find(destination.begin(), destination.end(), pgno) == destination.end()) {
      destination.push_back(pgno);
    }
  }
}

}  // namespace

std::uint32_t crc32c(const void* buffer, std::size_t length) noexcept {
  static std::uint32_t table[256];
  static const bool table_ready = []() {
    for (std::uint32_t i = 0; i < 256U; ++i) {
      std::uint32_t value = i;
      for (int bit = 0; bit < 8; ++bit) {
        value = (value >> 1U) ^ ((value & 1U) != 0U ? 0x82F63B78U : 0U);
      }
      table[i] = value;
    }
    return true;
  }();
  (void)table_ready;

  const auto* data = static_cast<const Byte*>(buffer);
  std::uint32_t crc = 0xFFFFFFFFU;
  for (std::size_t i = 0; i < length; ++i) {
    crc = table[(crc ^ static_cast<std::uint32_t>(data[i])) & 0xFFU] ^ (crc >> 8U);
  }
  return crc ^ 0xFFFFFFFFU;
}

struct BTreeEngine {
  struct PutOutcome {
    std::uint64_t root = 0;
    std::uint64_t right = 0;
    ByteVec separator;
    std::vector<std::uint64_t> replaced;
  };

  static bool getDevice(const BlockDevice& device, std::uint64_t root,
                        const ByteVec& key, ByteVec* value) {
    std::uint64_t pgno = root;
    for (std::size_t depth = 0; depth < 1024U; ++depth) {
      const Node node = decodeNode(device.readPage(pgno));
      if (node.type == kPageTypeLeaf) {
        return leafGet(node, key, value);
      }
      const std::size_t child = chooseChild(node, key);
      if (child >= node.children.size()) {
        throw ShadowKvError("corrupt B+ tree child index");
      }
      pgno = node.children[child];
    }
    throw ShadowKvError("B+ tree path too deep");
  }

  static bool getTxn(const WriteTxn& txn, std::uint64_t root,
                     const ByteVec& key, ByteVec* value) {
    std::uint64_t pgno = root;
    for (std::size_t depth = 0; depth < 1024U; ++depth) {
      const Node node = decodeNode(txn.loadPage(pgno));
      if (node.type == kPageTypeLeaf) {
        return leafGet(node, key, value);
      }
      const std::size_t child = chooseChild(node, key);
      if (child >= node.children.size()) {
        throw ShadowKvError("corrupt B+ tree child index");
      }
      pgno = node.children[child];
    }
    throw ShadowKvError("B+ tree path too deep");
  }

  static std::vector<std::uint64_t> pathToKey(const WriteTxn& txn, std::uint64_t root,
                                              const ByteVec& key) {
    std::vector<std::uint64_t> path;
    std::uint64_t pgno = root;
    for (std::size_t depth = 0; depth < 1024U; ++depth) {
      path.push_back(pgno);
      const Node node = decodeNode(txn.loadPage(pgno));
      if (node.type == kPageTypeLeaf) {
        return path;
      }
      const std::size_t child = chooseChild(node, key);
      if (child >= node.children.size()) {
        throw ShadowKvError("corrupt B+ tree child index");
      }
      pgno = node.children[child];
    }
    throw ShadowKvError("B+ tree path too deep");
  }

  static PageBytes emptyLeafPage(std::uint64_t pgno, std::uint64_t txnid) {
    Node node;
    node.type = kPageTypeLeaf;
    node.pgno = pgno;
    return encodeLeafNode(node, pgno, txnid);
  }

  static PutOutcome put(WriteTxn& txn, std::uint64_t root, const ByteVec& key,
                        const ByteVec& value, std::uint64_t txnid) {
    PutOutcome outcome = putNode(txn, root, key, value, txnid);
    if (outcome.right == 0) {
      return outcome;
    }

    Node new_root;
    new_root.type = kPageTypeInternal;
    new_root.keys.push_back(outcome.separator);
    new_root.children.push_back(outcome.root);
    new_root.children.push_back(outcome.right);
    const std::uint64_t root_pgno = txn.allocatePage();
    txn.storePage(root_pgno, encodeInternalNode(new_root, root_pgno, txnid));

    PutOutcome top;
    top.root = root_pgno;
    top.replaced = std::move(outcome.replaced);
    return top;
  }

  static void forEachRecord(const BlockDevice& device, std::uint64_t root,
                             const std::function<void(const ByteVec&, const ByteVec&)>& callback) {
    walkDevice(device, root, callback, 0);
  }

  static bool validateTree(const BlockDevice& device, std::uint64_t root) {
    std::unordered_set<std::uint64_t> seen;
    return visitDevice(device, root, seen, 0);
  }

 private:
  static void walkDevice(const BlockDevice& device, std::uint64_t pgno,
                         const std::function<void(const ByteVec&, const ByteVec&)>& callback,
                         std::size_t depth) {
    if (depth > 1024U) {
      throw ShadowKvError("B+ tree path too deep");
    }
    const Node node = decodeNode(device.readPage(pgno));
    if (node.type == kPageTypeLeaf) {
      for (std::size_t i = 0; i < node.keys.size(); ++i) {
        callback(node.keys[i], node.values[i]);
      }
      return;
    }
    for (std::uint64_t child : node.children) {
      walkDevice(device, child, callback, depth + 1U);
    }
  }

  static bool visitDevice(const BlockDevice& device, std::uint64_t pgno,
                          std::unordered_set<std::uint64_t>& seen, std::size_t depth) {
    if (depth > 1024U || !seen.insert(pgno).second) {
      return false;
    }
    const Node node = decodeNode(device.readPage(pgno));
    if (node.type == kPageTypeLeaf) {
      return true;
    }
    for (std::uint64_t child : node.children) {
      if (child < 2U || !visitDevice(device, child, seen, depth + 1U)) {
        return false;
      }
    }
    return true;
  }

  static PutOutcome putNode(WriteTxn& txn, std::uint64_t pgno, const ByteVec& key,
                            const ByteVec& value, std::uint64_t txnid) {
    const Node original = decodeNode(txn.loadPage(pgno));
    if (original.type == kPageTypeLeaf) {
      return putLeaf(txn, pgno, original, key, value, txnid);
    }
    return putInternal(txn, pgno, original, key, value, txnid);
  }

  static PutOutcome putLeaf(WriteTxn& txn, std::uint64_t pgno, const Node& original,
                             const ByteVec& key, const ByteVec& value, std::uint64_t txnid) {
    Node node = original;
    const auto existing = std::lower_bound(node.keys.begin(), node.keys.end(), key);
    if (existing != node.keys.end() && *existing == key) {
      const std::size_t index = static_cast<std::size_t>(existing - node.keys.begin());
      node.values[index] = value;
    } else {
      const std::size_t index = static_cast<std::size_t>(existing - node.keys.begin());
      node.keys.insert(node.keys.begin() + static_cast<std::ptrdiff_t>(index), key);
      node.values.insert(node.values.begin() + static_cast<std::ptrdiff_t>(index), value);
    }

    if (encodedLeafSize(node) <= kPageSize) {
      const std::uint64_t new_pgno = txn.allocatePage();
      txn.storePage(new_pgno, encodeLeafNode(node, new_pgno, txnid));
      PutOutcome outcome;
      outcome.root = new_pgno;
      outcome.replaced.push_back(pgno);
      return outcome;
    }

    const std::size_t entry_count = node.keys.size();
    std::size_t chosen_split = 0;
    std::size_t best_distance = std::numeric_limits<std::size_t>::max();
    const std::size_t center = entry_count / 2U;
    for (std::size_t split = 1; split < entry_count; ++split) {
      Node left;
      left.type = kPageTypeLeaf;
      Node right;
      right.type = kPageTypeLeaf;
      for (std::size_t i = 0; i < split; ++i) {
        left.keys.push_back(node.keys[i]);
        left.values.push_back(node.values[i]);
      }
      for (std::size_t i = split; i < entry_count; ++i) {
        right.keys.push_back(node.keys[i]);
        right.values.push_back(node.values[i]);
      }
      if (encodedLeafSize(left) <= kPageSize && encodedLeafSize(right) <= kPageSize) {
        const std::size_t distance = split >= center ? split - center : center - split;
        if (distance < best_distance) {
          best_distance = distance;
          chosen_split = split;
        }
      }
    }
    if (chosen_split == 0) {
      throw ShadowKvError("key/value is too large for a 4096-byte page");
    }

    Node left;
    left.type = kPageTypeLeaf;
    Node right;
    right.type = kPageTypeLeaf;
    for (std::size_t i = 0; i < chosen_split; ++i) {
      left.keys.push_back(node.keys[i]);
      left.values.push_back(node.values[i]);
    }
    for (std::size_t i = chosen_split; i < entry_count; ++i) {
      right.keys.push_back(node.keys[i]);
      right.values.push_back(node.values[i]);
    }

    const std::uint64_t left_pgno = txn.allocatePage();
    const std::uint64_t right_pgno = txn.allocatePage();
    txn.storePage(left_pgno, encodeLeafNode(left, left_pgno, txnid));
    txn.storePage(right_pgno, encodeLeafNode(right, right_pgno, txnid));

    PutOutcome outcome;
    outcome.root = left_pgno;
    outcome.right = right_pgno;
    outcome.separator = right.keys.front();
    outcome.replaced.push_back(pgno);
    return outcome;
  }

  static PutOutcome putInternal(WriteTxn& txn, std::uint64_t pgno, const Node& original,
                                const ByteVec& key, const ByteVec& value, std::uint64_t txnid) {
    const std::size_t child_index = chooseChild(original, key);
    PutOutcome child = putNode(txn, original.children[child_index], key, value, txnid);

    Node node = original;
    if (child.right == 0) {
      node.children[child_index] = child.root;
      if (encodedInternalSize(node) > kPageSize) {
        throw ShadowKvError("internal B+ tree page overflow");
      }
      const std::uint64_t new_pgno = txn.allocatePage();
      txn.storePage(new_pgno, encodeInternalNode(node, new_pgno, txnid));
      child.replaced.push_back(pgno);
      child.root = new_pgno;
      return child;
    }

    node.keys.insert(node.keys.begin() + static_cast<std::ptrdiff_t>(child_index),
                     child.separator);
    node.children[child_index] = child.root;
    node.children.insert(node.children.begin() + static_cast<std::ptrdiff_t>(child_index + 1U),
                         child.right);

    if (encodedInternalSize(node) <= kPageSize) {
      const std::uint64_t new_pgno = txn.allocatePage();
      txn.storePage(new_pgno, encodeInternalNode(node, new_pgno, txnid));
      child.replaced.push_back(pgno);
      child.root = new_pgno;
      child.right = 0;
      child.separator.clear();
      return child;
    }

    const std::size_t key_count = node.keys.size();
    std::size_t promote = key_count / 2U;
    if (!internalSplitFits(node, promote)) {
      bool found = false;
      for (std::size_t candidate = 0; candidate < key_count; ++candidate) {
        if (internalSplitFits(node, candidate)) {
          promote = candidate;
          found = true;
          break;
        }
      }
      if (!found) {
        throw ShadowKvError("internal B+ tree cannot split");
      }
    }

    Node left;
    left.type = kPageTypeInternal;
    Node right;
    right.type = kPageTypeInternal;
    for (std::size_t i = 0; i < promote; ++i) {
      left.keys.push_back(node.keys[i]);
    }
    for (std::size_t i = 0; i <= promote; ++i) {
      left.children.push_back(node.children[i]);
    }
    for (std::size_t i = promote + 1U; i < key_count; ++i) {
      right.keys.push_back(node.keys[i]);
    }
    for (std::size_t i = promote + 1U; i < node.children.size(); ++i) {
      right.children.push_back(node.children[i]);
    }

    const ByteVec promoted_key = node.keys[promote];
    const std::uint64_t left_pgno = txn.allocatePage();
    const std::uint64_t right_pgno = txn.allocatePage();
    txn.storePage(left_pgno, encodeInternalNode(left, left_pgno, txnid));
    txn.storePage(right_pgno, encodeInternalNode(right, right_pgno, txnid));

    child.replaced.push_back(pgno);
    child.root = left_pgno;
    child.right = right_pgno;
    child.separator = promoted_key;
    return child;
  }

  static bool internalSplitFits(const Node& node, std::size_t promote) {
    Node left;
    left.type = kPageTypeInternal;
    Node right;
    right.type = kPageTypeInternal;
    for (std::size_t i = 0; i < promote; ++i) {
      left.keys.push_back(node.keys[i]);
    }
    for (std::size_t i = 0; i <= promote; ++i) {
      left.children.push_back(node.children[i]);
    }
    for (std::size_t i = promote + 1U; i < node.keys.size(); ++i) {
      right.keys.push_back(node.keys[i]);
    }
    for (std::size_t i = promote + 1U; i < node.children.size(); ++i) {
      right.children.push_back(node.children[i]);
    }
    return encodedInternalSize(left) <= kPageSize && encodedInternalSize(right) <= kPageSize;
  }
};

BlockDevice::~BlockDevice() = default;

void BlockDevice::sync() {}

MemoryBlockDevice::MemoryBlockDevice(std::uint64_t initial_pages) {
  if (initial_pages != 0) {
    pages_.resize(static_cast<std::size_t>(initial_pages));
  }
}

PageBytes MemoryBlockDevice::readPage(std::uint64_t pgno) const {
  std::lock_guard<std::mutex> lock(io_mutex_);
  const std::size_t index = static_cast<std::size_t>(pgno);
  if (index >= pages_.size()) {
    return PageBytes{};
  }
  return pages_[index];
}

void MemoryBlockDevice::writePage(std::uint64_t pgno, const PageBytes& page) {
  std::lock_guard<std::mutex> lock(io_mutex_);
  const std::size_t index = static_cast<std::size_t>(pgno);
  if (index >= pages_.size()) {
    pages_.resize(index + 1U);
  }
  pages_[index] = page;
}

std::uint64_t MemoryBlockDevice::pageCount() const {
  std::lock_guard<std::mutex> lock(io_mutex_);
  return static_cast<std::uint64_t>(pages_.size());
}

std::shared_ptr<MemoryBlockDevice> MemoryBlockDevice::clone() const {
  auto copy = std::make_shared<MemoryBlockDevice>();
  {
    std::lock_guard<std::mutex> lock(io_mutex_);
    copy->pages_ = pages_;
  }
  return copy;
}

FileBlockDevice::FileBlockDevice(const std::string& path) {
  fd_ = ::open(path.c_str(), O_RDWR | O_CREAT | O_CLOEXEC, 0644);
  if (fd_ < 0) {
    throw ShadowKvError("cannot open block device " + path + ": " + std::strerror(errno));
  }
}

FileBlockDevice::~FileBlockDevice() {
  if (fd_ >= 0) {
    ::close(fd_);
    fd_ = -1;
  }
}

PageBytes FileBlockDevice::readPage(std::uint64_t pgno) const {
  PageBytes page{};
  const std::uint64_t offset = pgno * static_cast<std::uint64_t>(kPageSize);
  std::size_t done = 0;
  while (done < kPageSize) {
    const ssize_t result = ::pread(fd_, page.data() + done, kPageSize - done,
                                   static_cast<off_t>(offset + static_cast<std::uint64_t>(done)));
    if (result < 0) {
      if (errno == EINTR) {
        continue;
      }
      throw ShadowKvError(std::string("pread failed: ") + std::strerror(errno));
    }
    if (result == 0) {
      break;
    }
    done += static_cast<std::size_t>(result);
  }
  return page;
}

void FileBlockDevice::writePage(std::uint64_t pgno, const PageBytes& page) {
  const std::uint64_t offset = pgno * static_cast<std::uint64_t>(kPageSize);
  std::size_t done = 0;
  while (done < kPageSize) {
    const ssize_t result = ::pwrite(fd_, page.data() + done, kPageSize - done,
                                    static_cast<off_t>(offset + static_cast<std::uint64_t>(done)));
    if (result < 0) {
      if (errno == EINTR) {
        continue;
      }
      throw ShadowKvError(std::string("pwrite failed: ") + std::strerror(errno));
    }
    if (result == 0) {
      throw ShadowKvError("short pwrite");
    }
    done += static_cast<std::size_t>(result);
  }
}

void FileBlockDevice::sync() {
  if (::fsync(fd_) != 0) {
    throw ShadowKvError(std::string("fsync failed: ") + std::strerror(errno));
  }
}

std::uint64_t FileBlockDevice::pageCount() const {
  struct stat status{};
  if (::fstat(fd_, &status) != 0) {
    throw ShadowKvError(std::string("fstat failed: ") + std::strerror(errno));
  }
  return static_cast<std::uint64_t>(status.st_size) / static_cast<std::uint64_t>(kPageSize);
}

ReaderTable::ReaderTable(std::size_t capacity) {
  if (capacity == 0) {
    throw ShadowKvError("reader table capacity must be positive");
  }
  slots_.reserve(capacity);
  for (std::size_t i = 0; i < capacity; ++i) {
    slots_.push_back(std::make_unique<Slot>());
  }
}

ReaderTable::~ReaderTable() = default;

std::size_t ReaderTable::registerReader(std::uint64_t txnid) {
  if (txnid == std::numeric_limits<std::uint64_t>::max()) {
    throw ShadowKvError("transaction id overflow");
  }
  const std::uint64_t encoded_txnid = txnid + 1U;
  for (std::size_t i = 0; i < slots_.size(); ++i) {
    std::uint64_t expected = 0;
    if (slots_[i]->encoded_txnid.compare_exchange_strong(expected, encoded_txnid,
                                                  std::memory_order_acq_rel,
                                                  std::memory_order_acquire)) {
      registrations_.fetch_add(1, std::memory_order_relaxed);
      return i;
    }
  }
  throw ShadowKvError("reader lock table is full");
}

void ReaderTable::unregister(std::size_t slot) noexcept {
  if (slot < slots_.size()) {
    slots_[slot]->encoded_txnid.store(0, std::memory_order_release);
  }
}

std::uint64_t ReaderTable::oldest() const noexcept {
  std::uint64_t result = kNoReader;
  for (const auto& slot : slots_) {
    const std::uint64_t encoded = slot->encoded_txnid.load(std::memory_order_acquire);
    if (encoded != 0) {
      const std::uint64_t txnid = encoded - 1U;
      if (txnid < result) {
        result = txnid;
      }
    }
  }
  return result;
}

std::size_t ReaderTable::activeCount() const noexcept {
  std::size_t count = 0;
  for (const auto& slot : slots_) {
    if (slot->encoded_txnid.load(std::memory_order_acquire) != 0) {
      ++count;
    }
  }
  return count;
}

std::uint64_t ReaderTable::registrations() const noexcept {
  return registrations_.load(std::memory_order_relaxed);
}

ReadTxn::ReadTxn(Database& database) : db_(&database) {
  MetaRecord snapshot;
  {
    std::lock_guard<std::mutex> lock(db_->meta_mutex_);
    snapshot = db_->current_meta_;
  }
  txnid_ = snapshot.txnid;
  root_ = snapshot.main_root;
  slot_ = db_->readers_.registerReader(txnid_);
  active_ = true;
}

ReadTxn::ReadTxn(ReadTxn&& other) noexcept
    : db_(other.db_), txnid_(other.txnid_), root_(other.root_), slot_(other.slot_),
      active_(other.active_) {
  other.active_ = false;
  other.slot_ = static_cast<std::size_t>(-1);
  other.db_ = nullptr;
}

ReadTxn& ReadTxn::operator=(ReadTxn&& other) noexcept {
  if (this != &other) {
    close();
    db_ = other.db_;
    txnid_ = other.txnid_;
    root_ = other.root_;
    slot_ = other.slot_;
    active_ = other.active_;
    other.active_ = false;
    other.slot_ = static_cast<std::size_t>(-1);
    other.db_ = nullptr;
  }
  return *this;
}

ReadTxn::~ReadTxn() {
  close();
}

void ReadTxn::close() noexcept {
  if (!active_ || db_ == nullptr) {
    active_ = false;
    return;
  }
  db_->readers_.unregister(slot_);
  active_ = false;
  slot_ = static_cast<std::size_t>(-1);
}

bool ReadTxn::get(std::string_view key, std::string* value) const {
  if (!active_ || db_ == nullptr) {
    throw ShadowKvError("read transaction is closed");
  }
  ByteVec key_bytes;
  key_bytes.reserve(key.size());
  for (char character : key) {
    key_bytes.push_back(static_cast<Byte>(character));
  }
  ByteVec result;
  const bool found = BTreeEngine::getDevice(*db_->device_, root_, key_bytes, &result);
  if (found && value != nullptr) {
    value->assign(reinterpret_cast<const char*>(result.data()), result.size());
  }
  return found;
}

WriteTxn::WriteTxn(Database& database)
    : db_(&database), writer_lock_(database.writer_mutex_) {
  MetaRecord snapshot;
  {
    std::lock_guard<std::mutex> lock(db_->meta_mutex_);
    snapshot = db_->current_meta_;
  }
  base_meta_ = snapshot;
  txnid_ = snapshot.txnid + 1U;
  main_root_ = snapshot.main_root;
  free_root_ = snapshot.free_root;
  total_pages_ = snapshot.total_pages;
}

WriteTxn::~WriteTxn() = default;

PageBytes WriteTxn::loadPage(std::uint64_t pgno) const {
  const auto iterator = dirty_.find(pgno);
  if (iterator != dirty_.end()) {
    return iterator->second;
  }
  return db_->device_->readPage(pgno);
}

void WriteTxn::storePage(std::uint64_t pgno, PageBytes page) {
  dirty_[pgno] = std::move(page);
}

std::uint64_t WriteTxn::allocateFreshPage() {
  const std::uint64_t pgno = total_pages_;
  if (pgno < 2U) {
    throw ShadowKvError("invalid page allocator state");
  }
  ++total_pages_;
  db_->fresh_pages_.fetch_add(1U, std::memory_order_relaxed);
  return pgno;
}

void WriteTxn::collectCandidates(std::uint64_t oldest_reader) {
  BTreeEngine::forEachRecord(*db_->device_, base_meta_.free_root,
                             [&](const ByteVec& key, const ByteVec& value) {
                               if (key.size() != 8U) {
                                 throw ShadowKvError("FreeDB key must be a transaction id");
                               }
                               const std::uint64_t source_txn = loadU64(key.data(), 0);
                               if (source_txn >= oldest_reader) {
                                 return;
                               }
                               const std::vector<std::uint64_t> pages = decodeFreePages(value);
                               for (std::uint64_t pgno : pages) {
                                 if (pgno < 2U || pgno >= base_meta_.total_pages) {
                                   continue;
                                 }
                                 if (claimed_candidates_.insert(pgno).second) {
                                   candidates_.push_back(Candidate{pgno, source_txn});
                                 }
                               }
                             });
}

std::uint64_t WriteTxn::allocatePage() {
  if (!reuse_allowed_) {
    return allocateFreshPage();
  }

  std::uint64_t oldest_reader = db_->readers_.oldest();
  if (oldest_reader == kNoReader) {
    oldest_reader = txnid_;
  }
  collectCandidates(oldest_reader);

  while (candidate_index_ < candidates_.size()) {
    const Candidate& candidate = candidates_[candidate_index_];
    if (candidate.source_txn >= oldest_reader) {
      break;
    }
    ++candidate_index_;
    consumed_by_source_[candidate.source_txn].push_back(candidate.pgno);
    db_->reused_pages_.fetch_add(1U, std::memory_order_relaxed);
    return candidate.pgno;
  }
  return allocateFreshPage();
}

void WriteTxn::put(std::string_view key, std::string_view value) {
  if (finished_) {
    throw ShadowKvError("write transaction has already finished");
  }
  if (key.size() + value.size() + kPageHeaderSize + 8U + 4U > kPageSize) {
    throw ShadowKvError("key/value payload is too large for one page");
  }

  ByteVec key_bytes;
  key_bytes.reserve(key.size());
  for (char character : key) {
    key_bytes.push_back(static_cast<Byte>(character));
  }
  ByteVec value_bytes;
  value_bytes.reserve(value.size());
  for (char character : value) {
    value_bytes.push_back(static_cast<Byte>(character));
  }

  const BTreeEngine::PutOutcome outcome =
      BTreeEngine::put(*this, main_root_, key_bytes, value_bytes, txnid_);
  main_root_ = outcome.root;
  appendUniquePages(main_freed_, outcome.replaced);
}

bool WriteTxn::get(std::string_view key, std::string* value) const {
  if (db_ == nullptr) {
    throw ShadowKvError("write transaction is invalid");
  }
  ByteVec key_bytes;
  key_bytes.reserve(key.size());
  for (char character : key) {
    key_bytes.push_back(static_cast<Byte>(character));
  }
  ByteVec result;
  const bool found = BTreeEngine::getTxn(*this, main_root_, key_bytes, &result);
  if (found && value != nullptr) {
    value->assign(reinterpret_cast<const char*>(result.data()), result.size());
  }
  return found;
}

void WriteTxn::finalizeConsumedRecords() {
  const std::vector<std::uint64_t> sources = [&] {
    std::vector<std::uint64_t> result;
    result.reserve(consumed_by_source_.size());
    for (const auto& entry : consumed_by_source_) {
      result.push_back(entry.first);
    }
    return result;
  }();

  for (std::uint64_t source : sources) {
    const auto consumed_iterator = consumed_by_source_.find(source);
    if (consumed_iterator == consumed_by_source_.end()) {
      continue;
    }
    const std::vector<std::uint64_t> consumed_pages = consumed_iterator->second;
    const ByteVec source_key = encodeU64(source);
    ByteVec current_value;
    if (!BTreeEngine::getTxn(*this, free_root_, source_key, &current_value)) {
      continue;
    }
    const std::vector<std::uint64_t> current_pages = decodeFreePages(current_value);
    const std::unordered_set<std::uint64_t> consumed_set(consumed_pages.begin(),
                                                         consumed_pages.end());
    std::vector<std::uint64_t> remaining;
    bool changed = false;
    for (std::uint64_t pgno : current_pages) {
      if (consumed_set.find(pgno) != consumed_set.end()) {
        changed = true;
      } else {
        remaining.push_back(pgno);
      }
    }
    if (!changed) {
      continue;
    }

    const ByteVec updated_value = encodeFreePages(remaining);
    const BTreeEngine::PutOutcome outcome =
        BTreeEngine::put(*this, free_root_, source_key, updated_value, txnid_);
    free_root_ = outcome.root;
    appendUniquePages(free_replaced_, outcome.replaced);
  }
}

void WriteTxn::commit() {
  if (finished_) {
    throw ShadowKvError("write transaction has already finished");
  }
  finished_ = true;

  try {
    reuse_allowed_ = false;
    finalizeConsumedRecords();

    std::vector<std::uint64_t> record_pages;
    appendUniquePages(record_pages, main_freed_);
    appendUniquePages(record_pages, free_replaced_);

    const ByteVec current_key = encodeU64(txnid_);
    const std::vector<std::uint64_t> final_path =
        BTreeEngine::pathToKey(*this, free_root_, current_key);
    appendUniquePages(record_pages, final_path);

    const ByteVec record_value = encodeFreePages(record_pages);
    const BTreeEngine::PutOutcome final_outcome =
        BTreeEngine::put(*this, free_root_, current_key, record_value, txnid_);
    free_root_ = final_outcome.root;

    for (const auto& entry : dirty_) {
      db_->device_->writePage(entry.first, entry.second);
    }
    if (db_->options_.durable_commits) {
      db_->device_->sync();
    }

    const MetaRecord new_meta{txnid_, main_root_, free_root_, total_pages_};
    std::lock_guard<std::mutex> meta_lock(db_->meta_mutex_);
    const std::uint32_t target_slot = db_->active_slot_ ^ 1U;
    db_->writeMetaSlot(target_slot, new_meta);
    db_->current_meta_ = new_meta;
    db_->active_slot_ = target_slot;
    db_->valid_meta_slots_ = 2U;
    db_->current_txnid_.store(txnid_, std::memory_order_release);
    db_->commits_.fetch_add(1U, std::memory_order_relaxed);
    committed_ = true;
  } catch (...) {
    committed_ = false;
    throw;
  }
}

void WriteTxn::abort() noexcept {
  finished_ = true;
  committed_ = false;
}

Database::Database(std::shared_ptr<BlockDevice> device, DatabaseOptions options)
    : device_(std::move(device)), options_(options), readers_(options.reader_table_capacity) {
  if (!device_) {
    throw ShadowKvError("block device must not be null");
  }
  if (options_.reader_table_capacity == 0) {
    throw ShadowKvError("reader table capacity must be positive");
  }
}

Database::~Database() = default;

std::shared_ptr<Database> Database::open(std::shared_ptr<BlockDevice> device,
                                       DatabaseOptions options) {
  std::shared_ptr<Database> database(new Database(std::move(device), options));
  database->openStorage();
  return database;
}

std::shared_ptr<Database> Database::openFile(const std::string& path,
                                              DatabaseOptions options) {
  return open(std::make_shared<FileBlockDevice>(path), options);
}

bool Database::decodeMeta(const PageBytes& page, MetaRecord* meta) {
  if (loadU64(page.data(), kMagicOffset) != kMetaMagic) {
    return false;
  }
  if (loadU32(page.data(), 8U) != kMetaVersion) {
    return false;
  }
  if (loadU32(page.data(), kHeaderSizeOffset) < kMetaHeaderSize) {
    return false;
  }
  const std::uint32_t stored_crc = loadU32(page.data(), kMetaCrcOffset);
  const std::uint32_t actual_crc = crc32c(page.data(), kMetaCrcLength);
  if (stored_crc != actual_crc) {
    return false;
  }

  MetaRecord decoded;
  decoded.txnid = loadU64(page.data(), kMetaTxnOffset);
  decoded.main_root = loadU64(page.data(), kMetaMainRootOffset);
  decoded.free_root = loadU64(page.data(), kMetaFreeRootOffset);
  decoded.total_pages = loadU64(page.data(), kMetaTotalPagesOffset);
  if (decoded.main_root < 2U || decoded.free_root < 2U || decoded.total_pages < 4U ||
      decoded.main_root >= decoded.total_pages || decoded.free_root >= decoded.total_pages) {
    return false;
  }
  *meta = decoded;
  return true;
}

PageBytes Database::encodeMeta(const MetaRecord& meta) {
  PageBytes page{};
  storeU64(page.data(), kMagicOffset, kMetaMagic);
  storeU32(page.data(), 8U, kMetaVersion);
  storeU32(page.data(), kHeaderSizeOffset, kMetaHeaderSize);
  storeU64(page.data(), kMetaTxnOffset, meta.txnid);
  storeU64(page.data(), kMetaMainRootOffset, meta.main_root);
  storeU64(page.data(), kMetaFreeRootOffset, meta.free_root);
  storeU64(page.data(), kMetaTotalPagesOffset, meta.total_pages);
  storeU32(page.data(), 48U, 0U);
  const std::uint32_t crc = crc32c(page.data(), kMetaCrcLength);
  storeU32(page.data(), kMetaCrcOffset, crc);
  return page;
}

void Database::writeMetaSlot(std::uint32_t slot, const MetaRecord& meta) {
  if (slot > 1U) {
    throw ShadowKvError("meta page slot must be 0 or 1");
  }
  device_->writePage(static_cast<std::uint64_t>(slot), encodeMeta(meta));
  if (options_.durable_commits) {
    device_->sync();
  }
}

void Database::openStorage() {
  MetaRecord slot_zero{};
  MetaRecord slot_one{};
  const bool valid_zero = decodeMeta(device_->readPage(0), &slot_zero);
  const bool valid_one = decodeMeta(device_->readPage(1), &slot_one);

  const MetaRecord* chosen = nullptr;
  std::uint32_t chosen_slot = 0;
  std::uint32_t valid_count = 0;
  if (valid_zero) {
    ++valid_count;
    chosen = &slot_zero;
    chosen_slot = 0;
  }
  if (valid_one && (chosen == nullptr || slot_one.txnid > chosen->txnid)) {
    ++valid_count;
    chosen = &slot_one;
    chosen_slot = 1;
  } else if (valid_one) {
    ++valid_count;
  }

  if (chosen == nullptr) {
    const PageBytes zero_meta = device_->readPage(0);
    const PageBytes one_meta = device_->readPage(1);
    const auto all_zero = [](const PageBytes& page) {
      return std::all_of(page.begin(), page.end(),
                         [](std::uint8_t value) { return value == 0U; });
    };
    if (!all_zero(zero_meta) || !all_zero(one_meta)) {
      throw ShadowKvError("both meta pages are invalid; refusing to overwrite device");
    }
    const PageBytes main_root = BTreeEngine::emptyLeafPage(2U, 0);
    const PageBytes free_root = BTreeEngine::emptyLeafPage(3U, 0);
    device_->writePage(2U, main_root);
    device_->writePage(3U, free_root);
    const MetaRecord initial{0U, 2U, 3U, 4U};
    writeMetaSlot(0U, initial);
    current_meta_ = initial;
    active_slot_ = 0;
    valid_meta_slots_ = 1;
    current_txnid_.store(0U, std::memory_order_release);
    return;
  }

  if (device_->pageCount() < chosen->total_pages) {
    throw ShadowKvError("valid meta points beyond block device size");
  }
  current_meta_ = *chosen;
  active_slot_ = chosen_slot;
  valid_meta_slots_ = valid_count;
  current_txnid_.store(chosen->txnid, std::memory_order_release);
}

ReadTxn Database::beginRead() {
  return ReadTxn(*this);
}

WriteTxn Database::beginWrite() {
  return WriteTxn(*this);
}

MetaInfo Database::metaInfo() const {
  std::lock_guard<std::mutex> lock(meta_mutex_);
  MetaInfo info;
  info.txnid = current_meta_.txnid;
  info.main_root = current_meta_.main_root;
  info.free_root = current_meta_.free_root;
  info.total_pages = current_meta_.total_pages;
  info.active_slot = active_slot_;
  info.valid_meta_slots = valid_meta_slots_;
  return info;
}

Stats Database::stats() const {
  Stats result;
  result.commits = commits_.load(std::memory_order_relaxed);
  result.fresh_pages = fresh_pages_.load(std::memory_order_relaxed);
  result.reused_pages = reused_pages_.load(std::memory_order_relaxed);
  result.active_readers = readers_.activeCount();
  result.reader_registrations = readers_.registrations();
  result.reader_capacity = options_.reader_table_capacity;
  return result;
}

std::uint64_t Database::oldestReaderTxnid() const noexcept {
  return readers_.oldest();
}

std::vector<FreeRecordInfo> Database::freeRecords() const {
  MetaRecord snapshot;
  {
    std::lock_guard<std::mutex> lock(meta_mutex_);
    snapshot = current_meta_;
  }
  std::vector<FreeRecordInfo> records;
  BTreeEngine::forEachRecord(*device_, snapshot.free_root,
                             [&](const ByteVec& key, const ByteVec& value) {
                               if (key.size() != 8U) {
                                 throw ShadowKvError("FreeDB key must be a transaction id");
                               }
                               FreeRecordInfo record;
                               record.txnid = loadU64(key.data(), 0);
                               record.pages = decodeFreePages(value);
                               records.push_back(std::move(record));
                             });
  std::sort(records.begin(), records.end(),
            [](const FreeRecordInfo& left, const FreeRecordInfo& right) {
              return left.txnid < right.txnid;
            });
  return records;
}

bool Database::checkIntegrity() const {
  try {
    MetaRecord snapshot;
    {
      std::lock_guard<std::mutex> lock(meta_mutex_);
      snapshot = current_meta_;
    }
    return BTreeEngine::validateTree(*device_, snapshot.main_root) &&
           BTreeEngine::validateTree(*device_, snapshot.free_root);
  } catch (...) {
    return false;
  }
}

}  // namespace shadowkv
