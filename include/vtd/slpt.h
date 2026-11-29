#ifndef VTD_SLPT_H
#define VTD_SLPT_H

#include <array>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <vector>

namespace vtd {

constexpr std::uint64_t kPage4K = 4096ULL;
constexpr std::uint64_t kPage2M = 2ULL * 1024ULL * 1024ULL;
constexpr std::uint64_t kPage1G = 1024ULL * 1024ULL * 1024ULL;
constexpr std::uint64_t kEntriesPerTable = 512ULL;
constexpr std::uint64_t kMaxSupportedAddressWidth = 52U;

// Intel VT-d scalable-mode secondary page-table entry bits.
constexpr std::uint64_t kEntryRead = 1ULL << 0U;
constexpr std::uint64_t kEntryWrite = 1ULL << 1U;
constexpr std::uint64_t kEntrySnoop = 1ULL << 2U;
constexpr std::uint64_t kEntryPageSize = 1ULL << 7U;
constexpr std::uint64_t kEntryAddressMask = 0x000FFFFFFFFFF000ULL;
constexpr std::uint64_t kEntryPermittedMask =
    kEntryRead | kEntryWrite | kEntrySnoop | kEntryPageSize |
    kEntryAddressMask;

enum class PageLevel : std::uint8_t {
    Pt = 1,
    Pd = 2,
    Pdpt = 3,
    Pml4 = 4,
};

enum class AccessType : std::uint8_t {
    Read,
    Write,
};

enum class Status : std::uint8_t {
    Ok = 0,
    InvalidArgument,
    InvalidConfiguration,
    UnsupportedAddressWidth,
    Misaligned,
    SizeOverflow,
    AddressOutOfRange,
    InvalidPermissions,
    WriteWithoutRead,
    ReservedBits,
    InvalidPageSize,
    Overlap,
    NotMapped,
    PermissionDenied,
    Discontinuous,
    NoMemory,
    InternalError,
};

enum class DmaFault : std::uint8_t {
    None = 0,
    NotPresent,
    ReadNotAllowed,
    WriteNotAllowed,
    WriteWithoutRead,
    ReservedBitViolation,
    AddressOutOfRange,
    Discontinuous,
    InvalidRequest,
};

enum class InvalidationKind : std::uint8_t {
    PageSelective,
    DomainSelective,
    Wait,
};

enum class InvalidationState : std::uint8_t {
    Queued,
    Applied,
    WaitPending,
    Completed,
};

struct Permissions {
    bool read = false;
    bool write = false;
    bool snoop = false;

    constexpr Permissions() = default;
    constexpr Permissions(bool can_read, bool can_write, bool snoop_enabled = false)
        : read(can_read), write(can_write), snoop(snoop_enabled) {}

    static constexpr Permissions read_only() noexcept {
        return Permissions(true, false, false);
    }

    static constexpr Permissions read_write() noexcept {
        return Permissions(true, true, false);
    }

    friend constexpr bool operator==(const Permissions& lhs,
                                     const Permissions& rhs) noexcept {
        return lhs.read == rhs.read && lhs.write == rhs.write &&
               lhs.snoop == rhs.snoop;
    }

    friend constexpr bool operator!=(const Permissions& lhs,
                                     const Permissions& rhs) noexcept {
        return !(lhs == rhs);
    }
};

struct Config {
    // Four-level SLPT supports at most 48 guest virtual address bits.
    std::uint8_t guest_address_width = 48U;
    // Address bits accepted in the encoded HPA field.
    std::uint8_t physical_address_width = 48U;
    bool allow_write_only = false;
    bool require_dma_continuity = true;
    // The library applies the queued IOTLB_INV to its software cache during
    // the page-table update. The explicit queue and INV_WAIT fence still gate
    // page reclamation. Set false to model stale IOTLB entries until the queue
    // is processed.
    bool invalidate_iotlb_on_update = true;
    std::size_t iotlb_capacity = 1024U;
    std::uint64_t page_pool_base = 0x100000ULL;
};

struct EntryFields {
    bool present = false;
    bool large_page = false;
    bool write_without_read = false;
    std::uint64_t reserved_bits = 0;
    std::uint64_t physical_address = 0;
    Permissions permissions;
};

struct MappingInfo {
    bool present = false;
    Status status = Status::NotMapped;
    PageLevel level = PageLevel::Pt;
    std::uint64_t iova_base = 0;
    std::uint64_t hpa_base = 0;
    std::uint64_t page_size = kPage4K;
    std::uint64_t raw_entry = 0;
    Permissions permissions;
};

struct Translation {
    Status status = Status::InvalidArgument;
    DmaFault fault = DmaFault::InvalidRequest;
    std::uint64_t iova = 0;
    std::uint64_t hpa = 0;
    std::uint64_t translated_length = 0;
    std::uint64_t fault_iova = 0;
    std::uint64_t fault_hpa = 0;
    std::uint64_t fault_page_size = 0;
};

struct InvalidationCommandInfo {
    std::uint64_t sequence = 0;
    InvalidationKind kind = InvalidationKind::Wait;
    InvalidationState state = InvalidationState::Queued;
    std::uint64_t iova = 0;
    std::uint64_t size = 0;
};

struct IotlbEntryInfo {
    std::uint64_t iova_base = 0;
    std::uint64_t hpa_base = 0;
    std::uint64_t page_size = 0;
    Permissions permissions;
};

struct ReleasedHpaRange {
    std::uint64_t hpa = 0;
    std::uint64_t size = 0;
};

struct IotlbStats {
    std::uint64_t hits = 0;
    std::uint64_t misses = 0;
    std::uint64_t fills = 0;
    std::uint64_t evictions = 0;
    std::uint64_t invalidations = 0;
};

struct PagePoolStats {
    std::uint64_t live_page_tables = 0;
    std::uint64_t free_frames = 0;
    std::uint64_t pending_free_frames = 0;
    std::uint64_t total_allocations = 0;
    std::uint64_t total_releases = 0;
    std::uint64_t pending_data_release_bytes = 0;
    std::uint64_t completed_data_release_bytes = 0;
    std::uint64_t pending_data_release_pages = 0;
    std::uint64_t completed_data_release_pages = 0;
};

const char* to_string(Status status) noexcept;
const char* to_string(DmaFault fault) noexcept;
const char* to_string(InvalidationKind kind) noexcept;
const char* to_string(InvalidationState state) noexcept;
inline constexpr bool succeeded(Status status) noexcept {
    return status == Status::Ok;
}

std::array<std::uint8_t, 8> encode_entry_le(std::uint64_t entry) noexcept;
std::uint64_t decode_entry_le(
    const std::array<std::uint8_t, 8>& little_endian_bytes) noexcept;

class Slpt {
public:
    explicit Slpt(Config config = {});
    ~Slpt();

    Slpt(Slpt&&) noexcept;
    Slpt& operator=(Slpt&&) noexcept;
    Slpt(const Slpt&) = delete;
    Slpt& operator=(const Slpt&) = delete;

    const Config& config() const noexcept;
    Status initialization_status() const noexcept;

    // Both IOVA and HPA must be 4 KiB aligned; size must be a non-zero
    // multiple of 4 KiB. Existing mappings in the range cause Status::Overlap
    // and the page table is left unchanged.
    Status map(std::uint64_t iova, std::uint64_t hpa, std::uint64_t size,
               Permissions permissions);

    // The complete range must be mapped. Partial unmaps split large pages as
    // needed. Released HPA extents and retired page-table frames are held
    // until the associated INV_WAIT fence completes.
    Status unmap(std::uint64_t iova, std::uint64_t size);

    // The complete range must be mapped. Only the requested permissions are
    // changed; translation and page-size preservation follow the same split
    // rules as unmap.
    Status protect(std::uint64_t iova, std::uint64_t size,
                   Permissions permissions);

    // Validates every page of the DMA request. When the default continuity
    // policy is enabled, consecutive pages must also translate to physically
    // contiguous HPA ranges.
    Translation translate(std::uint64_t iova, AccessType access,
                          std::uint64_t length);

    Status query(std::uint64_t iova, MappingInfo& info) const;
    Status validate_entry(std::uint64_t entry, PageLevel level,
                          EntryFields* fields = nullptr) const;
    Status validate_page_tables() const;

    static std::uint64_t encode_leaf(std::uint64_t hpa,
                                     Permissions permissions,
                                     bool large_page) noexcept;
    static std::uint64_t encode_table(std::uint64_t table_hpa) noexcept;
    static std::uint64_t entry_physical_address(std::uint64_t entry) noexcept;
    static std::uint64_t page_size(PageLevel level) noexcept;

    // Public queue controls. Update operations enqueue their own selective
    // invalidation and (when something is released) an INV_WAIT.
    std::uint64_t queue_page_invalidation(std::uint64_t iova,
                                          std::uint64_t size);
    std::uint64_t queue_domain_invalidation();
    std::uint64_t queue_inv_wait();
    Status process_invalidation_queue();
    Status complete_inv_wait(std::uint64_t wait_sequence = 0);
    Status complete_all_inv_waits();
    Status fence_invalidations();

    std::size_t pending_invalidation_count() const noexcept;
    std::uint64_t last_inv_wait_sequence() const noexcept;
    bool inv_wait_completed(std::uint64_t wait_sequence) const noexcept;
    std::vector<InvalidationCommandInfo> invalidation_commands() const;

    void invalidate_iotlb_range(std::uint64_t iova,
                                std::uint64_t size) noexcept;
    void invalidate_iotlb_domain() noexcept;
    void clear_iotlb() noexcept;
    std::size_t iotlb_size() const noexcept;
    IotlbStats iotlb_stats() const noexcept;
    std::vector<IotlbEntryInfo> iotlb_entries() const;

    PagePoolStats page_pool_stats() const noexcept;

    // HPA extents that have passed their INV_WAIT fence. The caller's
    // physical allocator may now recycle them.
    std::vector<ReleasedHpaRange> take_released_data_ranges();

private:
    class Impl;
    std::unique_ptr<Impl> impl_;
};

using SLPT = Slpt;
using Iommu = Slpt;
using SlptConfig = Config;
using PagePermissions = Permissions;
using TranslationResult = Translation;
using DMA_FAULT = DmaFault;
using DMAFault = DmaFault;
using IOTLBStats = IotlbStats;

}  // namespace vtd

#endif  // VTD_SLPT_H
