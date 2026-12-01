#include "cowbtree/page_format.hpp"

#include <cstring>
#include <limits>

#include "cowbtree/crc32c.hpp"
#include "cowbtree/errors.hpp"

namespace cowbtree {

std::vector<uint32_t> Node::child_ids() const {
    if (is_internal()) {
        return children;
    }
    return {};
}

uint16_t read_u16(const uint8_t* page, std::size_t offset) noexcept {
    return static_cast<uint16_t>(static_cast<uint16_t>(page[offset]) |
                                  (static_cast<uint16_t>(page[offset + 1]) << 8));
}

uint32_t read_u32(const uint8_t* page, std::size_t offset) noexcept {
    return static_cast<uint32_t>(page[offset]) |
           (static_cast<uint32_t>(page[offset + 1]) << 8) |
           (static_cast<uint32_t>(page[offset + 2]) << 16) |
           (static_cast<uint32_t>(page[offset + 3]) << 24);
}

uint64_t read_u64(const uint8_t* page, std::size_t offset) noexcept {
    uint64_t value = 0;
    for (unsigned byte = 0; byte < 8U; ++byte) {
        value |= static_cast<uint64_t>(page[offset + byte]) << (8U * byte);
    }
    return value;
}

void write_u16(uint8_t* page, std::size_t offset, uint16_t value) noexcept {
    page[offset] = static_cast<uint8_t>(value & 0xFFU);
    page[offset + 1] = static_cast<uint8_t>((value >> 8) & 0xFFU);
}

void write_u32(uint8_t* page, std::size_t offset, uint32_t value) noexcept {
    page[offset] = static_cast<uint8_t>(value & 0xFFU);
    page[offset + 1] = static_cast<uint8_t>((value >> 8) & 0xFFU);
    page[offset + 2] = static_cast<uint8_t>((value >> 16) & 0xFFU);
    page[offset + 3] = static_cast<uint8_t>((value >> 24) & 0xFFU);
}

void write_u64(uint8_t* page, std::size_t offset, uint64_t value) noexcept {
    for (unsigned byte = 0; byte < 8U; ++byte) {
        page[offset + byte] =
            static_cast<uint8_t>((value >> (8U * byte)) & 0xFFU);
    }
}

uint32_t compute_page_crc32c(const uint8_t* page) noexcept {
    Crc32c crc;
    crc.update(page, OFF_CRC32C);
    crc.update(page + OFF_PAGE_TYPE, PAGE_SIZE - OFF_PAGE_TYPE);
    return crc.finalize();
}

namespace {

uint32_t checked_count(std::size_t count, uint32_t maximum, const char* what) {
    if (count > maximum) {
        throw PageFormatError(std::string("page node has too many ") + what);
    }
    return static_cast<uint32_t>(count);
}

void validate_node(const Node& node) {
    if (node.type != PAGE_TYPE_LEAF && node.type != PAGE_TYPE_INTERNAL) {
        throw PageFormatError("invalid node type");
    }
    if (node.is_leaf()) {
        if (node.keys.size() != node.values.size()) {
            throw PageFormatError("leaf key/value count mismatch");
        }
        checked_count(node.keys.size(), MAX_LEAF_KEYS, "leaf keys");
    } else {
        if (node.values.empty() == false) {
            throw PageFormatError("internal node cannot contain values");
        }
        if (node.children.size() != node.keys.size() + 1U) {
            throw PageFormatError("internal child/key count mismatch");
        }
        checked_count(node.keys.size(), MAX_INTERNAL_KEYS, "internal keys");
    }
}

}  // namespace

void encode_node(uint8_t* page, uint32_t page_id, uint64_t generation,
                 const Node& node) {
    validate_node(node);

    std::memset(page, 0, PAGE_SIZE);
    write_u32(page, OFF_PAGE_MAGIC, PAGE_MAGIC);
    write_u32(page, OFF_PAGE_ID, page_id);
    write_u64(page, OFF_TXN_GENERATION, generation);
    write_u32(page, OFF_CRC32C, 0);
    write_u16(page, OFF_PAGE_TYPE, node.type);
    write_u16(page, OFF_PAGE_FLAGS, 0);
    write_u32(page, OFF_KEY_COUNT,
              static_cast<uint32_t>(node.keys.size()));

    const uint32_t link =
        node.is_internal() && !node.children.empty() ? node.children.front()
                                                     : INVALID_PAGE;
    write_u32(page, OFF_PAGE_LINK, link);

    if (node.is_leaf()) {
        for (uint32_t index = 0; index < node.keys.size(); ++index) {
            const std::size_t record = OFF_BODY + static_cast<std::size_t>(index) *
                                                    LEAF_RECORD_SIZE;
            write_u64(page, record, node.keys[index]);
            write_u64(page, record + 8, node.values[index]);
        }
    } else {
        for (uint32_t index = 0; index < node.keys.size(); ++index) {
            const std::size_t record = OFF_BODY +
                                       static_cast<std::size_t>(index) *
                                           INTERNAL_RECORD_SIZE;
            write_u64(page, record, node.keys[index]);
            write_u32(page, record + 8, node.children[index + 1U]);
            write_u32(page, record + 12, 0);
        }
    }

    write_u32(page, OFF_CRC32C, compute_page_crc32c(page));
}

Node decode_node(const uint8_t* page, uint32_t expected_page_id,
                 uint64_t* generation) {
    if (read_u32(page, OFF_PAGE_MAGIC) != PAGE_MAGIC) {
        throw PageFormatError("bad page magic");
    }
    const uint32_t page_id = read_u32(page, OFF_PAGE_ID);
    if (page_id != expected_page_id) {
        throw PageFormatError("page id mismatch");
    }
    const uint32_t stored_crc = read_u32(page, OFF_CRC32C);
    const uint32_t actual_crc = compute_page_crc32c(page);
    if (stored_crc != actual_crc) {
        throw PageFormatError("CRC32C mismatch");
    }

    if (generation != nullptr) {
        *generation = read_u64(page, OFF_TXN_GENERATION);
    }

    Node node;
    node.type = read_u16(page, OFF_PAGE_TYPE);
    const uint32_t key_count = read_u32(page, OFF_KEY_COUNT);

    if (node.type == PAGE_TYPE_LEAF) {
        if (key_count > MAX_LEAF_KEYS) {
            throw PageFormatError("leaf key count exceeds page capacity");
        }
        node.keys.reserve(key_count);
        node.values.reserve(key_count);
        for (uint32_t index = 0; index < key_count; ++index) {
            const std::size_t record = OFF_BODY + static_cast<std::size_t>(index) *
                                                    LEAF_RECORD_SIZE;
            node.keys.push_back(read_u64(page, record));
            node.values.push_back(read_u64(page, record + 8));
        }
    } else if (node.type == PAGE_TYPE_INTERNAL) {
        if (key_count > MAX_INTERNAL_KEYS) {
            throw PageFormatError("internal key count exceeds page capacity");
        }
        node.keys.reserve(key_count);
        node.children.reserve(key_count + 1U);
        node.children.push_back(read_u32(page, OFF_PAGE_LINK));
        for (uint32_t index = 0; index < key_count; ++index) {
            const std::size_t record = OFF_BODY +
                                       static_cast<std::size_t>(index) *
                                           INTERNAL_RECORD_SIZE;
            node.keys.push_back(read_u64(page, record));
            node.children.push_back(read_u32(page, record + 8));
        }
    } else {
        throw PageFormatError("unknown page type");
    }

    return node;
}

bool page_has_generation(const uint8_t* page, uint32_t expected_page_id,
                         uint64_t generation) noexcept {
    return read_u32(page, OFF_PAGE_MAGIC) == PAGE_MAGIC &&
           read_u32(page, OFF_PAGE_ID) == expected_page_id &&
           read_u64(page, OFF_TXN_GENERATION) == generation;
}

}  // namespace cowbtree
