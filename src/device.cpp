#include "exfat/device.hpp"

#include <cstring>

namespace exfat {

MemoryClusterDevice::MemoryClusterDevice(std::uint32_t cluster_count,
                                         std::uint32_t cluster_size)
    : cluster_count_(cluster_count),
      cluster_size_(cluster_size),
      data_(static_cast<std::size_t>(
                static_cast<std::uint64_t>(cluster_count) *
                static_cast<std::uint64_t>(cluster_size)),
            0u) {}

bool MemoryClusterDevice::valid_cluster(
    std::uint32_t cluster) const noexcept {
    return cluster_size_ != 0u && cluster >= kFirstCluster &&
           static_cast<std::uint64_t>(cluster) <=
               static_cast<std::uint64_t>(cluster_count_) +
                   static_cast<std::uint64_t>(kFirstCluster) - 1u;
}

std::size_t MemoryClusterDevice::offset_of(
    std::uint32_t cluster) const noexcept {
    return static_cast<std::size_t>(cluster - kFirstCluster) *
           static_cast<std::size_t>(cluster_size_);
}

Error MemoryClusterDevice::read_cluster(std::uint32_t cluster,
                                        std::uint8_t* buffer) {
    if (buffer == nullptr || !valid_cluster(cluster)) {
        return Error::DeviceError;
    }
    const std::size_t offset = offset_of(cluster);
    std::memcpy(buffer, data_.data() + offset,
                static_cast<std::size_t>(cluster_size_));
    ++cluster_reads_;
    return Error::None;
}

Error MemoryClusterDevice::write_cluster(std::uint32_t cluster,
                                         const std::uint8_t* buffer) {
    if (buffer == nullptr || !valid_cluster(cluster)) {
        return Error::DeviceError;
    }
    const std::size_t offset = offset_of(cluster);
    std::memcpy(data_.data() + offset, buffer,
                static_cast<std::size_t>(cluster_size_));
    ++cluster_writes_;
    return Error::None;
}

void MemoryClusterDevice::fill_cluster(std::uint32_t cluster,
                                       std::uint8_t value) {
    if (!valid_cluster(cluster)) {
        return;
    }
    const std::size_t offset = offset_of(cluster);
    std::memset(data_.data() + offset, static_cast<int>(value),
                static_cast<std::size_t>(cluster_size_));
}

std::vector<std::uint8_t> MemoryClusterDevice::snapshot_cluster(
    std::uint32_t cluster) const {
    std::vector<std::uint8_t> snapshot;
    if (!valid_cluster(cluster)) {
        return snapshot;
    }
    snapshot.resize(static_cast<std::size_t>(cluster_size_));
    const std::size_t offset = offset_of(cluster);
    std::memcpy(snapshot.data(), data_.data() + offset,
                static_cast<std::size_t>(cluster_size_));
    return snapshot;
}

void MemoryClusterDevice::reset_io_counters() noexcept {
    cluster_reads_ = 0u;
    cluster_writes_ = 0u;
}

} // namespace exfat
