#include "hfs_test_image.hpp"

#include <algorithm>
#include <cstdlib>
#include <stdexcept>
#include <utility>

namespace hfs_test {
namespace {

constexpr std::uint32_t kBlockSize = 512;
constexpr std::uint32_t kTotalBlocks = 128;
constexpr std::uint32_t kExtentsStartBlock = 10;
constexpr std::uint32_t kExtentsBlocks = 4;
constexpr std::uint32_t kCatalogStartBlock = 20;
constexpr std::uint32_t kCatalogBlocks = 32;
constexpr std::size_t kExtentsNodeSize = 512;
constexpr std::size_t kCatalogNodeSize = 4096;

void put16(std::vector<std::uint8_t>& data, std::size_t offset,
           std::uint16_t value) {
    data.at(offset + 0) = static_cast<std::uint8_t>(value >> 8U);
    data.at(offset + 1) = static_cast<std::uint8_t>(value);
}

void put32(std::vector<std::uint8_t>& data, std::size_t offset,
           std::uint32_t value) {
    data.at(offset + 0) = static_cast<std::uint8_t>(value >> 24U);
    data.at(offset + 1) = static_cast<std::uint8_t>(value >> 16U);
    data.at(offset + 2) = static_cast<std::uint8_t>(value >> 8U);
    data.at(offset + 3) = static_cast<std::uint8_t>(value);
}

void put64(std::vector<std::uint8_t>& data, std::size_t offset,
           std::uint64_t value) {
    put32(data, offset, static_cast<std::uint32_t>(value >> 32U));
    put32(data, offset + 4, static_cast<std::uint32_t>(value));
}

struct NodeBuild {
    std::vector<std::uint8_t> data;
    std::vector<std::uint16_t> starts;
    std::uint32_t next = 14;

    explicit NodeBuild(std::size_t size) : data(size, 0) {}

    std::uint16_t append(const std::vector<std::uint8_t>& record) {
        if (next + record.size() > data.size()) {
            throw std::runtime_error("test B-tree node overflow");
        }
        starts.push_back(static_cast<std::uint16_t>(next));
        std::copy(record.begin(), record.end(),
                  data.begin() + static_cast<std::ptrdiff_t>(next));
        next += static_cast<std::uint32_t>(record.size());
        return static_cast<std::uint16_t>(starts.size() - 1);
    }

    std::vector<std::uint8_t> finish(std::uint32_t f_link,
                                     std::uint32_t b_link,
                                     std::uint8_t kind,
                                     std::uint8_t height) {
        const std::uint16_t count =
            static_cast<std::uint16_t>(starts.size());
        const std::uint32_t table_start =
            static_cast<std::uint32_t>(data.size()) -
            static_cast<std::uint32_t>(count + 1U) * 2U;
        if (next > table_start) {
            throw std::runtime_error("test B-tree offset table overlaps data");
        }
        put32(data, 0, f_link);
        put32(data, 4, b_link);
        data[8] = kind;
        data[9] = height;
        put16(data, 10, count);
        put16(data, 12, 0);
        for (std::uint16_t i = 0; i < count; ++i) {
            put16(data, data.size() - static_cast<std::size_t>(i + 1U) * 2U,
                  starts[i]);
        }
        put16(data, table_start, static_cast<std::uint16_t>(next));
        return data;
    }
};

std::vector<std::uint8_t> catalog_key(std::uint32_t parent,
                                      const std::string& name) {
    const std::uint16_t chars = static_cast<std::uint16_t>(name.size());
    std::vector<std::uint8_t> key(8 + name.size() * 2, 0);
    put16(key, 0, static_cast<std::uint16_t>(6 + name.size() * 2));
    put32(key, 2, parent);
    put16(key, 6, chars);
    for (std::size_t i = 0; i < name.size(); ++i) {
        put16(key, 8 + i * 2, static_cast<std::uint16_t>(name[i]));
    }
    return key;
}

std::vector<std::uint8_t> extents_key(std::uint32_t file_id,
                                      std::uint8_t fork_type,
                                      std::uint32_t start_block) {
    std::vector<std::uint8_t> key(12, 0);
    put16(key, 0, 10);
    key[2] = fork_type;
    key[3] = 0;
    put32(key, 4, file_id);
    put32(key, 8, start_block);
    return key;
}

void write_fork(std::vector<std::uint8_t>& record, std::size_t offset,
                std::uint64_t logical_size, std::uint32_t total_blocks,
                const std::vector<std::pair<std::uint32_t, std::uint32_t>>&
                    extents) {
    put64(record, offset, logical_size);
    put32(record, offset + 8, 4096);
    put32(record, offset + 12, total_blocks);
    for (std::size_t i = 0; i < 8; ++i) {
        std::uint32_t start = 0;
        std::uint32_t count = 0;
        if (i < extents.size()) {
            start = extents[i].first;
            count = extents[i].second;
        }
        put32(record, offset + 16 + i * 8, start);
        put32(record, offset + 20 + i * 8, count);
    }
}

std::vector<std::uint8_t> folder_record(std::uint32_t id,
                                        std::uint16_t flags,
                                        std::uint32_t valence) {
    std::vector<std::uint8_t> record(88, 0);
    put16(record, 0, 1);
    put16(record, 2, flags);
    put32(record, 4, valence);
    put32(record, 8, id);
    put32(record, 28, 1);
    put32(record, 84, 0);
    return record;
}

std::vector<std::uint8_t> file_record(
    std::uint32_t id, std::uint16_t flags, std::uint32_t bsd_special,
    std::uint32_t fd_type, std::uint32_t fd_creator,
    std::uint64_t data_logical, std::uint32_t data_total_blocks,
    const std::vector<std::pair<std::uint32_t, std::uint32_t>>& data_extents,
    std::uint64_t resource_logical = 0,
    std::uint32_t resource_total_blocks = 0,
    const std::vector<std::pair<std::uint32_t, std::uint32_t>>&
        resource_extents = {}) {
    std::vector<std::uint8_t> record(248, 0);
    put16(record, 0, 2);
    put16(record, 2, flags);
    put32(record, 8, id);
    put32(record, 44, bsd_special);
    put32(record, 48, fd_type);
    put32(record, 52, fd_creator);
    write_fork(record, 88, data_logical, data_total_blocks, data_extents);
    write_fork(record, 168, resource_logical, resource_total_blocks,
               resource_extents);
    return record;
}

std::vector<std::uint8_t> thread_record(std::uint16_t type,
                                        std::uint32_t parent,
                                        const std::string& name) {
    std::vector<std::uint8_t> record(10 + name.size() * 2, 0);
    put16(record, 0, type);
    put32(record, 4, parent);
    put16(record, 8, static_cast<std::uint16_t>(name.size()));
    for (std::size_t i = 0; i < name.size(); ++i) {
        put16(record, 10 + i * 2, static_cast<std::uint16_t>(name[i]));
    }
    return record;
}

std::vector<std::uint8_t> extent_data(
    const std::vector<std::pair<std::uint32_t, std::uint32_t>>& extents) {
    std::vector<std::uint8_t> data(64, 0);
    for (std::size_t i = 0; i < extents.size() && i < 8; ++i) {
        put32(data, i * 8, extents[i].first);
        put32(data, i * 8 + 4, extents[i].second);
    }
    return data;
}

std::vector<std::uint8_t> make_header_node(
    std::size_t node_size, std::uint16_t depth, std::uint32_t root,
    std::uint32_t leaf_records, std::uint32_t first_leaf,
    std::uint32_t last_leaf, std::uint32_t total_nodes,
    std::uint32_t free_nodes, std::uint16_t max_key_length) {
    NodeBuild build(node_size);
    std::vector<std::uint8_t> header(106, 0);
    put16(header, 0, depth);
    put32(header, 2, root);
    put32(header, 6, leaf_records);
    put32(header, 10, first_leaf);
    put32(header, 14, last_leaf);
    put16(header, 18, static_cast<std::uint16_t>(node_size));
    put16(header, 20, max_key_length);
    put32(header, 22, total_nodes);
    put32(header, 26, free_nodes);
    put32(header, 38, 2);
    header[37] = 0xBC;
    build.append(header);
    build.append(std::vector<std::uint8_t>(128, 0));
    build.append(std::vector<std::uint8_t>(64, 0));
    return build.finish(0, 0, 1, 0);
}

std::vector<std::uint8_t> index_record(
    const std::vector<std::uint8_t>& key, std::uint32_t child) {
    std::vector<std::uint8_t> record = key;
    record.resize(record.size() + 4, 0);
    put32(record, record.size() - 4, child);
    return record;
}

std::vector<std::uint8_t> append_record(
    const std::vector<std::uint8_t>& key,
    const std::vector<std::uint8_t>& data) {
    std::vector<std::uint8_t> record = key;
    record.insert(record.end(), data.begin(), data.end());
    return record;
}

void write_volume_fork(std::vector<std::uint8_t>& header, std::size_t offset,
                       std::uint64_t logical_size, std::uint32_t total_blocks,
                       std::uint32_t start_block, std::uint32_t blocks) {
    write_fork(header, offset, logical_size, total_blocks,
               {{start_block, blocks}});
}

} // namespace

void TestImage::set16(std::size_t offset, std::uint16_t value) {
    put16(bytes, offset, value);
}

void TestImage::set32(std::size_t offset, std::uint32_t value) {
    put32(bytes, offset, value);
}

std::uint16_t TestImage::get16(std::size_t offset) const {
    return static_cast<std::uint16_t>(
        (static_cast<std::uint16_t>(bytes.at(offset)) << 8U) |
        static_cast<std::uint16_t>(bytes.at(offset + 1)));
}

std::uint32_t TestImage::get32(std::size_t offset) const {
    return (static_cast<std::uint32_t>(bytes.at(offset)) << 24U) |
           (static_cast<std::uint32_t>(bytes.at(offset + 1)) << 16U) |
           (static_cast<std::uint32_t>(bytes.at(offset + 2)) << 8U) |
           static_cast<std::uint32_t>(bytes.at(offset + 3));
}

std::size_t TestImage::catalog_node(std::uint32_t node) const {
    return static_cast<std::size_t>(kCatalogStartBlock) * kBlockSize +
           static_cast<std::size_t>(node) * kCatalogNodeSize;
}

std::size_t TestImage::extents_node(std::uint32_t node) const {
    return static_cast<std::size_t>(kExtentsStartBlock) * kBlockSize +
           static_cast<std::size_t>(node) * kExtentsNodeSize;
}

std::size_t TestImage::catalog_offset_entry(std::uint32_t node,
                                            std::uint16_t record) const {
    return catalog_node(node) + kCatalogNodeSize -
           static_cast<std::size_t>(record + 1U) * 2U;
}

std::size_t TestImage::extents_offset_entry(std::uint32_t node,
                                            std::uint16_t record) const {
    return extents_node(node) + kExtentsNodeSize -
           static_cast<std::size_t>(record + 1U) * 2U;
}

std::size_t TestImage::catalog_extent(const std::string& record_name,
                                      std::uint16_t extent_index,
                                      bool resource) const {
    const RecordRef& reference = catalog_records.at(record_name);
    return reference.data_offset + (resource ? 168U : 88U) + 16U +
           static_cast<std::size_t>(extent_index) * 8U;
}

std::size_t TestImage::extents_extent(const std::string& record_name,
                                      std::uint16_t extent_index) const {
    const RecordRef& reference = extent_records.at(record_name);
    return reference.data_offset + static_cast<std::size_t>(extent_index) * 8U;
}

TestImage make_normal_image(bool hfsx) {
    TestImage image;
    image.bytes.assign(
        static_cast<std::size_t>(kBlockSize) * kTotalBlocks, 0);

    const std::vector<std::uint8_t> extents_header = make_header_node(
        kExtentsNodeSize, 2, 1, 2, 2, 3, kExtentsBlocks, 0, 10);
    NodeBuild extents_index(kExtentsNodeSize);
    extents_index.append(
        index_record(extents_key(17, 0, 1), 2));
    extents_index.append(
        index_record(extents_key(18, 0, 0), 3));
    const std::vector<std::uint8_t> extents_index_node =
        extents_index.finish(0, 0, 0, 2);

    NodeBuild extents_leaf_two(kExtentsNodeSize);
    const std::vector<std::uint8_t> extent_record_17 =
        append_record(extents_key(17, 0, 1), extent_data({{70, 1}}));
    extents_leaf_two.append(extent_record_17);
    const std::vector<std::uint8_t> extents_leaf_two_node =
        extents_leaf_two.finish(3, 0, 0xFF, 1);

    NodeBuild extents_leaf_three(kExtentsNodeSize);
    const std::vector<std::uint8_t> extent_record_18 =
        append_record(extents_key(18, 0, 0), extent_data({{75, 1}}));
    extents_leaf_three.append(extent_record_18);
    const std::vector<std::uint8_t> extents_leaf_three_node =
        extents_leaf_three.finish(0, 2, 0xFF, 1);

    NodeBuild catalog_leaf_two(kCatalogNodeSize);
    auto add_catalog_record =
        [&](NodeBuild& node, std::uint32_t node_number,
            const std::string& tag, std::uint32_t parent,
            const std::vector<std::uint8_t>& data) {
            std::string file_name = tag;
            const std::size_t suffix = file_name.find("_thread");
            if (suffix != std::string::npos) {
                file_name.erase(suffix);
            }
            const std::vector<std::uint8_t> key =
                catalog_key(parent, file_name);
            const std::uint16_t index = node.append(append_record(key, data));
            RecordRef reference;
            reference.key_size = key.size();
            reference.data_offset = key.size();
            reference.record_size = key.size() + data.size();
            reference.node = node_number;
            reference.record = index;
            image.catalog_records[tag] = reference;
        };

    add_catalog_record(
        catalog_leaf_two, 2, "root",
        1,
        folder_record(2, 0x0010, 99));
    add_catalog_record(
        catalog_leaf_two, 2, "root_thread",
        2,
        thread_record(3, 1, "root"));
    add_catalog_record(
        catalog_leaf_two, 2, "file16",
        2,
        file_record(16, 0, 0, 0, 0, 512, 1, {{60, 1}}));
    add_catalog_record(
        catalog_leaf_two, 2, "file16_thread",
        16,
        thread_record(4, 2, "file16"));
    add_catalog_record(
        catalog_leaf_two, 2, "file17",
        2,
        file_record(17, 0, 0, 0, 0, 1024, 2, {{62, 1}}));
    add_catalog_record(
        catalog_leaf_two, 2, "file17_thread",
        17,
        thread_record(4, 2, "file17"));
    add_catalog_record(
        catalog_leaf_two, 2, "folder18",
        2,
        folder_record(18, 0x0010, 2));
    add_catalog_record(
        catalog_leaf_two, 2, "folder18_thread",
        18,
        thread_record(3, 2, "folder18"));

    NodeBuild catalog_leaf_three(kCatalogNodeSize);
    auto add_leaf_three =
        [&](const std::string& tag, std::uint32_t parent,
            const std::vector<std::uint8_t>& data) {
            std::string file_name = tag;
            const std::size_t suffix = file_name.find("_thread");
            if (suffix != std::string::npos) {
                file_name.erase(suffix);
            }
            const std::vector<std::uint8_t> key =
                catalog_key(parent, file_name);
            const std::uint16_t index =
                catalog_leaf_three.append(append_record(key, data));
            RecordRef reference;
            reference.key_size = key.size();
            reference.data_offset = key.size();
            reference.record_size = key.size() + data.size();
            reference.node = 3;
            reference.record = index;
            image.catalog_records[tag] = reference;
        };
    add_leaf_three("folder25", 18, folder_record(25, 0x0010, 1));
    add_leaf_three("folder25_thread", 25,
                   thread_record(3, 18, "folder25"));
    add_leaf_three("folder26", 2, folder_record(26, 0x0010, 0));
    add_leaf_three("folder26_thread", 26,
                   thread_record(3, 2, "folder26"));
    add_leaf_three(
        "file19",
        18,
        file_record(19, 0, 0, 0, 0, 512, 1, {{64, 1}}));
    add_leaf_three("file19_thread", 19,
                   thread_record(4, 18, "file19"));
    add_leaf_three(
        "file20",
        2,
        file_record(20, 0x0020, 21, 0x686C6E6B, 0x6866732B, 0, 0,
                    {}));
    add_leaf_three("file20_thread", 20,
                   thread_record(4, 2, "file20"));
    add_leaf_three(
        "file22",
        2,
        file_record(22, 0x0020, 21, 0x686C6E6B, 0x6866732B, 0, 0,
                    {}));
    add_leaf_three("file22_thread", 22,
                   thread_record(4, 2, "file22"));
    add_leaf_three(
        "iNode21",
        2,
        file_record(21, 0x0020, 1, 0x686C6E6B, 0x6866732B, 0, 0,
                    {}));
    add_leaf_three("iNode21_thread", 21,
                   thread_record(4, 2, "iNode21"));

    NodeBuild catalog_index(kCatalogNodeSize);
    catalog_index.append(
        index_record(catalog_key(1, "root"), 2));
    catalog_index.append(
        index_record(catalog_key(18, "folder25"), 3));
    const std::vector<std::uint8_t> catalog_index_node =
        catalog_index.finish(0, 0, 0, 2);
    const std::vector<std::uint8_t> catalog_leaf_two_node =
        catalog_leaf_two.finish(3, 0, 0xFF, 1);
    const std::vector<std::uint8_t> catalog_leaf_three_node =
        catalog_leaf_three.finish(0, 2, 0xFF, 1);
    const std::vector<std::uint8_t> catalog_header = make_header_node(
        kCatalogNodeSize, 2, 1, 20, 2, 3, 4, 0, 516);

    auto place = [&](std::size_t offset,
                     const std::vector<std::uint8_t>& node) {
        std::copy(node.begin(), node.end(),
                  image.bytes.begin() + static_cast<std::ptrdiff_t>(offset));
    };
    place(image.extents_node(0), extents_header);
    place(image.extents_node(1), extents_index_node);
    place(image.extents_node(2), extents_leaf_two_node);
    place(image.extents_node(3), extents_leaf_three_node);
    place(image.catalog_node(0), catalog_header);
    place(image.catalog_node(1), catalog_index_node);
    place(image.catalog_node(2), catalog_leaf_two_node);
    place(image.catalog_node(3), catalog_leaf_three_node);

    image.extent_records["file17"] = RecordRef{
        image.extents_node(2) + 14, 12, image.extents_node(2) + 14 + 12,
        76, 2, 0};
    image.extent_records["file18"] = RecordRef{
        image.extents_node(3) + 14, 12, image.extents_node(3) + 14 + 12,
        76, 3, 0};

    for (auto& entry : image.catalog_records) {
        RecordRef& reference = entry.second;
        const std::size_t node_start = image.catalog_node(reference.node);
        const std::uint16_t record_offset =
            image.get16(node_start + kCatalogNodeSize -
                        static_cast<std::size_t>(reference.record + 1U) * 2U);
        reference.record_offset = node_start + record_offset;
        reference.data_offset = reference.record_offset + reference.key_size;
    }
    for (auto& entry : image.extent_records) {
        RecordRef& reference = entry.second;
        reference.record_offset =
            image.extents_node(reference.node) + 14;
        reference.data_offset = reference.record_offset + 12;
    }

    image.primary_header = 1024;
    image.alternate_header =
        static_cast<std::size_t>(kBlockSize) * kTotalBlocks - 1024;
    std::vector<std::uint8_t> header(512, 0);
    put16(header, 0, hfsx ? 0x4858 : 0x482B);
    put16(header, 2, hfsx ? 5 : 4);
    put32(header, 4, 0x100);
    put32(header, 32, 5);
    put32(header, 36, 3);
    put32(header, 40, kBlockSize);
    put32(header, 44, kTotalBlocks);
    put32(header, 48, 32);
    put32(header, 64, 100);
    write_volume_fork(header, 112, 0, 0, 0, 0);
    write_volume_fork(header, 192,
                      static_cast<std::uint64_t>(kExtentsBlocks) *
                          kExtentsNodeSize,
                      kExtentsBlocks, kExtentsStartBlock, kExtentsBlocks);
    write_volume_fork(header, 272,
                      static_cast<std::uint64_t>(kCatalogBlocks) * kBlockSize,
                      kCatalogBlocks, kCatalogStartBlock, kCatalogBlocks);
    write_volume_fork(header, 352, 0, 0, 0, 0);
    write_volume_fork(header, 432, 0, 0, 0, 0);
    std::copy(header.begin(), header.end(),
              image.bytes.begin() +
                  static_cast<std::ptrdiff_t>(image.primary_header));
    std::copy(header.begin(), header.end(),
              image.bytes.begin() +
                  static_cast<std::ptrdiff_t>(image.alternate_header));
    return image;
}

} // namespace hfs_test
