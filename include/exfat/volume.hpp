#pragma once

#include <cstdint>
#include <memory>
#include <string>
#include <vector>

#include "exfat/allocator.hpp"
#include "exfat/bitmap.hpp"
#include "exfat/device.hpp"
#include "exfat/directory.hpp"
#include "exfat/fat.hpp"
#include "exfat/upcase.hpp"

namespace exfat {

class ExFatVolume {
public:
    struct FileInfo {
        std::u16string name;
        std::uint16_t attributes = 0u;
        std::uint64_t data_length = 0u;
        std::uint64_t valid_data_length = 0u;
        std::uint32_t first_cluster = 0u;
        std::uint32_t cluster_count = 0u;
        bool no_fat_chain = true;
    };

    struct DeleteInfo {
        std::uint32_t released_clusters = 0u;
    };

    explicit ExFatVolume(std::shared_ptr<ClusterDevice> device,
                         UpCaseTable upcase = UpCaseTable::standard());

    std::uint32_t cluster_size() const noexcept { return cluster_size_; }
    std::uint32_t cluster_count() const noexcept {
        return bitmap_.cluster_count();
    }

    Error create(const std::u16string& name,
                 std::uint64_t data_length = 0u,
                 std::uint64_t valid_data_length = 0u,
                 std::uint16_t attributes = 0x20u);

    Result<FileInfo> info(const std::u16string& name) const;

    // Bytes in [ValidDataLength, DataLength) are synthesized as zeroes and
    // never read from the device.
    Error read(const std::u16string& name,
               std::uint64_t offset,
               std::uint8_t* out,
               std::size_t size,
               std::size_t* actual) const;

    Error write(const std::u16string& name,
                std::uint64_t offset,
                const std::uint8_t* data,
                std::size_t size);

    Error append(const std::u16string& name,
                 const std::uint8_t* data,
                 std::size_t size);

    Error remove(const std::u16string& name,
                 DeleteInfo* delete_info = nullptr);

    std::uint32_t allocated_clusters() const noexcept {
        return bitmap_.allocated_count();
    }
    std::uint32_t free_clusters() const noexcept {
        return bitmap_.free_count();
    }

    const AllocationBitmap& bitmap() const noexcept { return bitmap_; }
    const FatTable& fat() const noexcept { return fat_; }
    const UpCaseTable& upcase() const noexcept { return upcase_; }
    std::shared_ptr<ClusterDevice> device() const noexcept { return device_; }

    Result<std::vector<std::uint32_t>> chain(
        const std::u16string& name) const;

    const std::vector<std::vector<std::uint8_t>>& directory_slots() const
        noexcept {
        return directory_slots_;
    }
    std::vector<std::uint8_t> directory_bytes() const;

private:
    struct FileRecord {
        std::u16string name;
        DirectoryEntrySet entry;
        ClusterAllocator::Allocation allocation;
        std::vector<std::uint32_t> chain;
        std::size_t slot_index = 0u;
    };

    FileRecord* find_record(const std::u16string& name);
    const FileRecord* find_record(const std::u16string& name) const;

    Error refresh_chain(FileRecord& record);
    Error read_range(const std::vector<std::uint32_t>& chain,
                     std::uint64_t offset,
                     std::uint8_t* out,
                     std::size_t size,
                     std::size_t* actual) const;
    Error write_range(const std::vector<std::uint32_t>& chain,
                      std::uint64_t offset,
                      const std::uint8_t* data,
                      std::size_t size);
    Error zero_range(const std::vector<std::uint32_t>& chain,
                     std::uint64_t offset,
                     std::uint64_t size);

    std::shared_ptr<ClusterDevice> device_;
    std::uint32_t cluster_size_;
    UpCaseTable upcase_;
    AllocationBitmap bitmap_;
    FatTable fat_;
    ClusterAllocator allocator_;
    std::vector<FileRecord> files_;
    std::vector<std::vector<std::uint8_t>> directory_slots_;
};

} // namespace exfat
