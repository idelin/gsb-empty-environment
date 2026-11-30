#ifndef XFS_AG_ALLOCATOR_HPP
#define XFS_AG_ALLOCATOR_HPP

#include <cstddef>
#include <cstdint>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace xfs_ag {

struct Extent {
    std::uint64_t start = 0;
    std::uint64_t length = 0;

    [[nodiscard]] constexpr std::uint64_t end() const noexcept {
        return start + length;
    }

    friend constexpr bool operator==(const Extent& lhs,
                                     const Extent& rhs) noexcept {
        return lhs.start == rhs.start && lhs.length == rhs.length;
    }

    friend constexpr bool operator!=(const Extent& lhs,
                                     const Extent& rhs) noexcept {
        return !(lhs == rhs);
    }
};

enum class Status {
    ok,
    invalid_argument,
    out_of_bounds,
    no_space,
    not_allocated,
    duplicate_free,
    agfl_exhausted,
    invariant_violation,
    internal_error
};

[[nodiscard]] std::string_view to_string(Status status) noexcept;

struct Config {
    std::uint64_t block_count = 0;
    std::uint32_t order = 8;
    std::uint32_t agfl_margin = 8;
};

class Allocator {
public:
    explicit Allocator(const Config& config);
    Allocator(std::uint64_t block_count, std::uint32_t order = 8,
              std::uint32_t agfl_margin = 8);
    ~Allocator();

    Allocator(const Allocator&) = delete;
    Allocator& operator=(const Allocator&) = delete;
    Allocator(Allocator&&) noexcept;
    Allocator& operator=(Allocator&&) noexcept;

    // Exact placement. The complete [blk, blk + len) range must be free.
    [[nodiscard]] std::optional<Extent> allocate_exact(std::uint64_t blk,
                                                       std::uint64_t len);

    // Finds an allocation close to target. Starts are aligned to align when
    // align > 1, and the returned length is in [min_len, max_len].
    [[nodiscard]] std::optional<Extent> allocate_near(std::uint64_t target,
                                                      std::uint64_t min_len,
                                                      std::uint64_t max_len,
                                                      std::uint64_t align = 1);

    // Searches the length-ordered tree. Starts are aligned to sunit and the
    // returned length is a multiple of swidth when swidth > 1.
    [[nodiscard]] std::optional<Extent> allocate_size_aligned(
        std::uint64_t min_len, std::uint64_t max_len, std::uint64_t sunit,
        std::uint64_t swidth = 1);

    // XFS-style strategy spellings, retained as thin aliases.
    [[nodiscard]] std::optional<Extent> EXACT_AT(std::uint64_t blk,
                                                 std::uint64_t len);
    [[nodiscard]] std::optional<Extent> NEAR_BNO(std::uint64_t target,
                                                 std::uint64_t min_len,
                                                 std::uint64_t max_len,
                                                 std::uint64_t align = 1);
    [[nodiscard]] std::optional<Extent> SIZE_ALIGNED(
        std::uint64_t min_len, std::uint64_t max_len, std::uint64_t sunit,
        std::uint64_t swidth = 1);

    // Frees all allocated blocks in [start, start + len). Partial frees of an
    // allocated extent are supported. Freeing an already-free block, a block
    // outside the AG, or an AGFL-reserved block is rejected.
    [[nodiscard]] bool free_extent(std::uint64_t start, std::uint64_t len);
    [[nodiscard]] bool free_extent(const Extent& extent);

    // Explicitly re-establishes the AGFL watermarks. Public operations invoke
    // this before touching either tree; it is exposed for diagnostics/tests.
    [[nodiscard]] bool rebalance_agfl();

    [[nodiscard]] Status status() const noexcept;

    [[nodiscard]] std::uint64_t total_blocks() const noexcept;
    // Blocks currently present in the two free-space trees (AGFL and B+ tree
    // metadata blocks are excluded).
    [[nodiscard]] std::uint64_t free_block_count() const noexcept;
    [[nodiscard]] std::uint64_t allocated_block_count() const noexcept;
    // Blocks reserved in the emergency free list.
    [[nodiscard]] std::uint64_t agfl_block_count() const noexcept;
    // AG blocks owned by the B+ tree metadata arena. Released node blocks are
    // retained in a reuse pool instead of leaking back into the data path.
    [[nodiscard]] std::uint64_t metadata_block_count() const noexcept;

    [[nodiscard]] std::uint64_t agfl_size() const noexcept;
    [[nodiscard]] std::uint64_t agfl_min() const noexcept;
    [[nodiscard]] std::uint64_t agfl_high() const noexcept;
    [[nodiscard]] std::uint32_t agfl_margin() const noexcept;

    [[nodiscard]] std::uint32_t bno_height() const noexcept;
    [[nodiscard]] std::uint32_t cnt_height() const noexcept;
    [[nodiscard]] std::size_t bno_node_count() const noexcept;
    [[nodiscard]] std::size_t cnt_node_count() const noexcept;
    [[nodiscard]] std::uint64_t bno_split_count() const noexcept;
    [[nodiscard]] std::uint64_t cnt_split_count() const noexcept;
    [[nodiscard]] std::uint64_t bno_merge_count() const noexcept;
    [[nodiscard]] std::uint64_t cnt_merge_count() const noexcept;

    [[nodiscard]] std::vector<Extent> bno_extents() const;
    [[nodiscard]] std::vector<Extent> cnt_extents() const;
    [[nodiscard]] std::vector<Extent> allocated_extents() const;
    [[nodiscard]] std::vector<std::uint64_t> agfl_blocks() const;

    // Verifies key order, B+ tree occupancy, cross-tree equivalence, absence
    // of adjacent free extents, and the all-category block conservation law.
    [[nodiscard]] bool audit(std::string* error = nullptr) const;
    [[nodiscard]] bool trees_mirrored() const;
    [[nodiscard]] bool no_adjacent_free_extents() const;

private:
    class Impl;
    std::unique_ptr<Impl> impl_;
};

}  // namespace xfs_ag

#endif  // XFS_AG_ALLOCATOR_HPP
