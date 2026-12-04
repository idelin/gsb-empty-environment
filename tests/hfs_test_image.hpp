#ifndef HFS_GUARD_TEST_IMAGE_HPP
#define HFS_GUARD_TEST_IMAGE_HPP

#include <cstddef>
#include <cstdint>
#include <map>
#include <string>
#include <vector>

namespace hfs_test {

struct RecordRef {
    std::size_t record_offset = 0;
    std::size_t key_size = 0;
    std::size_t data_offset = 0;
    std::size_t record_size = 0;
    std::uint32_t node = 0;
    std::uint16_t record = 0;
};

struct TestImage {
    std::vector<std::uint8_t> bytes;
    std::size_t primary_header = 0;
    std::size_t alternate_header = 0;
    std::map<std::string, RecordRef> catalog_records;
    std::map<std::string, RecordRef> extent_records;

    void set16(std::size_t offset, std::uint16_t value);
    void set32(std::size_t offset, std::uint32_t value);
    std::uint16_t get16(std::size_t offset) const;
    std::uint32_t get32(std::size_t offset) const;

    std::size_t catalog_node(std::uint32_t node) const;
    std::size_t extents_node(std::uint32_t node) const;
    std::size_t catalog_offset_entry(std::uint32_t node,
                                     std::uint16_t record) const;
    std::size_t extents_offset_entry(std::uint32_t node,
                                     std::uint16_t record) const;
    std::size_t catalog_extent(const std::string& record_name,
                               std::uint16_t extent_index,
                               bool resource = false) const;
    std::size_t extents_extent(const std::string& record_name,
                               std::uint16_t extent_index) const;
};

TestImage make_normal_image(bool hfsx = false);

} // namespace hfs_test

#endif
