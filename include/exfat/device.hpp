#pragma once

#include <cstdint>
#include <vector>

#include "exfat/common.hpp"

namespace exfat {

class ClusterDevice {
public:
    virtual ~ClusterDevice() = default;

    virtual std::uint32_t cluster_size() const noexcept = 0;
    virtual std::uint32_t cluster_count() const noexcept = 0;
    virtual Error read_cluster(std::uint32_t cluster,
                               std::uint8_t* buffer) = 0;
    virtual Error write_cluster(std::uint32_t cluster,
                                const std::uint8_t* buffer) = 0;
    virtual void sync() {}
};

class MemoryClusterDevice final : public ClusterDevice {
public:
    MemoryClusterDevice(std::uint32_t cluster_count,
                        std::uint32_t cluster_size);

    std::uint32_t cluster_size() const noexcept override {
        return cluster_size_;
    }
    std::uint32_t cluster_count() const noexcept override {
        return cluster_count_;
    }

    Error read_cluster(std::uint32_t cluster,
                       std::uint8_t* buffer) override;
    Error write_cluster(std::uint32_t cluster,
                        const std::uint8_t* buffer) override;
    void sync() override {}

    // Test/diagnostic helpers. Filling a cluster does not count as an I/O.
    void fill_cluster(std::uint32_t cluster, std::uint8_t value);
    std::vector<std::uint8_t> snapshot_cluster(std::uint32_t cluster) const;

    std::uint64_t cluster_reads() const noexcept { return cluster_reads_; }
    std::uint64_t cluster_writes() const noexcept { return cluster_writes_; }
    void reset_io_counters() noexcept;

private:
    bool valid_cluster(std::uint32_t cluster) const noexcept;
    std::size_t offset_of(std::uint32_t cluster) const noexcept;

    std::uint32_t cluster_count_;
    std::uint32_t cluster_size_;
    std::vector<std::uint8_t> data_;
    std::uint64_t cluster_reads_ = 0u;
    std::uint64_t cluster_writes_ = 0u;
};

} // namespace exfat
