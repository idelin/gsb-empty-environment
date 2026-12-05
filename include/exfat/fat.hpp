#pragma once

#include <cstdint>
#include <vector>

#include "exfat/common.hpp"

namespace exfat {

struct FatUpdate {
    std::uint32_t cluster = 0u;
    std::uint32_t value = 0u;
};

struct ChainWalk {
    std::vector<std::uint32_t> clusters;
    bool reached_eof = false;
};

class FatTable {
public:
    explicit FatTable(std::uint32_t cluster_count);

    static Result<FatTable> from_bytes(std::uint32_t cluster_count,
                                       const std::vector<std::uint8_t>& bytes);

    std::uint32_t cluster_count() const noexcept { return cluster_count_; }
    std::uint32_t last_cluster() const noexcept { return cluster_count_ + 1u; }
    bool valid_cluster(std::uint32_t cluster) const noexcept;
    static bool valid_value(std::uint32_t value,
                            std::uint32_t cluster_count) noexcept;

    std::uint32_t get(std::uint32_t cluster) const noexcept;
    bool is_free(std::uint32_t cluster) const noexcept;

    Error set_entry(std::uint32_t cluster, std::uint32_t value);

    // Applies all updates only after every cluster/value pair has been
    // validated. In-memory application is all-or-nothing, which lets callers
    // publish NoFatChain=0 only after a complete chain is present.
    Error apply_updates_atomic(const std::vector<FatUpdate>& updates);

    Error write_chain(const std::vector<std::uint32_t>& clusters);
    Error clear_chain(const std::vector<std::uint32_t>& clusters);

    // expected_count == 0 walks until EOF (bounded by the table size).
    Result<ChainWalk> walk(std::uint32_t first,
                           std::uint32_t expected_count) const;

    std::vector<std::uint8_t> to_bytes() const;

private:
    std::uint32_t cluster_count_;
    std::vector<std::uint32_t> entries_;
};

} // namespace exfat
