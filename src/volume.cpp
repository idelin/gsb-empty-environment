#include "exfat/volume.hpp"

#include <algorithm>
#include <cstring>
#include <limits>

namespace exfat {

ExFatVolume::ExFatVolume(std::shared_ptr<ClusterDevice> device,
                         UpCaseTable upcase)
    : device_(std::move(device)),
      cluster_size_(device_ != nullptr ? device_->cluster_size() : 0u),
      upcase_(std::move(upcase)),
      bitmap_(device_ != nullptr ? device_->cluster_count() : 0u),
      fat_(device_ != nullptr ? device_->cluster_count() : 0u),
      allocator_(bitmap_, fat_) {}

ExFatVolume::FileRecord* ExFatVolume::find_record(
    const std::u16string& name) {
    for (FileRecord& record : files_) {
        if (names_equal_ci(record.name, name, upcase_)) {
            return &record;
        }
    }
    return nullptr;
}

const ExFatVolume::FileRecord* ExFatVolume::find_record(
    const std::u16string& name) const {
    for (const FileRecord& record : files_) {
        if (names_equal_ci(record.name, name, upcase_)) {
            return &record;
        }
    }
    return nullptr;
}

Error ExFatVolume::refresh_chain(FileRecord& record) {
    Result<std::vector<std::uint32_t>> result =
        allocator_.materialize(record.allocation);
    if (!result) {
        return result.error();
    }
    record.chain = result.take();
    return Error::None;
}

Error ExFatVolume::create(const std::u16string& name,
                          std::uint64_t data_length,
                          std::uint64_t valid_data_length,
                          std::uint16_t attributes) {
    if (cluster_size_ == 0u) {
        return Error::DeviceError;
    }
    const Error name_error = validate_file_name(name);
    if (name_error != Error::None) {
        return name_error;
    }
    if (valid_data_length > data_length) {
        return Error::ValidDataLengthExceedsDataLength;
    }
    if (find_record(name) != nullptr) {
        return Error::AlreadyExists;
    }

    std::uint32_t required = 0u;
    const Error length_error =
        clusters_for_length(data_length, cluster_size_, &required);
    if (length_error != Error::None) {
        return length_error;
    }

    Result<ClusterAllocator::Allocation> allocated =
        allocator_.create(required, kFirstCluster);
    if (!allocated) {
        return allocated.error();
    }

    FileRecord record;
    record.name = name;
    record.allocation = allocated.value();
    Error error = refresh_chain(record);
    if (error != Error::None) {
        (void)allocator_.release(record.allocation);
        return error;
    }
    if (valid_data_length > 0u) {
        error = zero_range(record.chain, 0u, valid_data_length);
        if (error != Error::None) {
            (void)allocator_.release(record.allocation);
            return error;
        }
    }

    FileEntryInfo entry_info;
    entry_info.name = name;
    entry_info.attributes = attributes;
    entry_info.data_length = data_length;
    entry_info.valid_data_length = valid_data_length;
    entry_info.first_cluster = record.allocation.first_cluster;
    entry_info.no_fat_chain = record.allocation.no_fat_chain;
    Result<DirectoryEntrySet> set =
        DirectoryEntrySet::create(entry_info, upcase_);
    if (!set) {
        (void)allocator_.release(record.allocation);
        return set.error();
    }
    record.entry = set.take();
    record.slot_index = directory_slots_.size();
    directory_slots_.push_back(record.entry.bytes());
    files_.push_back(std::move(record));
    device_->sync();
    return Error::None;
}

Result<ExFatVolume::FileInfo> ExFatVolume::info(
    const std::u16string& name) const {
    const FileRecord* record = find_record(name);
    if (record == nullptr) {
        return Error::NotFound;
    }
    FileInfo result;
    result.name = record->entry.info().name;
    result.attributes = record->entry.info().attributes;
    result.data_length = record->entry.info().data_length;
    result.valid_data_length = record->entry.info().valid_data_length;
    result.first_cluster = record->allocation.first_cluster;
    result.cluster_count = record->allocation.cluster_count;
    result.no_fat_chain = record->allocation.no_fat_chain;
    return result;
}

Result<std::vector<std::uint32_t>> ExFatVolume::chain(
    const std::u16string& name) const {
    const FileRecord* record = find_record(name);
    if (record == nullptr) {
        return Error::NotFound;
    }
    return record->chain;
}

Error ExFatVolume::read_range(const std::vector<std::uint32_t>& chain,
                              std::uint64_t offset,
                              std::uint8_t* out,
                              std::size_t size,
                              std::size_t* actual) const {
    if (actual == nullptr) {
        return Error::InvalidArgument;
    }
    *actual = 0u;
    if (size == 0u) {
        return Error::None;
    }
    if (out == nullptr || cluster_size_ == 0u) {
        return Error::InvalidArgument;
    }

    std::uint64_t index64 = offset / static_cast<std::uint64_t>(cluster_size_);
    std::uint32_t cluster_offset =
        static_cast<std::uint32_t>(
            offset % static_cast<std::uint64_t>(cluster_size_));
    std::size_t written = 0u;
    std::vector<std::uint8_t> scratch(
        static_cast<std::size_t>(cluster_size_));
    while (written < size) {
        if (index64 >= static_cast<std::uint64_t>(chain.size())) {
            return Error::ChainLengthMismatch;
        }
        const std::uint32_t cluster =
            chain[static_cast<std::size_t>(index64)];
        const std::size_t available =
            static_cast<std::size_t>(cluster_size_) -
            static_cast<std::size_t>(cluster_offset);
        const std::size_t chunk =
            std::min<std::size_t>(available, size - written);
        Error error = Error::None;
        if (cluster_offset == 0u && chunk ==
                                        static_cast<std::size_t>(
                                            cluster_size_)) {
            error = device_->read_cluster(cluster, out + written);
        } else {
            error = device_->read_cluster(cluster, scratch.data());
            if (error == Error::None) {
                std::memcpy(out + written,
                            scratch.data() +
                                static_cast<std::size_t>(cluster_offset),
                            chunk);
            }
        }
        if (error != Error::None) {
            return error;
        }
        written += chunk;
        ++index64;
        cluster_offset = 0u;
    }
    *actual = written;
    return Error::None;
}

Error ExFatVolume::read(const std::u16string& name,
                        std::uint64_t offset,
                        std::uint8_t* out,
                        std::size_t size,
                        std::size_t* actual) const {
    if (actual == nullptr) {
        return Error::InvalidArgument;
    }
    *actual = 0u;
    const FileRecord* record = find_record(name);
    if (record == nullptr) {
        return Error::NotFound;
    }
    if (size == 0u || offset >= record->entry.info().data_length) {
        return Error::None;
    }
    if (out == nullptr) {
        return Error::InvalidArgument;
    }
    const std::uint64_t requested = static_cast<std::uint64_t>(size);
    if (requested >
        std::numeric_limits<std::uint64_t>::max() - offset) {
        return Error::OutOfRange;
    }
    const std::uint64_t data_length = record->entry.info().data_length;
    const std::uint64_t valid_data_length =
        record->entry.info().valid_data_length;
    const std::uint64_t end = std::min<std::uint64_t>(
        offset + requested, data_length);
    const std::uint64_t actual_end = end;

    if (offset < valid_data_length) {
        const std::uint64_t valid_end =
            std::min<std::uint64_t>(actual_end, valid_data_length);
        std::size_t read_bytes = 0u;
        const Error error = read_range(
            record->chain, offset, out,
            static_cast<std::size_t>(valid_end - offset), &read_bytes);
        if (error != Error::None) {
            return error;
        }
    }

    const std::uint64_t zero_start =
        std::max<std::uint64_t>(offset, valid_data_length);
    if (zero_start < actual_end) {
        std::memset(out + static_cast<std::size_t>(zero_start - offset), 0,
                    static_cast<std::size_t>(actual_end - zero_start));
    }
    *actual = static_cast<std::size_t>(actual_end - offset);
    return Error::None;
}

Error ExFatVolume::write_range(const std::vector<std::uint32_t>& chain,
                               std::uint64_t offset,
                               const std::uint8_t* data,
                               std::size_t size) {
    if (size == 0u) {
        return Error::None;
    }
    if (data == nullptr || cluster_size_ == 0u) {
        return Error::InvalidArgument;
    }
    std::uint64_t index64 = offset / static_cast<std::uint64_t>(cluster_size_);
    std::uint32_t cluster_offset =
        static_cast<std::uint32_t>(
            offset % static_cast<std::uint64_t>(cluster_size_));
    std::size_t written = 0u;
    std::vector<std::uint8_t> scratch(
        static_cast<std::size_t>(cluster_size_));
    while (written < size) {
        if (index64 >= static_cast<std::uint64_t>(chain.size())) {
            return Error::ChainLengthMismatch;
        }
        const std::uint32_t cluster =
            chain[static_cast<std::size_t>(index64)];
        const std::size_t available =
            static_cast<std::size_t>(cluster_size_) -
            static_cast<std::size_t>(cluster_offset);
        const std::size_t chunk =
            std::min<std::size_t>(available, size - written);
        Error error = Error::None;
        if (cluster_offset == 0u && chunk ==
                                        static_cast<std::size_t>(
                                            cluster_size_)) {
            error = device_->write_cluster(cluster, data + written);
        } else {
            error = device_->read_cluster(cluster, scratch.data());
            if (error == Error::None) {
                std::memcpy(scratch.data() +
                                static_cast<std::size_t>(cluster_offset),
                            data + written, chunk);
                error = device_->write_cluster(cluster, scratch.data());
            }
        }
        if (error != Error::None) {
            return error;
        }
        written += chunk;
        ++index64;
        cluster_offset = 0u;
    }
    return Error::None;
}

Error ExFatVolume::zero_range(const std::vector<std::uint32_t>& chain,
                              std::uint64_t offset,
                              std::uint64_t size) {
    if (size == 0u) {
        return Error::None;
    }
    if (cluster_size_ == 0u) {
        return Error::InvalidArgument;
    }
    std::uint64_t index64 = offset / static_cast<std::uint64_t>(cluster_size_);
    std::uint32_t cluster_offset =
        static_cast<std::uint32_t>(
            offset % static_cast<std::uint64_t>(cluster_size_));
    std::uint64_t remaining = size;
    std::vector<std::uint8_t> scratch(
        static_cast<std::size_t>(cluster_size_));
    while (remaining > 0u) {
        if (index64 >= static_cast<std::uint64_t>(chain.size())) {
            return Error::ChainLengthMismatch;
        }
        const std::uint32_t cluster =
            chain[static_cast<std::size_t>(index64)];
        const std::uint64_t available =
            static_cast<std::uint64_t>(cluster_size_) -
            static_cast<std::uint64_t>(cluster_offset);
        const std::uint64_t chunk = std::min<std::uint64_t>(
            available, remaining);
        Error error = Error::None;
        if (cluster_offset == 0u &&
            chunk == static_cast<std::uint64_t>(cluster_size_)) {
            std::fill(scratch.begin(), scratch.end(), 0u);
            error = device_->write_cluster(cluster, scratch.data());
        } else {
            error = device_->read_cluster(cluster, scratch.data());
            if (error == Error::None) {
                std::memset(
                    scratch.data() +
                        static_cast<std::size_t>(cluster_offset),
                    0, static_cast<std::size_t>(chunk));
                error = device_->write_cluster(cluster, scratch.data());
            }
        }
        if (error != Error::None) {
            return error;
        }
        remaining -= chunk;
        ++index64;
        cluster_offset = 0u;
    }
    return Error::None;
}

Error ExFatVolume::write(const std::u16string& name,
                         std::uint64_t offset,
                         const std::uint8_t* data,
                         std::size_t size) {
    if (size == 0u) {
        return Error::None;
    }
    if (data == nullptr || cluster_size_ == 0u) {
        return Error::InvalidArgument;
    }
    FileRecord* record = find_record(name);
    if (record == nullptr) {
        return Error::NotFound;
    }
    const std::uint64_t requested = static_cast<std::uint64_t>(size);
    if (requested >
        std::numeric_limits<std::uint64_t>::max() - offset) {
        return Error::OutOfRange;
    }
    const std::uint64_t end = offset + requested;
    const std::uint64_t old_data_length =
        record->entry.info().data_length;
    const std::uint64_t old_valid_data_length =
        record->entry.info().valid_data_length;
    const std::uint64_t new_data_length =
        std::max<std::uint64_t>(old_data_length, end);

    std::uint32_t required = 0u;
    const Error length_error =
        clusters_for_length(new_data_length, cluster_size_, &required);
    if (length_error != Error::None) {
        return length_error;
    }
    if (required > record->allocation.cluster_count) {
        std::uint32_t hint = kFirstCluster;
        if (!record->chain.empty()) {
            hint = record->chain.back() == 0xFFFFFFFFu
                       ? kFirstCluster
                       : record->chain.back() + 1u;
        }
        ClusterAllocator::GrowInfo grow_info;
        const Error grow_error = allocator_.grow(
            record->allocation, required, &grow_info, hint);
        if (grow_error != Error::None) {
            return grow_error;
        }
        const Error refresh_error = refresh_chain(*record);
        if (refresh_error != Error::None) {
            return refresh_error;
        }
    }

    if (offset > old_valid_data_length) {
        const Error zero_error = zero_range(
            record->chain, old_valid_data_length,
            offset - old_valid_data_length);
        if (zero_error != Error::None) {
            return zero_error;
        }
    }
    const Error write_error =
        write_range(record->chain, offset, data, size);
    if (write_error != Error::None) {
        return write_error;
    }

    const std::uint64_t new_valid_data_length =
        std::max<std::uint64_t>(old_valid_data_length, end);
    const Error layout_error = record->entry.update_layout(
        record->allocation.first_cluster,
        record->allocation.no_fat_chain,
        new_data_length, new_valid_data_length);
    if (layout_error != Error::None) {
        return layout_error;
    }
    directory_slots_[record->slot_index] = record->entry.bytes();
    device_->sync();
    return Error::None;
}

Error ExFatVolume::append(const std::u16string& name,
                          const std::uint8_t* data,
                          std::size_t size) {
    const FileRecord* record = find_record(name);
    if (record == nullptr) {
        return Error::NotFound;
    }
    return write(name, record->entry.info().data_length, data, size);
}

Error ExFatVolume::remove(const std::u16string& name,
                          DeleteInfo* delete_info) {
    FileRecord* record = find_record(name);
    if (record == nullptr) {
        return Error::NotFound;
    }
    const std::uint32_t released = record->allocation.cluster_count;
    const Error release_error = allocator_.release(record->allocation);
    if (release_error != Error::None) {
        return release_error;
    }
    record->entry.mark_deleted();
    directory_slots_[record->slot_index] = record->entry.bytes();
    const std::size_t index =
        static_cast<std::size_t>(record - files_.data());
    files_.erase(files_.begin() + static_cast<std::ptrdiff_t>(index));
    if (delete_info != nullptr) {
        delete_info->released_clusters = released;
    }
    device_->sync();
    return Error::None;
}

std::vector<std::uint8_t> ExFatVolume::directory_bytes() const {
    std::size_t total = 0u;
    for (const std::vector<std::uint8_t>& slot : directory_slots_) {
        total += slot.size();
    }
    std::vector<std::uint8_t> bytes;
    bytes.reserve(total);
    for (const std::vector<std::uint8_t>& slot : directory_slots_) {
        bytes.insert(bytes.end(), slot.begin(), slot.end());
    }
    return bytes;
}

} // namespace exfat
