#pragma once

#include <cstdint>
#include <vector>

#include "exfat/common.hpp"

namespace exfat {

struct ClusterRun {
    std::uint32_t first = 0u;
    std::uint32_t count = 0u;
};

class AllocationBitmap {
public:
    explicit AllocationBitmap(std::uint32_t cluster_count);

    static Result<AllocationBitmap> from_bytes(
        std::uint32_t cluster_count,
        const std::vector<std::uint8_t>& bytes);

    std::uint32_t cluster_count() const noexcept { return cluster_count_; }
    std::uint32_t last_cluster() const noexcept { return cluster_count_ + 1u; }
    bool valid_cluster(std::uint32_t cluster) const noexcept;

    bool is_allocated(std::uint32_t cluster) const noexcept;
    bool is_free(std::uint32_t cluster) const noexcept;
    bool is_range_free(std::uint32_t first, std::uint32_t count) const noexcept;

    Result<ClusterRun> find_free_run(std::uint32_t count,
                                     std::uint32_t hint) const;

    Error allocate_at(std::uint32_t first, std::uint32_t count);
    Error allocate_run(std::uint32_t count,
                       std::uint32_t hint,
                       ClusterRun* out);
    Error free_at(std::uint32_t first, std::uint32_t count);

    std::uint32_t allocated_count() const noexcept { return allocated_count_; }
    std::uint32_t free_count() const noexcept {
        return cluster_count_ - allocated_count_;
    }

    std::vector<std::uint8_t> to_bytes() const;

private:
    std::size_t bit_index(std::uint32_t cluster) const noexcept;
    bool get_bit(std::size_t index) const noexcept;
    void set_bit(std::size_t index) noexcept;
    void clear_bit(std::size_t index) noexcept;
    void seal_padding() noexcept;

    std::uint32_t cluster_count_;
    std::uint32_t allocated_count_;
    std::vector<std::uint8_t> bits_;
};

} // namespace exfat
