#include "btree/bplus_tree.hpp"

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <functional>
#include <limits>
#include <set>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

namespace btree {
namespace {

constexpr std::uint32_t kPageMagic = 0x31545042U;  // "BPT1" in little endian.
constexpr std::uint16_t kFormatVersion = 1;
constexpr std::size_t kHeaderSize = 64;
constexpr std::size_t kSlotSize = 8;
constexpr std::size_t kMaxKeySize = 2000;

enum class PageType : std::uint8_t {
    Meta = 1,
    Leaf = 2,
    Internal = 3,
    Free = 4,
};

constexpr std::uint8_t kFlagHighKey = 0x01U;

std::uint16_t readU16(const std::uint8_t* data) {
    return static_cast<std::uint16_t>(
        static_cast<std::uint16_t>(data[0]) |
        static_cast<std::uint16_t>(static_cast<std::uint16_t>(data[1]) << 8U));
}

std::uint32_t readU32(const std::uint8_t* data) {
    return static_cast<std::uint32_t>(data[0]) |
           (static_cast<std::uint32_t>(data[1]) << 8U) |
           (static_cast<std::uint32_t>(data[2]) << 16U) |
           (static_cast<std::uint32_t>(data[3]) << 24U);
}

std::uint64_t readU64(const std::uint8_t* data) {
    std::uint64_t value = 0;
    for (std::size_t i = 0; i < 8; ++i) {
        value |= static_cast<std::uint64_t>(data[i]) << (i * 8U);
    }
    return value;
}

void writeU16(std::uint8_t* data, std::uint16_t value) {
    data[0] = static_cast<std::uint8_t>(value & 0xFFU);
    data[1] = static_cast<std::uint8_t>((value >> 8U) & 0xFFU);
}

void writeU32(std::uint8_t* data, std::uint32_t value) {
    data[0] = static_cast<std::uint8_t>(value & 0xFFU);
    data[1] = static_cast<std::uint8_t>((value >> 8U) & 0xFFU);
    data[2] = static_cast<std::uint8_t>((value >> 16U) & 0xFFU);
    data[3] = static_cast<std::uint8_t>((value >> 24U) & 0xFFU);
}

void writeU64(std::uint8_t* data, std::uint64_t value) {
    for (std::size_t i = 0; i < 8; ++i) {
        data[i] = static_cast<std::uint8_t>((value >> (i * 8U)) & 0xFFU);
    }
}

std::size_t commonPrefix(const std::string& lhs, const std::string& rhs) {
    const std::size_t limit = std::min(lhs.size(), rhs.size());
    std::size_t length = 0;
    while (length < limit && lhs[length] == rhs[length]) {
        ++length;
    }
    return length;
}

struct Entry {
    std::string key;
    std::string value;
    PageId child = 0;
};

struct PageData {
    PageType type = PageType::Leaf;
    PageId id = 0;
    PageId left = 0;
    PageId right = 0;
    PageId first_child = 0;
    bool has_high = false;
    std::string high;
    std::vector<Entry> entries;

    std::size_t childCount() const {
        if (type != PageType::Internal) {
            return 0;
        }
        return entries.size() + 1U;
    }

    PageId childAt(std::size_t index) const {
        if (index == 0) {
            return first_child;
        }
        return entries[index - 1U].child;
    }
};

struct PathNode {
    PageId page = 0;
    std::uint16_t child_index = 0;
};

struct Meta {
    PageId root = 0;
    PageId next_page = 1;
    PageId free_head = 0;
    std::uint16_t height = 0;
    std::uint64_t count = 0;
};

std::size_t pagePrefixLength(const PageData& page) {
    if (page.entries.empty()) {
        return 0;
    }
    std::size_t prefix = commonPrefix(page.entries.front().key,
                                      page.entries.back().key);
    if (page.has_high) {
        prefix = std::min(prefix, commonPrefix(page.entries.front().key,
                                               page.high));
    }
    return prefix;
}

std::size_t entryPayloadSize(const Entry& entry, PageType type,
                             std::size_t prefix) {
    if (entry.key.size() < prefix) {
        throw std::runtime_error("entry key shorter than shared prefix");
    }
    const std::size_t value_size =
        type == PageType::Internal ? sizeof(std::uint32_t) : entry.value.size();
    return entry.key.size() - prefix + value_size;
}

std::size_t pageEncodedSize(const PageData& page) {
    if (page.type == PageType::Leaf || page.type == PageType::Internal) {
        const std::size_t prefix = pagePrefixLength(page);
        std::size_t size = kHeaderSize + page.entries.size() * kSlotSize +
                           prefix;
        for (const Entry& entry : page.entries) {
            size += entryPayloadSize(entry, page.type, prefix);
        }
        if (page.has_high) {
            if (page.high.size() < prefix) {
                throw std::runtime_error("high key shorter than shared prefix");
            }
            size += page.high.size() - prefix;
        }
        return size;
    }
    return kHeaderSize;
}

}  // namespace

struct BPlusTree::Impl {
    PageStore& store;
    Meta meta;
    std::size_t min_fill_bytes;

    Impl(PageStore& page_store, std::size_t min_fill)
        : store(page_store),
          min_fill_bytes(std::max<std::size_t>(
              256U, std::min<std::size_t>(min_fill, kPageSize / 2U))) {
        open();
    }

    static void writeDataHeader(PageBuffer& buffer, PageType type, PageId id) {
        buffer.fill(0);
        writeU32(buffer.data(), kPageMagic);
        writeU16(buffer.data() + 4, kFormatVersion);
        buffer[6] = static_cast<std::uint8_t>(type);
        writeU16(buffer.data() + 12,
                 static_cast<std::uint16_t>(kHeaderSize));
        writeU16(buffer.data() + 14,
                 static_cast<std::uint16_t>(kPageSize));
        writeU32(buffer.data() + 28, id);
    }

    static void writeMetaPage(PageBuffer& buffer, const Meta& value) {
        writeDataHeader(buffer, PageType::Meta, 0);
        writeU32(buffer.data() + kHeaderSize, value.root);
        writeU32(buffer.data() + kHeaderSize + 4, value.next_page);
        writeU32(buffer.data() + kHeaderSize + 8, value.free_head);
        writeU16(buffer.data() + kHeaderSize + 12, value.height);
        writeU16(buffer.data() + kHeaderSize + 14, 0);
        writeU64(buffer.data() + kHeaderSize + 16, value.count);
    }

    static Meta readMetaPage(const PageBuffer& buffer) {
        Meta value;
        value.root = readU32(buffer.data() + kHeaderSize);
        value.next_page = readU32(buffer.data() + kHeaderSize + 4);
        value.free_head = readU32(buffer.data() + kHeaderSize + 8);
        value.height = readU16(buffer.data() + kHeaderSize + 12);
        value.count = readU64(buffer.data() + kHeaderSize + 16);
        return value;
    }

    static bool isBlank(const PageBuffer& buffer) {
        for (std::uint8_t byte : buffer) {
            if (byte != 0U) {
                return false;
            }
        }
        return true;
    }

    void open() {
        PageBuffer buffer{};
        store.readPage(0, buffer);
        if (!isBlank(buffer) && readU32(buffer.data()) == kPageMagic &&
            buffer[6] == static_cast<std::uint8_t>(PageType::Meta)) {
            meta = readMetaPage(buffer);
            if (meta.root == 0 || meta.root >= meta.next_page ||
                meta.height == 0 || meta.height > 64) {
                throw std::runtime_error("invalid B+ tree metadata");
            }
            return;
        }
        initialize();
    }

    void initialize() {
        meta = Meta{};
        meta.root = 1;
        meta.next_page = 2;
        meta.free_head = 0;
        meta.height = 1;
        meta.count = 0;

        PageData root;
        root.type = PageType::Leaf;
        root.id = meta.root;
        savePage(root);
        flushMeta();
    }

    void flushMeta() const {
        PageBuffer buffer{};
        writeMetaPage(buffer, meta);
        store.writePage(0, buffer);
    }

    PageId allocatePage() {
        PageId id = 0;
        if (meta.free_head != 0) {
            id = meta.free_head;
            PageBuffer buffer{};
            store.readPage(id, buffer);
            if (readU32(buffer.data()) != kPageMagic ||
                buffer[6] != static_cast<std::uint8_t>(PageType::Free)) {
                throw std::runtime_error("corrupt free page list");
            }
            meta.free_head = readU32(buffer.data() + 40);
        } else {
            id = meta.next_page;
            if (id == std::numeric_limits<PageId>::max()) {
                throw std::runtime_error("page id space exhausted");
            }
            meta.next_page = id + 1U;
        }
        return id;
    }

    void freePage(PageId id) {
        if (id == 0 || id == meta.root) {
            throw std::runtime_error("attempted to free reserved page");
        }
        PageBuffer buffer{};
        writeDataHeader(buffer, PageType::Free, id);
        writeU32(buffer.data() + 40, meta.free_head);
        store.writePage(id, buffer);
        meta.free_head = id;
    }

    PageData readPage(PageId id) const {
        PageBuffer buffer{};
        store.readPage(id, buffer);
        if (readU32(buffer.data()) != kPageMagic) {
            throw std::runtime_error("bad page magic on page " +
                                     std::to_string(id));
        }
        const auto type = static_cast<PageType>(buffer[6]);
        if (type != PageType::Leaf && type != PageType::Internal) {
            throw std::runtime_error("unexpected page type on page " +
                                     std::to_string(id));
        }
        if (readU32(buffer.data() + 28) != id) {
            throw std::runtime_error("page id mismatch on page " +
                                     std::to_string(id));
        }

        PageData page;
        page.type = type;
        page.id = id;
        page.left = readU32(buffer.data() + 20);
        page.right = readU32(buffer.data() + 24);
        page.first_child = readU32(buffer.data() + 40);

        const std::uint16_t count = readU16(buffer.data() + 8);
        const std::uint16_t free_start = readU16(buffer.data() + 12);
        const std::uint16_t free_end = readU16(buffer.data() + 14);
        const std::uint16_t fragmented = readU16(buffer.data() + 16);
        const std::uint16_t prefix_length = readU16(buffer.data() + 18);
        const std::uint16_t high_length = readU16(buffer.data() + 32);
        const std::uint16_t high_offset = readU16(buffer.data() + 34);
        const std::uint16_t prefix_offset = readU16(buffer.data() + 36);
        const std::uint8_t flags = buffer[7];

        const std::size_t expected_free_start =
            kHeaderSize + static_cast<std::size_t>(count) * kSlotSize;
        if (free_start != expected_free_start || free_end > kPageSize ||
            free_start > free_end || prefix_length > free_end ||
            (prefix_length != 0 && prefix_offset > kPageSize -
                                                   prefix_length)) {
            throw std::runtime_error("invalid slotted page bounds on page " +
                                     std::to_string(id));
        }
        if ((flags & kFlagHighKey) != 0U && high_length < prefix_length) {
            throw std::runtime_error("invalid high key prefix on page " +
                                     std::to_string(id));
        }
        if ((flags & kFlagHighKey) == 0U && high_length != 0) {
            throw std::runtime_error("high key flag mismatch on page " +
                                     std::to_string(id));
        }

        const std::string prefix(
            reinterpret_cast<const char*>(buffer.data() + prefix_offset),
            static_cast<std::size_t>(prefix_length));
        if (page.type == PageType::Internal && page.first_child == 0) {
            throw std::runtime_error("internal page without first child");
        }

        struct Range {
            std::size_t begin;
            std::size_t end;
        };
        std::vector<Range> ranges;
        ranges.reserve(static_cast<std::size_t>(count) + 2U);
        std::size_t payload_bytes = 0;
        std::size_t minimum_payload = kPageSize;

        auto add_range = [&ranges, &payload_bytes, &minimum_payload](
                             std::size_t begin, std::size_t end) {
            if (end < begin || end > kPageSize) {
                throw std::runtime_error("payload outside page");
            }
            if (end != begin) {
                ranges.push_back(Range{begin, end});
                payload_bytes += end - begin;
                minimum_payload = std::min(minimum_payload, begin);
            }
        };

        const std::size_t prefix_begin = prefix_offset;
        add_range(prefix_begin, prefix_begin + prefix_length);

        page.has_high = (flags & kFlagHighKey) != 0U;
        if (page.has_high) {
            const std::size_t suffix =
                static_cast<std::size_t>(high_length) - prefix_length;
            add_range(high_offset, static_cast<std::size_t>(high_offset) +
                                       suffix);
            page.high = prefix +
                        std::string(reinterpret_cast<const char*>(
                                        buffer.data() + high_offset),
                                    suffix);
        }

        page.entries.reserve(static_cast<std::size_t>(count));
        for (std::size_t i = 0; i < count; ++i) {
            const std::uint8_t* slot =
                buffer.data() + kHeaderSize + i * kSlotSize;
            const std::uint16_t offset = readU16(slot);
            const std::uint16_t key_length = readU16(slot + 2);
            const std::uint16_t value_length = readU16(slot + 4);
            if (key_length < prefix_length) {
                throw std::runtime_error("key shorter than prefix");
            }
            if (page.type == PageType::Internal &&
                value_length != sizeof(std::uint32_t)) {
                throw std::runtime_error("invalid internal child encoding");
            }
            const std::size_t suffix =
                static_cast<std::size_t>(key_length) - prefix_length;
            const std::size_t payload =
                suffix + static_cast<std::size_t>(value_length);
            add_range(offset, static_cast<std::size_t>(offset) + payload);

            Entry entry;
            entry.key = prefix +
                        std::string(reinterpret_cast<const char*>(
                                        buffer.data() + offset),
                                    suffix);
            if (page.type == PageType::Internal) {
                entry.child = readU32(buffer.data() + offset + suffix);
            } else {
                entry.value.assign(reinterpret_cast<const char*>(
                                       buffer.data() + offset + suffix),
                                   value_length);
            }
            page.entries.push_back(std::move(entry));
        }

        std::sort(ranges.begin(), ranges.end(),
                  [](const Range& lhs, const Range& rhs) {
                      if (lhs.begin != rhs.begin) {
                          return lhs.begin < rhs.begin;
                      }
                      return lhs.end < rhs.end;
                  });
        for (std::size_t i = 1; i < ranges.size(); ++i) {
            if (ranges[i].begin < ranges[i - 1U].end) {
                throw std::runtime_error("overlapping page payloads on page " +
                                         std::to_string(id));
            }
        }
        if (payload_bytes != 0) {
            if (minimum_payload < free_end) {
                throw std::runtime_error(
                    "payload begins inside contiguous free area on page " +
                    std::to_string(id));
            }
        } else if (free_end != kPageSize) {
            throw std::runtime_error("invalid empty payload area");
        }
        const std::size_t expected_fragmented =
            kPageSize - static_cast<std::size_t>(free_end) - payload_bytes;
        if (fragmented != expected_fragmented) {
            throw std::runtime_error("fragmentation counter mismatch on page " +
                                     std::to_string(id));
        }
        return page;
    }

    void savePage(const PageData& page) const {
        const std::size_t size = pageEncodedSize(page);
        if (size > kPageSize || size > static_cast<std::size_t>(
                                         std::numeric_limits<std::uint16_t>::
                                             max())) {
            throw std::length_error(
                "page overflow on page " + std::to_string(page.id) +
                " type " +
                std::to_string(static_cast<unsigned int>(page.type)) +
                " size " + std::to_string(size) + " entries " +
                std::to_string(page.entries.size()));
        }

        PageBuffer buffer{};
        writeDataHeader(buffer, page.type, page.id);
        const std::size_t prefix_length = pagePrefixLength(page);
        const std::uint16_t count = static_cast<std::uint16_t>(
            page.entries.size());
        const std::uint16_t free_start = static_cast<std::uint16_t>(
            kHeaderSize + page.entries.size() * kSlotSize);

        writeU16(buffer.data() + 8, count);
        writeU16(buffer.data() + 12, free_start);
        writeU16(buffer.data() + 18,
                 static_cast<std::uint16_t>(prefix_length));
        writeU32(buffer.data() + 20, page.left);
        writeU32(buffer.data() + 24, page.right);
        writeU32(buffer.data() + 28, page.id);
        writeU32(buffer.data() + 40, page.first_child);
        if (page.has_high) {
            buffer[7] = static_cast<std::uint8_t>(buffer[7] | kFlagHighKey);
            writeU16(buffer.data() + 32,
                     static_cast<std::uint16_t>(page.high.size()));
        }

        std::size_t cursor = kPageSize;
        if (page.has_high) {
            const std::size_t suffix = page.high.size() - prefix_length;
            cursor -= suffix;
            std::memcpy(buffer.data() + cursor,
                        page.high.data() + prefix_length, suffix);
            writeU16(buffer.data() + 34,
                     static_cast<std::uint16_t>(cursor));
        } else {
            writeU16(buffer.data() + 34, static_cast<std::uint16_t>(kPageSize));
        }

        cursor -= prefix_length;
        if (prefix_length != 0) {
            const std::string prefix =
                page.entries.front().key.substr(0, prefix_length);
            std::memcpy(buffer.data() + cursor, prefix.data(), prefix_length);
        }
        writeU16(buffer.data() + 36,
                 static_cast<std::uint16_t>(cursor));

        for (std::size_t i = page.entries.size(); i > 0; --i) {
            const std::size_t index = i - 1U;
            const Entry& entry = page.entries[index];
            const std::size_t suffix = entry.key.size() - prefix_length;
            const std::size_t value_size =
                page.type == PageType::Internal ? sizeof(std::uint32_t)
                                                : entry.value.size();
            const std::size_t payload = suffix + value_size;
            cursor -= payload;
            std::memcpy(buffer.data() + cursor, entry.key.data() + prefix_length,
                        suffix);
            std::uint8_t* slot =
                buffer.data() + kHeaderSize + index * kSlotSize;
            writeU16(slot, static_cast<std::uint16_t>(cursor));
            writeU16(slot + 2,
                     static_cast<std::uint16_t>(entry.key.size()));
            writeU16(slot + 4, static_cast<std::uint16_t>(value_size));
            writeU16(slot + 6, 0);
            if (page.type == PageType::Internal) {
                writeU32(buffer.data() + cursor + suffix, entry.child);
            } else if (value_size != 0) {
                std::memcpy(buffer.data() + cursor + suffix,
                            entry.value.data(), value_size);
            }
        }

        writeU16(buffer.data() + 14, static_cast<std::uint16_t>(cursor));
        writeU16(buffer.data() + 16, 0);
        store.writePage(page.id, buffer);
    }

    void refreshHigh(PageData& page) const {
        if (page.type == PageType::Leaf) {
            if (page.entries.empty()) {
                page.has_high = false;
                page.high.clear();
            } else {
                page.has_high = true;
                page.high = page.entries.back().key;
            }
            return;
        }
        if (page.first_child == 0) {
            page.has_high = false;
            page.high.clear();
            return;
        }
        const PageId last_child =
            page.entries.empty() ? page.first_child : page.entries.back().child;
        const PageData child = readPage(last_child);
        page.has_high = child.has_high;
        page.high = child.high;
    }

    std::optional<std::string> subtreeMin(PageId id) const {
        PageId current = id;
        for (std::size_t depth = 0; depth < 64; ++depth) {
            const PageData page = readPage(current);
            if (page.type == PageType::Leaf) {
                if (page.entries.empty()) {
                    return std::nullopt;
                }
                return page.entries.front().key;
            }
            if (page.first_child == 0) {
                throw std::runtime_error("internal page has no child");
            }
            current = page.first_child;
        }
        throw std::runtime_error("tree depth exceeds limit");
    }

    std::optional<std::string> subtreeHigh(PageId id) const {
        const PageData page = readPage(id);
        if (!page.has_high) {
            return std::nullopt;
        }
        return page.high;
    }

    std::vector<PathNode> findPath(std::string_view key) const {
        std::vector<PathNode> path;
        PageId current = meta.root;
        std::uint16_t child_index = 0;
        for (std::size_t depth = 0; depth < 64; ++depth) {
            path.push_back(PathNode{current, child_index});
            const PageData page = readPage(current);
            if (page.type == PageType::Leaf) {
                if (path.size() != meta.height) {
                    throw std::runtime_error("leaf depth differs from metadata");
                }
                return path;
            }
            std::size_t next_index = 0;
            if (!page.entries.empty()) {
                const auto it = std::upper_bound(
                    page.entries.begin(), page.entries.end(), key,
                    [](std::string_view value, const Entry& entry) {
                        return value < entry.key;
                    });
                next_index =
                    static_cast<std::size_t>(it - page.entries.begin());
            }
            if (next_index >= page.childCount()) {
                throw std::runtime_error("internal routing outside child range");
            }
            current = page.childAt(next_index);
            child_index = static_cast<std::uint16_t>(next_index);
        }
        throw std::runtime_error("tree depth exceeds limit");
    }

    void refreshAncestors(const std::vector<PathNode>& path,
                          int highest_level) {
        for (int level = highest_level; level >= 0; --level) {
            PageData page = readPage(path[static_cast<std::size_t>(level)].page);
            if (page.type != PageType::Internal) {
                throw std::runtime_error("ancestor is not internal");
            }
            for (Entry& entry : page.entries) {
                const auto minimum = subtreeMin(entry.child);
                if (!minimum.has_value()) {
                    throw std::runtime_error("empty child below internal page");
                }
                entry.key = *minimum;
            }
            refreshHigh(page);
            if (fits(page)) {
                savePage(page);
                continue;
            }
            const auto promotion = splitInternal(page);
            propagateInsert(path, static_cast<std::size_t>(level),
                            promotion.first, promotion.second);
            return;
        }
    }

    bool fits(const PageData& page) const {
        return pageEncodedSize(page) <= kPageSize;
    }

    bool underfull(const PageData& page) const {
        if (page.entries.empty()) {
            return true;
        }
        return pageEncodedSize(page) < min_fill_bytes;
    }

    bool tryInsertLeafRaw(PageId id, std::uint16_t index,
                          const Entry& entry,
                          std::size_t prefix_length) const {
        PageBuffer buffer{};
        store.readPage(id, buffer);
        if (readU32(buffer.data()) != kPageMagic ||
            buffer[6] != static_cast<std::uint8_t>(PageType::Leaf)) {
            return false;
        }
        const std::uint16_t count = readU16(buffer.data() + 8);
        const std::uint16_t free_start = readU16(buffer.data() + 12);
        const std::uint16_t free_end = readU16(buffer.data() + 14);
        const std::uint16_t stored_prefix = readU16(buffer.data() + 18);
        if (index > count || stored_prefix != prefix_length ||
            entry.key.size() < prefix_length) {
            return false;
        }

        const std::size_t suffix = entry.key.size() - prefix_length;
        const std::size_t payload = suffix + entry.value.size();
        const std::size_t required = payload + kSlotSize;
        if (static_cast<std::size_t>(free_end) <
            static_cast<std::size_t>(free_start) + required) {
            return false;
        }
        const std::size_t offset =
            static_cast<std::size_t>(free_end) - payload;
        if (offset < static_cast<std::size_t>(free_start) + kSlotSize) {
            return false;
        }

        if (suffix != 0) {
            std::memcpy(buffer.data() + offset,
                        entry.key.data() + prefix_length, suffix);
        }
        if (!entry.value.empty()) {
            std::memcpy(buffer.data() + offset + suffix,
                        entry.value.data(), entry.value.size());
        }

        std::uint8_t* slots = buffer.data() + kHeaderSize;
        if (index < count) {
            std::memmove(
                slots + static_cast<std::size_t>(index + 1U) * kSlotSize,
                slots + static_cast<std::size_t>(index) * kSlotSize,
                static_cast<std::size_t>(count - index) * kSlotSize);
        }
        std::uint8_t* slot =
            slots + static_cast<std::size_t>(index) * kSlotSize;
        writeU16(slot, static_cast<std::uint16_t>(offset));
        writeU16(slot + 2,
                 static_cast<std::uint16_t>(entry.key.size()));
        writeU16(slot + 4,
                 static_cast<std::uint16_t>(entry.value.size()));
        writeU16(slot + 6, 0);
        writeU16(buffer.data() + 8,
                 static_cast<std::uint16_t>(count + 1U));
        writeU16(buffer.data() + 12,
                 static_cast<std::uint16_t>(free_start + kSlotSize));
        writeU16(buffer.data() + 14,
                 static_cast<std::uint16_t>(offset));
        store.writePage(id, buffer);
        return true;
    }

    bool tryUpdateLeafRaw(PageId id, std::uint16_t index,
                          std::string_view value,
                          std::size_t prefix_length) const {
        PageBuffer buffer{};
        store.readPage(id, buffer);
        if (readU32(buffer.data()) != kPageMagic ||
            buffer[6] != static_cast<std::uint8_t>(PageType::Leaf)) {
            return false;
        }
        const std::uint16_t count = readU16(buffer.data() + 8);
        const std::uint16_t free_start = readU16(buffer.data() + 12);
        const std::uint16_t free_end = readU16(buffer.data() + 14);
        const std::uint16_t fragmented = readU16(buffer.data() + 16);
        const std::uint16_t stored_prefix = readU16(buffer.data() + 18);
        if (index >= count || stored_prefix != prefix_length) {
            return false;
        }

        std::uint8_t* slot =
            buffer.data() + kHeaderSize +
            static_cast<std::size_t>(index) * kSlotSize;
        const std::uint16_t old_offset = readU16(slot);
        const std::uint16_t key_length = readU16(slot + 2);
        const std::uint16_t old_value_length = readU16(slot + 4);
        if (key_length < prefix_length) {
            return false;
        }
        const std::size_t suffix =
            static_cast<std::size_t>(key_length) - prefix_length;
        const std::size_t old_payload =
            suffix + static_cast<std::size_t>(old_value_length);
        const std::size_t new_payload = suffix + value.size();
        if (new_payload > static_cast<std::size_t>(
                              std::numeric_limits<std::uint16_t>::max())) {
            return false;
        }

        if (new_payload <= old_payload) {
            if (!value.empty()) {
                std::memcpy(buffer.data() + old_offset + suffix,
                            value.data(), value.size());
            }
            writeU16(slot + 4,
                     static_cast<std::uint16_t>(value.size()));
            writeU16(buffer.data() + 16,
                     static_cast<std::uint16_t>(
                         fragmented + (old_payload - new_payload)));
            store.writePage(id, buffer);
            return true;
        }

        if (static_cast<std::size_t>(free_end) <
            static_cast<std::size_t>(free_start) + new_payload) {
            return false;
        }
        const std::size_t new_offset =
            static_cast<std::size_t>(free_end) - new_payload;
        if (suffix != 0) {
            std::memcpy(buffer.data() + new_offset,
                        buffer.data() + old_offset, suffix);
        }
        if (!value.empty()) {
            std::memcpy(buffer.data() + new_offset + suffix,
                        value.data(), value.size());
        }
        writeU16(slot, static_cast<std::uint16_t>(new_offset));
        writeU16(slot + 4,
                 static_cast<std::uint16_t>(value.size()));
        writeU16(buffer.data() + 14,
                 static_cast<std::uint16_t>(new_offset));
        writeU16(buffer.data() + 16,
                 static_cast<std::uint16_t>(fragmented + old_payload));
        store.writePage(id, buffer);
        return true;
    }

    bool tryEraseLeafRaw(PageId id, std::uint16_t index) const {
        PageBuffer buffer{};
        store.readPage(id, buffer);
        if (readU32(buffer.data()) != kPageMagic ||
            buffer[6] != static_cast<std::uint8_t>(PageType::Leaf)) {
            return false;
        }
        const std::uint16_t count = readU16(buffer.data() + 8);
        const std::uint16_t free_start = readU16(buffer.data() + 12);
        const std::uint16_t prefix_length = readU16(buffer.data() + 18);
        const std::uint16_t fragmented = readU16(buffer.data() + 16);
        if (index == 0 || index + 1U >= count) {
            return false;
        }

        std::uint8_t* slots = buffer.data() + kHeaderSize;
        const std::uint8_t* slot =
            slots + static_cast<std::size_t>(index) * kSlotSize;
        const std::uint16_t key_length = readU16(slot + 2);
        const std::uint16_t value_length = readU16(slot + 4);
        if (key_length < prefix_length) {
            return false;
        }
        const std::size_t payload =
            static_cast<std::size_t>(key_length) - prefix_length +
            static_cast<std::size_t>(value_length);
        std::memmove(
            slots + static_cast<std::size_t>(index) * kSlotSize,
            slots + static_cast<std::size_t>(index + 1U) * kSlotSize,
            static_cast<std::size_t>(count - index - 1U) * kSlotSize);
        writeU16(buffer.data() + 8,
                 static_cast<std::uint16_t>(count - 1U));
        writeU16(buffer.data() + 12,
                 static_cast<std::uint16_t>(free_start - kSlotSize));
        writeU16(buffer.data() + 16,
                 static_cast<std::uint16_t>(fragmented + payload));
        store.writePage(id, buffer);
        return true;
    }

    std::size_t chooseLeafCut(const PageData& page) const {
        const std::size_t count = page.entries.size();
        if (count < 2) {
            throw std::length_error("cannot split a single-entry page");
        }
        std::size_t best_cut = 0;
        std::size_t best_difference = std::numeric_limits<std::size_t>::max();
        std::size_t best_count_balance = std::numeric_limits<std::size_t>::max();
        for (std::size_t cut = 1; cut < count; ++cut) {
            PageData left;
            left.type = PageType::Leaf;
            left.entries.assign(page.entries.begin(),
                                page.entries.begin() +
                                    static_cast<std::ptrdiff_t>(cut));
            left.has_high = true;
            left.high = left.entries.back().key;

            PageData right;
            right.type = PageType::Leaf;
            right.entries.assign(
                page.entries.begin() + static_cast<std::ptrdiff_t>(cut),
                page.entries.end());
            right.has_high = true;
            right.high = right.entries.back().key;

            const std::size_t left_size = pageEncodedSize(left);
            const std::size_t right_size = pageEncodedSize(right);
            if (left_size > kPageSize || right_size > kPageSize) {
                continue;
            }
            const std::size_t difference =
                left_size > right_size ? left_size - right_size
                                       : right_size - left_size;
            const std::size_t midpoint = count / 2U;
            const std::size_t count_balance =
                cut > midpoint ? cut - midpoint : midpoint - cut;
            if (best_cut == 0 || difference < best_difference ||
                (difference == best_difference &&
                 count_balance < best_count_balance)) {
                best_cut = cut;
                best_difference = difference;
                best_count_balance = count_balance;
            }
        }
        if (best_cut == 0) {
            throw std::length_error("no byte-balanced leaf split point");
        }
        return best_cut;
    }

    std::pair<std::string, PageId> splitLeaf(const PageData& page) {
        const std::size_t cut = chooseLeafCut(page);
        const PageId right_id = allocatePage();

        PageData left = page;
        left.entries.assign(page.entries.begin(),
                            page.entries.begin() +
                                static_cast<std::ptrdiff_t>(cut));
        left.right = right_id;
        left.has_high = true;
        left.high = left.entries.back().key;

        PageData right;
        right.type = PageType::Leaf;
        right.id = right_id;
        right.left = page.id;
        right.right = page.right;
        right.entries.assign(
            page.entries.begin() + static_cast<std::ptrdiff_t>(cut),
            page.entries.end());
        right.has_high = true;
        right.high = right.entries.back().key;

        savePage(left);
        savePage(right);

        if (right.right != 0) {
            PageData next = readPage(right.right);
            next.left = right_id;
            savePage(next);
        }
        return std::make_pair(right.entries.front().key, right_id);
    }

    std::pair<std::string, PageId> splitInternal(const PageData& page) {
        const std::size_t count = page.entries.size();
        if (count < 2) {
            throw std::length_error("cannot split a single-entry internal page");
        }

        if (count == 2) {
            PageData left = page;
            left.entries.resize(1);
            refreshHigh(left);
            savePage(left);
            return std::make_pair(page.entries[1].key,
                                  page.entries[1].child);
        }

        std::size_t best_promote = 0;
        std::size_t best_difference = std::numeric_limits<std::size_t>::max();
        for (std::size_t promote = 1; promote + 1U < count; ++promote) {
            PageData left;
            left.type = PageType::Internal;
            left.entries.assign(page.entries.begin(),
                                page.entries.begin() +
                                    static_cast<std::ptrdiff_t>(promote));
            const auto left_high =
                subtreeHigh(left.entries.back().child);
            if (!left_high.has_value()) {
                throw std::runtime_error("empty internal child");
            }
            left.has_high = true;
            left.high = *left_high;

            PageData right;
            right.type = PageType::Internal;
            right.first_child = page.entries[promote].child;
            right.entries.assign(
                page.entries.begin() +
                    static_cast<std::ptrdiff_t>(promote + 1U),
                page.entries.end());
            const auto right_high = subtreeHigh(right.entries.empty()
                                                    ? right.first_child
                                                    : right.entries.back().child);
            if (!right_high.has_value()) {
                throw std::runtime_error("empty internal child");
            }
            right.has_high = true;
            right.high = *right_high;

            const std::size_t left_size = pageEncodedSize(left);
            const std::size_t right_size = pageEncodedSize(right);
            if (left_size > kPageSize || right_size > kPageSize) {
                continue;
            }
            const std::size_t difference =
                left_size > right_size ? left_size - right_size
                                       : right_size - left_size;
            if (best_promote == 0 || difference < best_difference) {
                best_promote = promote;
                best_difference = difference;
            }
        }
        if (best_promote == 0) {
            throw std::length_error("no byte-balanced internal split point");
        }

        const PageId right_id = allocatePage();
        PageData left = page;
        left.entries.assign(page.entries.begin(),
                            page.entries.begin() +
                                static_cast<std::ptrdiff_t>(best_promote));
        left.right = right_id;
        refreshHigh(left);

        PageData right;
        right.type = PageType::Internal;
        right.id = right_id;
        right.left = page.id;
        right.right = page.right;
        right.first_child = page.entries[best_promote].child;
        right.entries.assign(
            page.entries.begin() +
                static_cast<std::ptrdiff_t>(best_promote + 1U),
            page.entries.end());
        refreshHigh(right);

        savePage(left);
        savePage(right);
        if (right.right != 0) {
            PageData next = readPage(right.right);
            next.left = right_id;
            savePage(next);
        }
        return std::make_pair(page.entries[best_promote].key, right_id);
    }

    void propagateInsert(const std::vector<PathNode>& path,
                         std::size_t split_level, const std::string& separator,
                         PageId right_child) {
        if (split_level == 0) {
            const PageId new_root_id = allocatePage();
            PageData new_root;
            new_root.type = PageType::Internal;
            new_root.id = new_root_id;
            new_root.first_child = path[0].page;
            Entry promoted;
            promoted.key = separator;
            promoted.child = right_child;
            new_root.entries.push_back(std::move(promoted));
            refreshHigh(new_root);
            savePage(new_root);
            meta.root = new_root_id;
            if (meta.height == std::numeric_limits<std::uint16_t>::max()) {
                throw std::runtime_error("tree height overflow");
            }
            meta.height = static_cast<std::uint16_t>(meta.height + 1U);
            return;
        }

        const std::size_t parent_level = split_level - 1U;
        PageData parent = readPage(path[parent_level].page);
        if (parent.type != PageType::Internal) {
            throw std::runtime_error("parent of split is not internal");
        }
        const std::size_t child_index = path[split_level].child_index;
        if (child_index > parent.entries.size()) {
            throw std::runtime_error("invalid split child index");
        }
        Entry inserted;
        inserted.key = separator;
        inserted.child = right_child;
        parent.entries.insert(
            parent.entries.begin() +
                static_cast<std::ptrdiff_t>(child_index),
            std::move(inserted));
        refreshHigh(parent);

        if (fits(parent)) {
            savePage(parent);
            if (parent_level > 0) {
                refreshAncestors(
                    path, static_cast<int>(parent_level) - 1);
            }
            return;
        }

        const auto promotion = splitInternal(parent);
        propagateInsert(path, parent_level, promotion.first, promotion.second);
    }

    PageData buildMergedPage(PageData left, const PageData& right,
                             const std::string& separator) const {
        if (left.type != right.type) {
            throw std::runtime_error("cannot merge pages of different types");
        }
        if (left.type == PageType::Leaf) {
            left.entries.insert(left.entries.end(), right.entries.begin(),
                                right.entries.end());
        } else {
            Entry bridge;
            bridge.key = separator;
            bridge.child = right.first_child;
            left.entries.push_back(std::move(bridge));
            left.entries.insert(left.entries.end(), right.entries.begin(),
                                right.entries.end());
        }
        left.right = right.right;
        refreshHigh(left);
        return left;
    }

    void rebalance(const std::vector<PathNode>& path, std::size_t level) {
        PageData node = readPage(path[level].page);

        if (level == 0) {
            while (node.type == PageType::Internal && node.entries.empty()) {
                if (node.first_child == 0 || meta.height <= 1U) {
                    throw std::runtime_error("invalid root collapse");
                }
                const PageId old_root = node.id;
                const PageId new_root = node.first_child;
                meta.root = new_root;
                meta.height = static_cast<std::uint16_t>(meta.height - 1U);
                freePage(old_root);
                node = readPage(new_root);
            }
            refreshHigh(node);
            savePage(node);
            return;
        }

        if (!underfull(node)) {
            return;
        }

        PageData parent = readPage(path[level - 1U].page);
        if (parent.type != PageType::Internal) {
            throw std::runtime_error("rebalance parent is not internal");
        }
        const std::size_t child_index = path[level].child_index;
        if (child_index >= parent.childCount()) {
            throw std::runtime_error("rebalance child index out of range");
        }

        std::size_t left_index = 0;
        std::size_t right_index = 0;
        if (child_index > 0) {
            left_index = child_index - 1U;
            right_index = child_index;
        } else if (parent.childCount() > 1U) {
            left_index = 0;
            right_index = 1;
        } else {
            rebalance(path, level - 1U);
            return;
        }

        PageData left = readPage(parent.childAt(left_index));
        PageData right = readPage(parent.childAt(right_index));
        std::string separator = parent.entries[right_index - 1U].key;
        PageData merged = buildMergedPage(left, right, separator);

        if (fits(merged)) {
            const PageId right_id = right.id;
            savePage(merged);
            if (merged.right != 0) {
                PageData next = readPage(merged.right);
                next.left = merged.id;
                savePage(next);
            }
            freePage(right_id);

            parent.entries.erase(
                parent.entries.begin() +
                static_cast<std::ptrdiff_t>(right_index - 1U));
            refreshHigh(parent);
            savePage(parent);

            if (level == 1U) {
                rebalance(path, 0);
            } else {
                refreshAncestors(path, static_cast<int>(level) - 2);
                if (underfull(parent)) {
                    rebalance(path, level - 1U);
                }
            }
            return;
        }

        bool redistributed = false;
        if (child_index > 0) {
            while (underfull(right) && left.entries.size() > 1U) {
                Entry moved = left.entries.back();
                PageData candidate = right;
                if (node.type == PageType::Leaf) {
                    candidate.entries.insert(candidate.entries.begin(),
                                             std::move(moved));
                } else {
                    Entry bridge;
                    bridge.key = separator;
                    bridge.child = right.first_child;
                    candidate.entries.insert(candidate.entries.begin(),
                                             std::move(bridge));
                    candidate.first_child = moved.child;
                }
                if (!fits(candidate)) {
                    break;
                }
                left.entries.pop_back();
                right = std::move(candidate);
                if (node.type == PageType::Internal) {
                    separator = moved.key;
                }
                redistributed = true;
            }
        } else {
            while (underfull(left) && right.entries.size() > 1U) {
                Entry moved = right.entries.front();
                PageData candidate = left;
                if (node.type == PageType::Leaf) {
                    candidate.entries.push_back(std::move(moved));
                    candidate.has_high = true;
                    candidate.high = candidate.entries.back().key;
                } else {
                    Entry bridge;
                    bridge.key = separator;
                    bridge.child = right.first_child;
                    candidate.entries.push_back(std::move(bridge));
                }
                if (!fits(candidate)) {
                    break;
                }
                right.entries.erase(right.entries.begin());
                if (node.type == PageType::Internal) {
                    right.first_child = moved.child;
                    separator = moved.key;
                }
                left = std::move(candidate);
                redistributed = true;
            }
        }

        if (!redistributed) {
            return;
        }

        refreshHigh(left);
        refreshHigh(right);
        savePage(left);
        savePage(right);
        refreshAncestors(path, static_cast<int>(level) - 1);
        const PageData updated_parent = readPage(parent.id);
        if (underfull(updated_parent)) {
            rebalance(path, level - 1U);
        }
    }

    void verifyOrThrow() const {
        if (meta.root == 0 || meta.root >= meta.next_page ||
            meta.height == 0 || meta.height > 64) {
            throw std::runtime_error("invalid metadata");
        }

        struct State {
            std::set<PageId> visited;
            PageId previous_leaf = 0;
            std::uint32_t leaf_depth = 0;
            bool leaf_depth_set = false;
            bool have_last_key = false;
            std::string last_key;
            std::uint64_t count = 0;
        } state;

        std::function<void(PageId, std::uint32_t)> visit =
            [&](PageId id, std::uint32_t depth) {
                if (id == 0 || id >= meta.next_page) {
                    throw std::runtime_error("page id outside allocated range");
                }
                if (!state.visited.insert(id).second) {
                    throw std::runtime_error("cycle or duplicate page " +
                                             std::to_string(id));
                }
                const PageData page = readPage(id);
                if (page.type == PageType::Leaf) {
                    if (page.first_child != 0) {
                        throw std::runtime_error(
                            "leaf has an internal first-child pointer");
                    }
                    if (depth != meta.height) {
                        throw std::runtime_error("leaf depth mismatch");
                    }
                    if (!state.leaf_depth_set) {
                        state.leaf_depth = depth;
                        state.leaf_depth_set = true;
                    } else if (state.leaf_depth != depth) {
                        throw std::runtime_error(
                            "leaves have different depths");
                    }
                    if (page.entries.empty() && depth != 1U) {
                        throw std::runtime_error("empty non-root leaf");
                    }
                    if (page.left != state.previous_leaf) {
                        throw std::runtime_error(
                            "leaf left sibling mismatch");
                    }
                    if (state.previous_leaf != 0) {
                        const PageData previous =
                            readPage(state.previous_leaf);
                        if (previous.right != id) {
                            throw std::runtime_error(
                                "leaf right sibling mismatch");
                        }
                    }
                    for (std::size_t i = 0; i < page.entries.size(); ++i) {
                        const std::string& key = page.entries[i].key;
                        if (i > 0 &&
                            !(page.entries[i - 1U].key < key)) {
                            throw std::runtime_error(
                                "leaf keys are not strictly ordered");
                        }
                        if (state.have_last_key && !(state.last_key < key)) {
                            throw std::runtime_error(
                                "global key order is not strict");
                        }
                        state.last_key = key;
                        state.have_last_key = true;
                    }
                    if (!page.entries.empty()) {
                        if (!page.has_high ||
                            page.high != page.entries.back().key) {
                            throw std::runtime_error(
                                "leaf high key mismatch");
                        }
                    } else if (page.has_high) {
                        throw std::runtime_error(
                            "empty leaf has a high key");
                    }
                    state.previous_leaf = id;
                    state.count +=
                        static_cast<std::uint64_t>(page.entries.size());
                    return;
                }

                if (page.entries.empty()) {
                    throw std::runtime_error(
                        "non-root collapse should have removed empty internal");
                }
                if (page.first_child == 0) {
                    throw std::runtime_error("internal page has no first child");
                }
                for (std::size_t i = 1; i < page.entries.size(); ++i) {
                    if (!(page.entries[i - 1U].key <
                          page.entries[i].key)) {
                        throw std::runtime_error(
                            "internal separators are not strictly ordered");
                    }
                }

                bool have_previous_high = false;
                std::string previous_high;
                const std::size_t children = page.childCount();
                for (std::size_t i = 0; i < children; ++i) {
                    const PageId child_id = page.childAt(i);
                    if (child_id == 0) {
                        throw std::runtime_error(
                            "internal page contains null child");
                    }
                    const PageData child = readPage(child_id);
                    if (!child.has_high) {
                        throw std::runtime_error(
                            "internal child has no high key");
                    }
                    if (i > 0) {
                        const std::string& separator =
                            page.entries[i - 1U].key;
                        const auto minimum = subtreeMin(child_id);
                        if (!minimum.has_value() ||
                            *minimum != separator) {
                            throw std::runtime_error(
                                "parent separator does not match child minimum");
                        }
                        if (!(previous_high < separator)) {
                            throw std::runtime_error(
                                "child high key is not below separator");
                        }
                    }
                    visit(child_id, depth + 1U);
                    previous_high = child.high;
                    have_previous_high = true;
                }
                if (!have_previous_high || !page.has_high ||
                    page.high != previous_high) {
                    throw std::runtime_error("internal high key mismatch");
                }
            };

        visit(meta.root, 1U);
        if (!state.leaf_depth_set || state.leaf_depth != meta.height) {
            throw std::runtime_error("metadata height mismatch");
        }
        if (state.count != meta.count) {
            throw std::runtime_error("entry count mismatch");
        }
        if (state.previous_leaf != 0) {
            const PageData last_leaf = readPage(state.previous_leaf);
            if (last_leaf.right != 0) {
                throw std::runtime_error("last leaf has a right sibling");
            }
        }

        std::set<PageId> free_seen;
        PageId free_page = meta.free_head;
        while (free_page != 0) {
            if (free_page >= meta.next_page ||
                free_page == meta.root ||
                state.visited.find(free_page) != state.visited.end() ||
                !free_seen.insert(free_page).second) {
                throw std::runtime_error("corrupt free page chain");
            }
            PageBuffer buffer{};
            store.readPage(free_page, buffer);
            if (readU32(buffer.data()) != kPageMagic ||
                buffer[6] != static_cast<std::uint8_t>(PageType::Free)) {
                throw std::runtime_error("corrupt free page");
            }
            free_page = readU32(buffer.data() + 40);
        }
    }

    Stats stats() const {
        Stats result;
        result.entries = meta.count;
        result.height = meta.height;
        result.total_pages = meta.next_page;

        std::set<PageId> visited;
        std::function<void(PageId)> visit = [&](PageId id) {
            if (!visited.insert(id).second) {
                throw std::runtime_error("cycle while collecting statistics");
            }
            const PageData page = readPage(id);
            if (page.type == PageType::Leaf) {
                ++result.leaf_pages;
                result.leaf_fill_ratio +=
                    static_cast<double>(pageEncodedSize(page));
                return;
            }
            ++result.internal_pages;
            for (std::size_t i = 0; i < page.childCount(); ++i) {
                visit(page.childAt(i));
            }
        };
        visit(meta.root);
        if (result.leaf_pages != 0) {
            result.leaf_fill_ratio /=
                static_cast<double>(result.leaf_pages) *
                static_cast<double>(kPageSize);
        }

        PageId free_page = meta.free_head;
        while (free_page != 0) {
            ++result.free_pages;
            PageBuffer buffer{};
            store.readPage(free_page, buffer);
            if (readU32(buffer.data()) != kPageMagic ||
                buffer[6] != static_cast<std::uint8_t>(PageType::Free)) {
                throw std::runtime_error("corrupt free page chain");
            }
            free_page = readU32(buffer.data() + 40);
        }
        return result;
    }
};

BPlusTree::BPlusTree(PageStore& store, std::size_t min_fill_bytes)
    : impl_(std::make_unique<Impl>(store, min_fill_bytes)) {}

BPlusTree::~BPlusTree() = default;

BPlusTree::BPlusTree(BPlusTree&&) noexcept = default;

BPlusTree& BPlusTree::operator=(BPlusTree&&) noexcept = default;

bool BPlusTree::insert(std::string_view key, std::string_view value) {
    if (key.size() > kMaxKeySize ||
        key.size() + value.size() > kPageSize - kHeaderSize - kSlotSize) {
        return false;
    }

    std::vector<PathNode> path = impl_->findPath(key);
    PageData leaf = impl_->readPage(path.back().page);
    const auto position = std::lower_bound(
        leaf.entries.begin(), leaf.entries.end(), key,
        [](const Entry& entry, std::string_view value_key) {
            return entry.key < value_key;
        });
    if (position != leaf.entries.end() && position->key == key) {
        return false;
    }

    const std::size_t insert_index = static_cast<std::size_t>(
        position - leaf.entries.begin());
    Entry entry;
    entry.key.assign(key.data(), key.size());
    entry.value.assign(value.data(), value.size());
    if (insert_index > 0 && insert_index < leaf.entries.size()) {
        const std::size_t prefix = pagePrefixLength(leaf);
        if (impl_->tryInsertLeafRaw(
                leaf.id, static_cast<std::uint16_t>(insert_index), entry,
                prefix)) {
            ++impl_->meta.count;
            impl_->flushMeta();
            return true;
        }
    }
    leaf.entries.insert(
        leaf.entries.begin() + static_cast<std::ptrdiff_t>(insert_index),
        std::move(entry));
    impl_->refreshHigh(leaf);

    if (impl_->fits(leaf)) {
        impl_->savePage(leaf);
        if (path.size() > 1U) {
            impl_->refreshAncestors(
                path, static_cast<int>(path.size()) - 2);
        }
    } else {
        const auto promotion = impl_->splitLeaf(leaf);
        impl_->propagateInsert(path, path.size() - 1U, promotion.first,
                               promotion.second);
    }

    ++impl_->meta.count;
    impl_->flushMeta();
    return true;
}

bool BPlusTree::update(std::string_view key, std::string_view value) {
    if (key.size() > kMaxKeySize ||
        key.size() + value.size() > kPageSize - kHeaderSize - kSlotSize) {
        return false;
    }

    const std::vector<PathNode> path = impl_->findPath(key);
    PageData leaf = impl_->readPage(path.back().page);
    const auto position = std::lower_bound(
        leaf.entries.begin(), leaf.entries.end(), key,
        [](const Entry& entry, std::string_view value_key) {
            return entry.key < value_key;
        });
    if (position == leaf.entries.end() || position->key != key) {
        return false;
    }

    const std::size_t index = static_cast<std::size_t>(
        position - leaf.entries.begin());
    if (impl_->tryUpdateLeafRaw(
            leaf.id, static_cast<std::uint16_t>(index), value,
            pagePrefixLength(leaf))) {
        impl_->flushMeta();
        return true;
    }
    const std::string old_value = leaf.entries[index].value;
    leaf.entries[index].value.assign(value.data(), value.size());
    impl_->refreshHigh(leaf);

    if (impl_->fits(leaf)) {
        impl_->savePage(leaf);
        if (path.size() > 1U) {
            impl_->refreshAncestors(
                path, static_cast<int>(path.size()) - 2);
        }
    } else {
        if (leaf.entries.size() <= 1U) {
            leaf.entries[index].value = old_value;
            return false;
        }
        const auto promotion = impl_->splitLeaf(leaf);
        impl_->propagateInsert(path, path.size() - 1U, promotion.first,
                               promotion.second);
    }

    impl_->flushMeta();
    return true;
}

bool BPlusTree::upsert(std::string_view key, std::string_view value) {
    if (key.size() > kMaxKeySize ||
        key.size() + value.size() > kPageSize - kHeaderSize - kSlotSize) {
        return false;
    }

    const std::vector<PathNode> path = impl_->findPath(key);
    PageData leaf = impl_->readPage(path.back().page);
    const auto position = std::lower_bound(
        leaf.entries.begin(), leaf.entries.end(), key,
        [](const Entry& entry, std::string_view value_key) {
            return entry.key < value_key;
        });
    const std::size_t index = static_cast<std::size_t>(
        position - leaf.entries.begin());
    const bool found = position != leaf.entries.end() && position->key == key;

    if (found) {
        if (impl_->tryUpdateLeafRaw(
                leaf.id, static_cast<std::uint16_t>(index), value,
                pagePrefixLength(leaf))) {
            impl_->flushMeta();
            return true;
        }
        const std::string old_value = leaf.entries[index].value;
        leaf.entries[index].value.assign(value.data(), value.size());
        impl_->refreshHigh(leaf);
        if (impl_->fits(leaf)) {
            impl_->savePage(leaf);
            if (path.size() > 1U) {
                impl_->refreshAncestors(
                    path, static_cast<int>(path.size()) - 2);
            }
        } else {
            if (leaf.entries.size() <= 1U) {
                leaf.entries[index].value = old_value;
                return false;
            }
            const auto promotion = impl_->splitLeaf(leaf);
            impl_->propagateInsert(path, path.size() - 1U, promotion.first,
                                   promotion.second);
        }
        impl_->flushMeta();
        return true;
    }

    Entry entry;
    entry.key.assign(key.data(), key.size());
    entry.value.assign(value.data(), value.size());
    if (index > 0 && index < leaf.entries.size()) {
        const std::size_t prefix = pagePrefixLength(leaf);
        if (impl_->tryInsertLeafRaw(
                leaf.id, static_cast<std::uint16_t>(index), entry,
                prefix)) {
            ++impl_->meta.count;
            impl_->flushMeta();
            return true;
        }
    }
    leaf.entries.insert(
        leaf.entries.begin() + static_cast<std::ptrdiff_t>(index),
        std::move(entry));
    impl_->refreshHigh(leaf);
    if (impl_->fits(leaf)) {
        impl_->savePage(leaf);
        if (path.size() > 1U) {
            impl_->refreshAncestors(
                path, static_cast<int>(path.size()) - 2);
        }
    } else {
        const auto promotion = impl_->splitLeaf(leaf);
        impl_->propagateInsert(path, path.size() - 1U, promotion.first,
                               promotion.second);
    }
    ++impl_->meta.count;
    impl_->flushMeta();
    return true;
}

bool BPlusTree::erase(std::string_view key) {
    const std::vector<PathNode> path = impl_->findPath(key);
    PageData leaf = impl_->readPage(path.back().page);
    const auto position = std::lower_bound(
        leaf.entries.begin(), leaf.entries.end(), key,
        [](const Entry& entry, std::string_view value_key) {
            return entry.key < value_key;
        });
    if (position == leaf.entries.end() || position->key != key) {
        return false;
    }

    const std::size_t erase_index = static_cast<std::size_t>(
        position - leaf.entries.begin());
    const bool can_preserve_layout =
        erase_index > 0 && erase_index + 1U < leaf.entries.size();
    leaf.entries.erase(position);
    impl_->refreshHigh(leaf);
    if (path.size() == 1U) {
        if (!impl_->fits(leaf)) {
            if (leaf.entries.size() < 2U) {
                throw std::length_error(
                    "single-entry root overflow after delete");
            }
            const auto promotion = impl_->splitLeaf(leaf);
            impl_->propagateInsert(path, 0, promotion.first,
                                   promotion.second);
        } else {
            if (!can_preserve_layout ||
                !impl_->tryEraseLeafRaw(
                    leaf.id, static_cast<std::uint16_t>(erase_index))) {
                impl_->savePage(leaf);
            }
        }
        if (impl_->meta.count > 0) {
            --impl_->meta.count;
        }
        impl_->flushMeta();
        return true;
    }

    if (!impl_->fits(leaf)) {
        if (leaf.entries.size() < 2U) {
            throw std::length_error("leaf overflow after delete");
        }
        const auto promotion = impl_->splitLeaf(leaf);
        impl_->propagateInsert(path, path.size() - 1U, promotion.first,
                               promotion.second);
        if (impl_->meta.count > 0) {
            --impl_->meta.count;
        }
        impl_->flushMeta();
        return true;
    }

    if (impl_->underfull(leaf)) {
        impl_->savePage(leaf);
        impl_->rebalance(path, path.size() - 1U);
    } else {
        const bool preserved =
            can_preserve_layout &&
            impl_->tryEraseLeafRaw(
                leaf.id, static_cast<std::uint16_t>(erase_index));
        if (!preserved) {
            impl_->savePage(leaf);
            impl_->refreshAncestors(path, static_cast<int>(path.size()) - 2);
        }
    }

    if (impl_->meta.count > 0) {
        --impl_->meta.count;
    }
    impl_->flushMeta();
    return true;
}

std::optional<std::string> BPlusTree::get(std::string_view key) const {
    const std::vector<PathNode> path = impl_->findPath(key);
    const PageData leaf = impl_->readPage(path.back().page);
    const auto position = std::lower_bound(
        leaf.entries.begin(), leaf.entries.end(), key,
        [](const Entry& entry, std::string_view value_key) {
            return entry.key < value_key;
        });
    if (position == leaf.entries.end() || position->key != key) {
        return std::nullopt;
    }
    return position->value;
}

bool BPlusTree::contains(std::string_view key) const {
    return get(key).has_value();
}

std::uint64_t BPlusTree::size() const {
    return impl_->meta.count;
}

bool BPlusTree::empty() const {
    return impl_->meta.count == 0;
}

std::uint32_t BPlusTree::height() const {
    return impl_->meta.height;
}

PageId BPlusTree::rootPage() const {
    return impl_->meta.root;
}

void BPlusTree::clear() {
    impl_->meta.root = 1;
    impl_->meta.next_page = 2;
    impl_->meta.free_head = 0;
    impl_->meta.height = 1;
    impl_->meta.count = 0;
    PageData root;
    root.type = PageType::Leaf;
    root.id = impl_->meta.root;
    impl_->savePage(root);
    impl_->flushMeta();
}

void BPlusTree::sync() {
    impl_->flushMeta();
    impl_->store.sync();
}

bool BPlusTree::verify(std::string* error) const {
    try {
        impl_->verifyOrThrow();
        if (error != nullptr) {
            error->clear();
        }
        return true;
    } catch (const std::exception& exception) {
        if (error != nullptr) {
            *error = exception.what();
        }
        return false;
    } catch (...) {
        if (error != nullptr) {
            *error = "unknown verification failure";
        }
        return false;
    }
}

BPlusTree::Stats BPlusTree::stats() const {
    return impl_->stats();
}

std::pair<std::string, std::string> BPlusTree::entryAt(
    PageId page_id, std::uint16_t slot) const {
    const PageData page = impl_->readPage(page_id);
    if (page.type != PageType::Leaf || slot >= page.entries.size()) {
        throw std::out_of_range("iterator slot is out of range");
    }
    return std::make_pair(page.entries[slot].key, page.entries[slot].value);
}

std::string BPlusTree::keyAt(PageId page_id, std::uint16_t slot) const {
    const PageData page = impl_->readPage(page_id);
    if (page.type != PageType::Leaf || slot >= page.entries.size()) {
        throw std::out_of_range("iterator slot is out of range");
    }
    return page.entries[slot].key;
}

PageId BPlusTree::nextLeaf(PageId page_id, std::uint16_t slot) const {
    const PageData page = impl_->readPage(page_id);
    if (slot + 1U < page.entries.size()) {
        return page_id;
    }
    return page.right;
}

PageId BPlusTree::previousLeaf(PageId page_id, std::uint16_t slot) const {
    const PageData page = impl_->readPage(page_id);
    if (slot > 0) {
        return page_id;
    }
    return page.left;
}

BPlusTree::Iterator BPlusTree::firstIterator() const {
    PageId current = impl_->meta.root;
    for (std::size_t depth = 0; depth < 64; ++depth) {
        const PageData page = impl_->readPage(current);
        if (page.type == PageType::Leaf) {
            if (page.entries.empty()) {
                return end();
            }
            return Iterator(this, current, 0);
        }
        current = page.first_child;
    }
    throw std::runtime_error("tree depth exceeds limit");
}

BPlusTree::Iterator BPlusTree::lastIterator() const {
    PageId current = impl_->meta.root;
    for (std::size_t depth = 0; depth < 64; ++depth) {
        PageData page = impl_->readPage(current);
        if (page.type == PageType::Leaf) {
            if (page.entries.empty()) {
                return end();
            }
            return Iterator(this, current,
                            static_cast<std::uint16_t>(
                                page.entries.size() - 1U));
        }
        current = page.entries.empty()
                      ? page.first_child
                      : page.entries.back().child;
    }
    throw std::runtime_error("tree depth exceeds limit");
}

BPlusTree::Iterator BPlusTree::end() const {
    return Iterator(this, 0, 0);
}

BPlusTree::Iterator BPlusTree::begin() const {
    return lowerBound(std::string_view{});
}

BPlusTree::Iterator BPlusTree::lowerBound(std::string_view key) const {
    const std::vector<PathNode> path = impl_->findPath(key);
    PageId current = path.back().page;
    for (std::size_t depth = 0; depth < 64; ++depth) {
        PageData page = impl_->readPage(current);
        if (page.type != PageType::Leaf) {
            throw std::runtime_error("lower bound did not reach a leaf");
        }
        const auto position = std::lower_bound(
            page.entries.begin(), page.entries.end(), key,
            [](const Entry& entry, std::string_view value_key) {
                return entry.key < value_key;
            });
        if (position != page.entries.end()) {
            return Iterator(
                this, current,
                static_cast<std::uint16_t>(
                    position - page.entries.begin()));
        }
        current = page.right;
        if (current == 0) {
            return end();
        }
    }
    throw std::runtime_error("leaf chain exceeds limit");
}

BPlusTree::Iterator BPlusTree::upperBound(std::string_view key) const {
    const std::vector<PathNode> path = impl_->findPath(key);
    PageId current = path.back().page;
    for (std::size_t depth = 0; depth < 64; ++depth) {
        PageData page = impl_->readPage(current);
        if (page.type != PageType::Leaf) {
            throw std::runtime_error("upper bound did not reach a leaf");
        }
        const auto position = std::upper_bound(
            page.entries.begin(), page.entries.end(), key,
            [](std::string_view value_key, const Entry& entry) {
                return value_key < entry.key;
            });
        if (position != page.entries.end()) {
            return Iterator(
                this, current,
                static_cast<std::uint16_t>(
                    position - page.entries.begin()));
        }
        current = page.right;
        if (current == 0) {
            return end();
        }
    }
    throw std::runtime_error("leaf chain exceeds limit");
}

BPlusTree::Iterator BPlusTree::find(std::string_view key) const {
    const std::vector<PathNode> path = impl_->findPath(key);
    const PageData leaf = impl_->readPage(path.back().page);
    const auto position = std::lower_bound(
        leaf.entries.begin(), leaf.entries.end(), key,
        [](const Entry& entry, std::string_view value_key) {
            return entry.key < value_key;
        });
    if (position == leaf.entries.end() || position->key != key) {
        return end();
    }
    return Iterator(this, path.back().page,
                    static_cast<std::uint16_t>(
                        position - leaf.entries.begin()));
}

BPlusTree::Iterator::Iterator(const BPlusTree* tree, PageId page_id,
                              std::uint16_t slot)
    : tree_(tree), page_id_(page_id), slot_(slot) {}

BPlusTree::Iterator::reference BPlusTree::Iterator::operator*() const {
    if (tree_ == nullptr || page_id_ == 0) {
        throw std::out_of_range("cannot dereference end iterator");
    }
    return tree_->entryAt(page_id_, slot_);
}

BPlusTree::Iterator::pointer BPlusTree::Iterator::operator->() const {
    arrow_cache_ = operator*();
    return &*arrow_cache_;
}

std::string BPlusTree::Iterator::key() const {
    if (tree_ == nullptr || page_id_ == 0) {
        throw std::out_of_range("cannot dereference end iterator");
    }
    return tree_->keyAt(page_id_, slot_);
}

std::string BPlusTree::Iterator::value() const {
    return operator*().second;
}

BPlusTree::Iterator& BPlusTree::Iterator::operator++() {
    if (tree_ == nullptr || page_id_ == 0) {
        return *this;
    }
    const PageData page = tree_->impl_->readPage(page_id_);
    if (static_cast<std::size_t>(slot_ + 1U) < page.entries.size()) {
        slot_ = static_cast<std::uint16_t>(slot_ + 1U);
        return *this;
    }
    PageId next = page.right;
    while (next != 0) {
        const PageData next_page = tree_->impl_->readPage(next);
        if (!next_page.entries.empty()) {
            page_id_ = next;
            slot_ = 0;
            return *this;
        }
        next = next_page.right;
    }
    page_id_ = 0;
    slot_ = 0;
    return *this;
}

BPlusTree::Iterator BPlusTree::Iterator::operator++(int) {
    Iterator copy = *this;
    ++(*this);
    return copy;
}

BPlusTree::Iterator& BPlusTree::Iterator::operator--() {
    if (tree_ == nullptr) {
        return *this;
    }
    if (page_id_ == 0) {
        *this = tree_->lastIterator();
        return *this;
    }
    if (slot_ > 0) {
        --slot_;
        return *this;
    }
    PageId previous = tree_->impl_->readPage(page_id_).left;
    while (previous != 0) {
        const PageData page = tree_->impl_->readPage(previous);
        if (!page.entries.empty()) {
            page_id_ = previous;
            slot_ = static_cast<std::uint16_t>(page.entries.size() - 1U);
            return *this;
        }
        previous = page.left;
    }
    page_id_ = 0;
    slot_ = 0;
    return *this;
}

BPlusTree::Iterator BPlusTree::Iterator::operator--(int) {
    Iterator copy = *this;
    --(*this);
    return copy;
}

BPlusTree::ReverseIterator::ReverseIterator(Iterator base)
    : base_(std::move(base)) {}

BPlusTree::ReverseIterator::reference
BPlusTree::ReverseIterator::operator*() const {
    cache_ = *base_;
    return *cache_;
}

BPlusTree::ReverseIterator::pointer
BPlusTree::ReverseIterator::operator->() const {
    return &operator*();
}

std::string BPlusTree::ReverseIterator::key() const {
    return base_.key();
}

std::string BPlusTree::ReverseIterator::value() const {
    return base_.value();
}

BPlusTree::ReverseIterator& BPlusTree::ReverseIterator::operator++() {
    if (base_.page_id_ != 0) {
        --base_;
    }
    return *this;
}

BPlusTree::ReverseIterator BPlusTree::ReverseIterator::operator++(int) {
    ReverseIterator copy = *this;
    ++(*this);
    return copy;
}

BPlusTree::ReverseIterator& BPlusTree::ReverseIterator::operator--() {
    if (base_.tree_ == nullptr) {
        return *this;
    }
    if (base_.page_id_ == 0) {
        base_ = base_.tree_->lastIterator();
    } else {
        ++base_;
    }
    return *this;
}

BPlusTree::ReverseIterator BPlusTree::ReverseIterator::operator--(int) {
    ReverseIterator copy = *this;
    --(*this);
    return copy;
}

BPlusTree::reverse_iterator BPlusTree::rbegin() const {
    return ReverseIterator(lastIterator());
}

BPlusTree::reverse_iterator BPlusTree::rend() const {
    return ReverseIterator(end());
}

}  // namespace btree
