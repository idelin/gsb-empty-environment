#pragma once

#include <cstddef>
#include <cstdint>
#include <vector>

namespace cowbtree {

inline constexpr uint32_t PAGE_SIZE = 4096U;
inline constexpr uint32_t PAGE_HEADER_SIZE = 32U;
inline constexpr uint32_t PAGE_MAGIC = 0x434F5731U;
inline constexpr uint32_t INVALID_PAGE = 0xFFFFFFFFU;

inline constexpr uint16_t PAGE_TYPE_FREE = 0U;
inline constexpr uint16_t PAGE_TYPE_LEAF = 1U;
inline constexpr uint16_t PAGE_TYPE_INTERNAL = 2U;

inline constexpr uint32_t LEAF_RECORD_SIZE = 16U;
inline constexpr uint32_t INTERNAL_RECORD_SIZE = 16U;
inline constexpr uint32_t MAX_LEAF_KEYS =
    (PAGE_SIZE - PAGE_HEADER_SIZE) / LEAF_RECORD_SIZE;
inline constexpr uint32_t MAX_INTERNAL_KEYS =
    (PAGE_SIZE - PAGE_HEADER_SIZE) / INTERNAL_RECORD_SIZE;
inline constexpr uint32_t MIN_LEAF_KEYS = MAX_LEAF_KEYS / 2U;
inline constexpr uint32_t MIN_INTERNAL_KEYS = MAX_INTERNAL_KEYS / 2U;

inline constexpr std::size_t OFF_PAGE_MAGIC = 0;
inline constexpr std::size_t OFF_PAGE_ID = 4;
inline constexpr std::size_t OFF_TXN_GENERATION = 8;
inline constexpr std::size_t OFF_CRC32C = 16;
inline constexpr std::size_t OFF_PAGE_TYPE = 20;
inline constexpr std::size_t OFF_PAGE_FLAGS = 22;
inline constexpr std::size_t OFF_KEY_COUNT = 24;
inline constexpr std::size_t OFF_PAGE_LINK = 28;
inline constexpr std::size_t OFF_BODY = PAGE_HEADER_SIZE;

struct Node {
    uint16_t type = PAGE_TYPE_LEAF;
    std::vector<uint64_t> keys;
    std::vector<uint64_t> values;
    std::vector<uint32_t> children;

    bool is_leaf() const noexcept { return type == PAGE_TYPE_LEAF; }
    bool is_internal() const noexcept { return type == PAGE_TYPE_INTERNAL; }

    std::vector<uint32_t> child_ids() const;
};

uint16_t read_u16(const uint8_t* page, std::size_t offset) noexcept;
uint32_t read_u32(const uint8_t* page, std::size_t offset) noexcept;
uint64_t read_u64(const uint8_t* page, std::size_t offset) noexcept;
void write_u16(uint8_t* page, std::size_t offset, uint16_t value) noexcept;
void write_u32(uint8_t* page, std::size_t offset, uint32_t value) noexcept;
void write_u64(uint8_t* page, std::size_t offset, uint64_t value) noexcept;

uint32_t compute_page_crc32c(const uint8_t* page) noexcept;
void encode_node(uint8_t* page, uint32_t page_id, uint64_t generation, const Node& node);
Node decode_node(const uint8_t* page, uint32_t expected_page_id,
                 uint64_t* generation = nullptr);
bool page_has_generation(const uint8_t* page, uint32_t expected_page_id,
                         uint64_t generation) noexcept;

}  // namespace cowbtree
