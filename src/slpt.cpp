#include "vtd/slpt.h"

#include <algorithm>
#include <array>
#include <limits>
#include <list>
#include <new>
#include <utility>

namespace vtd {
namespace {

constexpr std::uint64_t kLargePage512G = 512ULL * kPage1G;
constexpr std::uint64_t kPermissionBits =
    kEntryRead | kEntryWrite | kEntrySnoop;

bool checked_add(std::uint64_t lhs, std::uint64_t rhs,
                 std::uint64_t& result) noexcept {
    if (rhs > std::numeric_limits<std::uint64_t>::max() - lhs) {
        return false;
    }
    result = lhs + rhs;
    return true;
}

bool checked_add_size(std::uint64_t address, std::uint64_t size,
                      std::uint64_t& result) noexcept {
    if (size > std::numeric_limits<std::uint64_t>::max() - address) {
        return false;
    }
    result = address + size;
    return true;
}

std::uint64_t align_down(std::uint64_t value,
                         std::uint64_t alignment) noexcept {
    return value & ~(alignment - 1ULL);
}

bool is_aligned(std::uint64_t value, std::uint64_t alignment) noexcept {
    return (value & (alignment - 1ULL)) == 0ULL;
}

std::uint64_t permission_bits(Permissions permissions) noexcept {
    std::uint64_t bits = 0ULL;
    if (permissions.read) {
        bits |= kEntryRead;
    }
    if (permissions.write) {
        bits |= kEntryWrite;
    }
    if (permissions.snoop) {
        bits |= kEntrySnoop;
    }
    return bits;
}

Permissions permissions_from_bits(std::uint64_t bits) noexcept {
    return Permissions((bits & kEntryRead) != 0ULL,
                       (bits & kEntryWrite) != 0ULL,
                       (bits & kEntrySnoop) != 0ULL);
}

unsigned level_shift(PageLevel level) noexcept {
    return static_cast<unsigned>(12U + 9U * (static_cast<unsigned>(level) - 1U));
}

std::uint64_t level_index(std::uint64_t address, PageLevel level) noexcept {
    return (address >> level_shift(level)) & (kEntriesPerTable - 1ULL);
}

std::uint64_t level_size(PageLevel level) noexcept {
    switch (level) {
        case PageLevel::Pt:
            return kPage4K;
        case PageLevel::Pd:
            return kPage2M;
        case PageLevel::Pdpt:
            return kPage1G;
        case PageLevel::Pml4:
            return kLargePage512G;
    }
    return 0ULL;
}

}  // namespace

const char* to_string(Status status) noexcept {
    switch (status) {
        case Status::Ok:
            return "Ok";
        case Status::InvalidArgument:
            return "InvalidArgument";
        case Status::InvalidConfiguration:
            return "InvalidConfiguration";
        case Status::UnsupportedAddressWidth:
            return "UnsupportedAddressWidth";
        case Status::Misaligned:
            return "Misaligned";
        case Status::SizeOverflow:
            return "SizeOverflow";
        case Status::AddressOutOfRange:
            return "AddressOutOfRange";
        case Status::InvalidPermissions:
            return "InvalidPermissions";
        case Status::WriteWithoutRead:
            return "WriteWithoutRead";
        case Status::ReservedBits:
            return "ReservedBits";
        case Status::InvalidPageSize:
            return "InvalidPageSize";
        case Status::Overlap:
            return "Overlap";
        case Status::NotMapped:
            return "NotMapped";
        case Status::PermissionDenied:
            return "PermissionDenied";
        case Status::Discontinuous:
            return "Discontinuous";
        case Status::NoMemory:
            return "NoMemory";
        case Status::InternalError:
            return "InternalError";
    }
    return "Unknown";
}

const char* to_string(DmaFault fault) noexcept {
    switch (fault) {
        case DmaFault::None:
            return "None";
        case DmaFault::NotPresent:
            return "NotPresent";
        case DmaFault::ReadNotAllowed:
            return "ReadNotAllowed";
        case DmaFault::WriteNotAllowed:
            return "WriteNotAllowed";
        case DmaFault::WriteWithoutRead:
            return "WriteWithoutRead";
        case DmaFault::ReservedBitViolation:
            return "ReservedBitViolation";
        case DmaFault::AddressOutOfRange:
            return "AddressOutOfRange";
        case DmaFault::Discontinuous:
            return "Discontinuous";
        case DmaFault::InvalidRequest:
            return "InvalidRequest";
    }
    return "Unknown";
}

const char* to_string(InvalidationKind kind) noexcept {
    switch (kind) {
        case InvalidationKind::PageSelective:
            return "PageSelective";
        case InvalidationKind::DomainSelective:
            return "DomainSelective";
        case InvalidationKind::Wait:
            return "Wait";
    }
    return "Unknown";
}

const char* to_string(InvalidationState state) noexcept {
    switch (state) {
        case InvalidationState::Queued:
            return "Queued";
        case InvalidationState::Applied:
            return "Applied";
        case InvalidationState::WaitPending:
            return "WaitPending";
        case InvalidationState::Completed:
            return "Completed";
    }
    return "Unknown";
}

std::array<std::uint8_t, 8> encode_entry_le(std::uint64_t entry) noexcept {
    std::array<std::uint8_t, 8> bytes{};
    for (std::size_t index = 0U; index < bytes.size(); ++index) {
        bytes[index] = static_cast<std::uint8_t>(
            (entry >> static_cast<unsigned>(index * 8U)) & 0xFFULL);
    }
    return bytes;
}

std::uint64_t decode_entry_le(
    const std::array<std::uint8_t, 8>& little_endian_bytes) noexcept {
    std::uint64_t entry = 0ULL;
    for (std::size_t index = 0U; index < little_endian_bytes.size(); ++index) {
        entry |= static_cast<std::uint64_t>(little_endian_bytes[index])
                 << static_cast<unsigned>(index * 8U);
    }
    return entry;
}

class Slpt::Impl {
public:
    struct TablePage {
        explicit TablePage(PageLevel table_level, std::uint64_t table_frame)
            : level(table_level), frame(table_frame) {}

        PageLevel level;
        std::uint64_t frame;
        std::array<std::uint64_t, kEntriesPerTable> entries{};
        std::array<std::unique_ptr<TablePage>, kEntriesPerTable> children{};
    };

    struct LeafView {
        Status status = Status::NotMapped;
        bool found = false;
        const TablePage* parent = nullptr;
        std::size_t index = 0U;
        PageLevel level = PageLevel::Pt;
        std::uint64_t iova_base = 0ULL;
        std::uint64_t hpa_base = 0ULL;
        std::uint64_t page_size = kPage4K;
        std::uint64_t raw_entry = 0ULL;
        Permissions permissions;
    };

    struct Command {
        std::uint64_t sequence = 0ULL;
        InvalidationKind kind = InvalidationKind::Wait;
        InvalidationState state = InvalidationState::Queued;
        std::uint64_t iova = 0ULL;
        std::uint64_t size = 0ULL;
    };

    struct PendingFrame {
        std::uint64_t wait_sequence = 0ULL;
        std::unique_ptr<TablePage> page;
    };

    struct PendingData {
        std::uint64_t wait_sequence = 0ULL;
        std::uint64_t bytes = 0ULL;
        std::vector<ReleasedHpaRange> ranges;
    };

    struct CacheEntry {
        std::uint64_t iova_base = 0ULL;
        std::uint64_t hpa_base = 0ULL;
        std::uint64_t page_size = 0ULL;
        Permissions permissions;
    };

    explicit Impl(Config config)
        : config_(config), next_frame_(config.page_pool_base) {
        initialization_status_ = validate_config();
        if (initialization_status_ != Status::Ok) {
            return;
        }

        std::unique_ptr<TablePage> root;
        initialization_status_ = allocate_table(PageLevel::Pml4, root);
        if (initialization_status_ == Status::Ok) {
            root_ = std::move(root);
        }
    }

    Status validate_config() const noexcept {
        if (config_.guest_address_width < 12U ||
            config_.guest_address_width > 48U) {
            return Status::UnsupportedAddressWidth;
        }
        if (config_.physical_address_width < 12U ||
            config_.physical_address_width > kMaxSupportedAddressWidth) {
            return Status::UnsupportedAddressWidth;
        }
        if (!is_aligned(config_.page_pool_base, kPage4K)) {
            return Status::Misaligned;
        }
        if (config_.page_pool_base >= physical_limit()) {
            return Status::InvalidConfiguration;
        }
        return Status::Ok;
    }

    std::uint64_t guest_limit() const noexcept {
        return 1ULL << config_.guest_address_width;
    }

    std::uint64_t physical_limit() const noexcept {
        return 1ULL << config_.physical_address_width;
    }

    Status validate_permissions(Permissions permissions) const noexcept {
        if (!permissions.read && !permissions.write) {
            return Status::InvalidPermissions;
        }
        if (permissions.write && !permissions.read &&
            !config_.allow_write_only) {
            return Status::WriteWithoutRead;
        }
        return Status::Ok;
    }

    Status validate_guest_range(std::uint64_t iova,
                                std::uint64_t size) const noexcept {
        if (size == 0ULL) {
            return Status::InvalidArgument;
        }
        if (!is_aligned(iova, kPage4K) || !is_aligned(size, kPage4K)) {
            return Status::Misaligned;
        }
        std::uint64_t end = 0ULL;
        if (!checked_add_size(iova, size, end)) {
            return Status::SizeOverflow;
        }
        if (iova >= guest_limit() || end > guest_limit()) {
            return Status::AddressOutOfRange;
        }
        return Status::Ok;
    }

    Status validate_physical_range(std::uint64_t hpa,
                                   std::uint64_t size) const noexcept {
        if (!is_aligned(hpa, kPage4K)) {
            return Status::Misaligned;
        }
        std::uint64_t end = 0ULL;
        if (!checked_add_size(hpa, size, end)) {
            return Status::SizeOverflow;
        }
        if (hpa >= physical_limit() || end > physical_limit()) {
            return Status::AddressOutOfRange;
        }
        return Status::Ok;
    }

    Status allocate_table(PageLevel level,
                          std::unique_ptr<TablePage>& page) {
        std::uint64_t frame = 0ULL;
        bool reused = false;
        if (!free_frames_.empty()) {
            frame = free_frames_.back();
            free_frames_.pop_back();
            reused = true;
        } else {
            if (next_frame_ >= physical_limit()) {
                return Status::NoMemory;
            }
            frame = next_frame_;
            std::uint64_t next = 0ULL;
            if (!checked_add(next_frame_, kPage4K, next)) {
                next = next_frame_;
            }
            std::uint64_t table_address = 0ULL;
            if (!checked_add(frame, kPage4K, table_address) ||
                table_address > physical_limit()) {
                return Status::NoMemory;
            }
            next_frame_ = next;
        }

        std::uint64_t table_address = 0ULL;
        if (!checked_add(frame, kPage4K, table_address) ||
            table_address > physical_limit()) {
            if (reused) {
                free_frames_.push_back(frame);
            }
            return Status::NoMemory;
        }

        try {
            page = std::unique_ptr<TablePage>(new TablePage(level, frame));
        } catch (const std::bad_alloc&) {
            if (reused) {
                free_frames_.push_back(frame);
            }
            return Status::NoMemory;
        }

        ++live_page_tables_;
        ++total_allocations_;
        return Status::Ok;
    }

    Status ensure_child(TablePage* parent, std::size_t index,
                        TablePage*& child) {
        if (parent->children[index]) {
            child = parent->children[index].get();
            return Status::Ok;
        }

        std::unique_ptr<TablePage> allocated;
        Status status = allocate_table(
            static_cast<PageLevel>(static_cast<unsigned>(parent->level) - 1U),
            allocated);
        if (status != Status::Ok) {
            return status;
        }

        parent->children[index] = std::move(allocated);
        parent->entries[index] =
            encode_table(parent->children[index]->frame);
        child = parent->children[index].get();
        return Status::Ok;
    }

    Status decode_entry_fields(std::uint64_t raw, PageLevel level,
                               EntryFields& fields) const noexcept {
        fields = EntryFields{};
        fields.reserved_bits = raw & ~kEntryPermittedMask;
        fields.permissions = permissions_from_bits(raw);
        fields.present = (raw & (kEntryRead | kEntryWrite)) != 0ULL;
        fields.large_page = (raw & kEntryPageSize) != 0ULL;
        fields.write_without_read =
            !fields.permissions.read && fields.permissions.write;
        fields.physical_address = raw & kEntryAddressMask;

        if (fields.reserved_bits != 0ULL) {
            return Status::ReservedBits;
        }
        if (fields.write_without_read && !config_.allow_write_only) {
            return Status::WriteWithoutRead;
        }
        if (fields.large_page &&
            (level == PageLevel::Pml4 || level == PageLevel::Pt)) {
            return Status::InvalidPageSize;
        }

        std::uint64_t entry_page_size = level_size(level);
        if (fields.large_page && level == PageLevel::Pt) {
            return Status::InvalidPageSize;
        }
        if (!fields.large_page) {
            entry_page_size = kPage4K;
        }
        if (!is_aligned(fields.physical_address, entry_page_size)) {
            return Status::Misaligned;
        }

        std::uint64_t end = 0ULL;
        if (fields.physical_address >= physical_limit() ||
            !checked_add_size(fields.physical_address, entry_page_size, end) ||
            end > physical_limit()) {
            return Status::AddressOutOfRange;
        }
        if (!fields.present) {
            return Status::Ok;
        }
        return Status::Ok;
    }

    Status lookup_leaf(std::uint64_t iova, LeafView& result) const {
        result = LeafView{};
        const TablePage* page = root_.get();
        if (page == nullptr) {
            return Status::InternalError;
        }

        for (unsigned depth = 0U; depth < 4U; ++depth) {
            PageLevel level = page->level;
            std::size_t index =
                static_cast<std::size_t>(level_index(iova, level));
            std::uint64_t raw = page->entries[index];
            if (raw == 0ULL) {
                result.status = Status::NotMapped;
                return Status::Ok;
            }

            EntryFields fields;
            Status status = decode_entry_fields(raw, level, fields);
            if (status != Status::Ok) {
                result.status = status;
                return status;
            }
            if (!fields.present) {
                result.status = Status::NotMapped;
                return Status::Ok;
            }

            bool leaf = (level == PageLevel::Pt) || fields.large_page;
            if (leaf) {
                std::uint64_t leaf_size = level_size(level);
                result.status = Status::Ok;
                result.found = true;
                result.parent = const_cast<TablePage*>(page);
                result.index = index;
                result.level = level;
                result.page_size = leaf_size;
                result.iova_base = align_down(iova, leaf_size);
                result.hpa_base = fields.physical_address;
                result.raw_entry = raw;
                result.permissions = fields.permissions;
                return Status::Ok;
            }

            if (page->children[index] == nullptr) {
                result.status = Status::InternalError;
                return Status::InternalError;
            }
            page = page->children[index].get();
        }

        result.status = Status::InternalError;
        return Status::InternalError;
    }

    Status detect_overlap(const TablePage* page, std::uint64_t iova,
                          std::uint64_t size) const {
        PageLevel level = page->level;
        std::uint64_t last = iova + size - 1ULL;
        std::uint64_t first_index = level_index(iova, level);
        std::uint64_t last_index = level_index(last, level);

        for (std::uint64_t raw_index = first_index;
             raw_index <= last_index; ++raw_index) {
            std::size_t index = static_cast<std::size_t>(raw_index);
            std::uint64_t raw = page->entries[index];
            if (raw == 0ULL) {
                continue;
            }

            EntryFields fields;
            Status status = decode_entry_fields(raw, level, fields);
            if (status != Status::Ok) {
                return status;
            }
            if (!fields.present) {
                continue;
            }

            bool leaf = (level == PageLevel::Pt) || fields.large_page;
            if (leaf) {
                return Status::Overlap;
            }
            if (page->children[index] == nullptr) {
                return Status::InternalError;
            }

            PageLevel child_level = static_cast<PageLevel>(
                static_cast<unsigned>(level) - 1U);
            std::uint64_t child_region_size =
                level_size(child_level) * kEntriesPerTable;
            std::uint64_t child_base =
                align_down(iova, child_region_size);
            std::uint64_t child_end = child_base + child_region_size;
            std::uint64_t query_end = iova + size;
            std::uint64_t overlap_start = std::max(iova, child_base);
            std::uint64_t overlap_end = std::min(query_end, child_end);
            if (overlap_start < overlap_end) {
                status = detect_overlap(page->children[index].get(),
                                        overlap_start,
                                        overlap_end - overlap_start);
                if (status != Status::Ok) {
                    return status;
                }
            }
        }
        return Status::Ok;
    }

    Status require_range_mapped(const TablePage* page, std::uint64_t iova,
                                std::uint64_t size) const {
        PageLevel level = page->level;
        std::uint64_t last = iova + size - 1ULL;
        std::uint64_t first_index = level_index(iova, level);
        std::uint64_t last_index = level_index(last, level);

        for (std::uint64_t raw_index = first_index;
             raw_index <= last_index; ++raw_index) {
            std::size_t index = static_cast<std::size_t>(raw_index);
            std::uint64_t raw = page->entries[index];
            if (raw == 0ULL) {
                return Status::NotMapped;
            }

            EntryFields fields;
            Status status = decode_entry_fields(raw, level, fields);
            if (status != Status::Ok) {
                return status;
            }
            if (!fields.present) {
                return Status::NotMapped;
            }

            bool leaf = (level == PageLevel::Pt) || fields.large_page;
            if (leaf) {
                continue;
            }
            if (page->children[index] == nullptr) {
                return Status::InternalError;
            }

            PageLevel child_level = static_cast<PageLevel>(
                static_cast<unsigned>(level) - 1U);
            std::uint64_t child_region_size =
                level_size(child_level) * kEntriesPerTable;
            std::uint64_t child_base =
                align_down(iova, child_region_size);
            std::uint64_t child_end = child_base + child_region_size;
            std::uint64_t query_end = iova + size;
            std::uint64_t overlap_start = std::max(iova, child_base);
            std::uint64_t overlap_end = std::min(query_end, child_end);
            if (overlap_start < overlap_end) {
                status = require_range_mapped(page->children[index].get(),
                                              overlap_start,
                                              overlap_end - overlap_start);
                if (status != Status::Ok) {
                    return status;
                }
            }
        }
        return Status::Ok;
    }

    Status insert_range(TablePage* page, std::uint64_t iova,
                        std::uint64_t hpa, std::uint64_t size,
                        Permissions permissions) {
        while (size != 0ULL) {
            PageLevel level = page->level;
            std::uint64_t covered = level_size(level);
            std::size_t index =
                static_cast<std::size_t>(level_index(iova, level));
            std::uint64_t region_base = align_down(iova, covered);
            std::uint64_t region_end = region_base + covered;
            std::uint64_t chunk_end = std::min(iova + size, region_end);
            std::uint64_t chunk_size = chunk_end - iova;

            if (level == PageLevel::Pt) {
                page->entries[index] = encode_leaf(hpa, permissions, false);
            } else if ((level == PageLevel::Pd ||
                        level == PageLevel::Pdpt) &&
                       iova == region_base && chunk_size == covered &&
                       is_aligned(hpa, covered)) {
                page->entries[index] = encode_leaf(hpa, permissions, true);
            } else {
                TablePage* child = nullptr;
                Status status = ensure_child(page, index, child);
                if (status != Status::Ok) {
                    return status;
                }
                status = insert_range(child, iova, hpa, chunk_size,
                                      permissions);
                if (status != Status::Ok) {
                    return status;
                }
            }

            iova += chunk_size;
            hpa += chunk_size;
            size -= chunk_size;
        }
        return Status::Ok;
    }

    bool table_is_empty(const TablePage* page) const noexcept {
        for (std::size_t index = 0U; index < kEntriesPerTable; ++index) {
            if (page->entries[index] != 0ULL || page->children[index]) {
                return false;
            }
        }
        return true;
    }

    Status split_leaf(TablePage* parent, std::size_t index,
                      TablePage*& child) {
        if (parent->level == PageLevel::Pt) {
            return Status::InternalError;
        }

        EntryFields fields;
        Status status = decode_entry_fields(parent->entries[index],
                                            parent->level, fields);
        if (status != Status::Ok || !fields.present) {
            return status == Status::Ok ? Status::InternalError : status;
        }

        std::unique_ptr<TablePage> allocated;
        PageLevel child_level =
            static_cast<PageLevel>(static_cast<unsigned>(parent->level) - 1U);
        status = allocate_table(child_level, allocated);
        if (status != Status::Ok) {
            return status;
        }

        std::uint64_t child_page_size = level_size(child_level);
        bool child_is_large = child_level != PageLevel::Pt;
        for (std::size_t entry_index = 0U;
             entry_index < kEntriesPerTable; ++entry_index) {
            std::uint64_t offset =
                static_cast<std::uint64_t>(entry_index) * child_page_size;
            allocated->entries[entry_index] =
                encode_leaf(fields.physical_address + offset,
                            fields.permissions, child_is_large);
        }

        child = allocated.get();
        parent->children[index] = std::move(allocated);
        parent->entries[index] =
            encode_table(parent->children[index]->frame);
        return Status::Ok;
    }

    void retire_child(TablePage* parent, std::size_t index,
                      std::vector<std::unique_ptr<TablePage>>& retired) {
        if (!parent->children[index]) {
            parent->entries[index] = 0ULL;
            return;
        }
        retired.push_back(std::move(parent->children[index]));
        parent->entries[index] = 0ULL;
        --live_page_tables_;
    }

    Status remove_range(
        TablePage* page, std::uint64_t iova, std::uint64_t size,
        std::vector<std::unique_ptr<TablePage>>& retired,
        std::vector<ReleasedHpaRange>& data_ranges) {
        while (size != 0ULL) {
            PageLevel level = page->level;
            std::uint64_t covered = level_size(level);
            std::size_t index =
                static_cast<std::size_t>(level_index(iova, level));
            std::uint64_t region_base = align_down(iova, covered);
            std::uint64_t region_end = region_base + covered;
            std::uint64_t chunk_end = std::min(iova + size, region_end);
            std::uint64_t chunk_size = chunk_end - iova;
            std::uint64_t raw = page->entries[index];

            EntryFields fields;
            Status status = decode_entry_fields(raw, level, fields);
            if (status != Status::Ok || !fields.present) {
                return status == Status::Ok ? Status::NotMapped : status;
            }

            bool leaf = (level == PageLevel::Pt) || fields.large_page;
            if (leaf) {
                if (iova == region_base && chunk_size == covered) {
                    page->entries[index] = 0ULL;
                    ReleasedHpaRange released;
                    released.hpa = fields.physical_address;
                    released.size = covered;
                    data_ranges.push_back(released);
                } else {
                    TablePage* child = nullptr;
                    status = split_leaf(page, index, child);
                    if (status != Status::Ok) {
                        return status;
                    }
                    status = remove_range(child, iova, chunk_size, retired,
                                          data_ranges);
                    if (status != Status::Ok) {
                        return status;
                    }
                    if (table_is_empty(child)) {
                        retire_child(page, index, retired);
                    }
                }
            } else {
                if (page->children[index] == nullptr) {
                    return Status::InternalError;
                }
                TablePage* child = page->children[index].get();
                status = remove_range(child, iova, chunk_size, retired,
                                      data_ranges);
                if (status != Status::Ok) {
                    return status;
                }
                if (table_is_empty(child)) {
                    retire_child(page, index, retired);
                }
            }

            iova += chunk_size;
            size -= chunk_size;
        }
        return Status::Ok;
    }

    Status apply_permissions(TablePage* page, std::uint64_t iova,
                             std::uint64_t size, Permissions permissions,
                             bool& changed) {
        while (size != 0ULL) {
            PageLevel level = page->level;
            std::uint64_t covered = level_size(level);
            std::size_t index =
                static_cast<std::size_t>(level_index(iova, level));
            std::uint64_t region_base = align_down(iova, covered);
            std::uint64_t region_end = region_base + covered;
            std::uint64_t chunk_end = std::min(iova + size, region_end);
            std::uint64_t chunk_size = chunk_end - iova;

            EntryFields fields;
            Status status = decode_entry_fields(page->entries[index], level,
                                                fields);
            if (status != Status::Ok || !fields.present) {
                return status == Status::Ok ? Status::NotMapped : status;
            }

            bool leaf = (level == PageLevel::Pt) || fields.large_page;
            if (leaf) {
                if (fields.permissions == permissions) {
                    iova += chunk_size;
                    size -= chunk_size;
                    continue;
                }
                if (iova == region_base && chunk_size == covered) {
                    page->entries[index] =
                        encode_leaf(fields.physical_address, permissions,
                                    fields.large_page);
                    changed = true;
                } else {
                    TablePage* child = nullptr;
                    status = split_leaf(page, index, child);
                    if (status != Status::Ok) {
                        return status;
                    }
                    status = apply_permissions(child, iova, chunk_size,
                                               permissions, changed);
                    if (status != Status::Ok) {
                        return status;
                    }
                }
            } else {
                if (page->children[index] == nullptr) {
                    return Status::InternalError;
                }
                status = apply_permissions(page->children[index].get(), iova,
                                           chunk_size, permissions, changed);
                if (status != Status::Ok) {
                    return status;
                }
            }

            iova += chunk_size;
            size -= chunk_size;
        }
        return Status::Ok;
    }

    static bool entries_form_large_page(const TablePage* child,
                                        std::uint64_t& base,
        Permissions& permissions) {
        if (child->level == PageLevel::Pt) {
            base = 0ULL;
            bool first = true;
            for (std::size_t index = 0U; index < kEntriesPerTable; ++index) {
                std::uint64_t raw = child->entries[index];
                if (raw == 0ULL || (raw & kEntryPageSize) != 0ULL) {
                    return false;
                }
                std::uint64_t address = raw & kEntryAddressMask;
                Permissions entry_permissions = permissions_from_bits(raw);
                if (first) {
                    if (!is_aligned(address, kPage2M)) {
                        return false;
                    }
                    base = address;
                    permissions = entry_permissions;
                    first = false;
                } else if (address !=
                               base + static_cast<std::uint64_t>(index) *
                                          kPage4K ||
                           entry_permissions != permissions) {
                    return false;
                }
            }
            return true;
        }

        if (child->level == PageLevel::Pd) {
            bool first = true;
            for (std::size_t index = 0U; index < kEntriesPerTable; ++index) {
                std::uint64_t raw = child->entries[index];
                if (raw == 0ULL || (raw & kEntryPageSize) == 0ULL) {
                    return false;
                }
                std::uint64_t address = raw & kEntryAddressMask;
                Permissions entry_permissions = permissions_from_bits(raw);
                if (first) {
                    if (!is_aligned(address, kPage1G)) {
                        return false;
                    }
                    base = address;
                    permissions = entry_permissions;
                    first = false;
                } else if (address !=
                               base + static_cast<std::uint64_t>(index) *
                                          kPage2M ||
                           entry_permissions != permissions) {
                    return false;
                }
            }
            return true;
        }

        return false;
    }

    void promote_tree(TablePage* page,
                      std::vector<std::unique_ptr<TablePage>>& retired) {
        for (std::size_t index = 0U; index < kEntriesPerTable; ++index) {
            if (page->children[index]) {
                promote_tree(page->children[index].get(), retired);
            }
        }

        if (page->level != PageLevel::Pd &&
            page->level != PageLevel::Pdpt) {
            return;
        }

        std::uint64_t promoted_size = level_size(page->level);
        for (std::size_t index = 0U; index < kEntriesPerTable; ++index) {
            TablePage* child = page->children[index].get();
            if (child == nullptr) {
                continue;
            }

            std::uint64_t base = 0ULL;
            Permissions permissions;
            if (!entries_form_large_page(child, base, permissions)) {
                continue;
            }
            if (!is_aligned(base, promoted_size)) {
                continue;
            }

            page->entries[index] = encode_leaf(base, permissions, true);
            retired.push_back(std::move(page->children[index]));
            --live_page_tables_;
        }
    }

    Status commit_change(std::uint64_t iova, std::uint64_t size,
                         bool mapping_changed,
                         std::vector<std::unique_ptr<TablePage>>& retired,
                         std::vector<ReleasedHpaRange>& data_ranges) {
        std::uint64_t data_bytes = 0ULL;
        for (const ReleasedHpaRange& range : data_ranges) {
            data_bytes += range.size;
        }
        if (mapping_changed) {
            std::uint64_t sequence = enqueue_page_invalidation(iova, size);
            if (sequence == 0ULL) {
                return Status::InternalError;
            }
            if (config_.invalidate_iotlb_on_update) {
                Command& command = commands_.back();
                invalidate_range_impl(command.iova, command.size);
                command.state = InvalidationState::Applied;
            }
        }

        if (!retired.empty() || data_bytes != 0ULL) {
            std::uint64_t wait_sequence = enqueue_inv_wait();
            for (std::unique_ptr<TablePage>& page : retired) {
                PendingFrame pending;
                pending.wait_sequence = wait_sequence;
                pending.page = std::move(page);
                pending_frames_.push_back(std::move(pending));
            }
            if (data_bytes != 0ULL) {
                PendingData pending;
                pending.wait_sequence = wait_sequence;
                pending.bytes = data_bytes;
                pending.ranges = std::move(data_ranges);
                pending_data_.push_back(pending);
            }
            if (config_.invalidate_iotlb_on_update) {
                commands_.back().state = InvalidationState::WaitPending;
            }
        }
        return Status::Ok;
    }

    std::uint64_t enqueue_page_invalidation(std::uint64_t iova,
                                            std::uint64_t size) {
        std::uint64_t end = 0ULL;
        if (size == 0ULL || iova >= guest_limit() ||
            !checked_add_size(iova, size, end) || end > guest_limit()) {
            return 0ULL;
        }
        Command command;
        command.sequence = next_sequence_++;
        command.kind = InvalidationKind::PageSelective;
        command.iova = iova;
        command.size = size;
        commands_.push_back(command);
        return command.sequence;
    }

    std::uint64_t enqueue_domain_invalidation() {
        Command command;
        command.sequence = next_sequence_++;
        command.kind = InvalidationKind::DomainSelective;
        commands_.push_back(command);
        return command.sequence;
    }

    std::uint64_t enqueue_inv_wait() {
        Command command;
        command.sequence = next_sequence_++;
        command.kind = InvalidationKind::Wait;
        commands_.push_back(command);
        last_wait_sequence_ = command.sequence;
        return command.sequence;
    }

    bool cache_lookup(std::uint64_t iova, CacheEntry& entry) {
        for (auto iterator = cache_.begin(); iterator != cache_.end();
             ++iterator) {
            std::uint64_t end = iterator->iova_base + iterator->page_size;
            if (iova >= iterator->iova_base && iova < end) {
                entry = *iterator;
                cache_.erase(iterator);
                cache_.push_front(entry);
                ++iotlb_stats_.hits;
                return true;
            }
        }
        ++iotlb_stats_.misses;
        return false;
    }

    void cache_fill(const LeafView& leaf) {
        if (config_.iotlb_capacity == 0U) {
            return;
        }
        if (cache_.size() >= config_.iotlb_capacity) {
            cache_.pop_back();
            ++iotlb_stats_.evictions;
        }
        CacheEntry entry;
        entry.iova_base = leaf.iova_base;
        entry.hpa_base = leaf.hpa_base;
        entry.page_size = leaf.page_size;
        entry.permissions = leaf.permissions;
        cache_.push_front(entry);
        ++iotlb_stats_.fills;
    }

    void invalidate_range_impl(std::uint64_t iova,
                               std::uint64_t size) noexcept {
        if (size == 0ULL) {
            return;
        }
        std::uint64_t end = 0ULL;
        if (!checked_add_size(iova, size, end)) {
            end = std::numeric_limits<std::uint64_t>::max();
        }
        for (auto iterator = cache_.begin(); iterator != cache_.end();) {
            std::uint64_t entry_end =
                iterator->iova_base + iterator->page_size;
            bool overlaps = iterator->iova_base < end && iova < entry_end;
            if (overlaps) {
                iterator = cache_.erase(iterator);
            } else {
                ++iterator;
            }
        }
        ++iotlb_stats_.invalidations;
    }

    void invalidate_domain_impl() noexcept {
        cache_.clear();
        ++iotlb_stats_.invalidations;
    }

    Status process_queue() {
        for (Command& command : commands_) {
            if (command.state != InvalidationState::Queued) {
                continue;
            }
            switch (command.kind) {
                case InvalidationKind::PageSelective:
                    invalidate_range_impl(command.iova, command.size);
                    command.state = InvalidationState::Applied;
                    break;
                case InvalidationKind::DomainSelective:
                    invalidate_domain_impl();
                    command.state = InvalidationState::Applied;
                    break;
                case InvalidationKind::Wait:
                    command.state = InvalidationState::WaitPending;
                    break;
            }
        }
        return Status::Ok;
    }

    void release_completed(std::uint64_t completed_sequence) {
        for (auto iterator = pending_frames_.begin();
             iterator != pending_frames_.end();) {
            if (iterator->wait_sequence <= completed_sequence) {
                free_frames_.push_back(iterator->page->frame);
                iterator = pending_frames_.erase(iterator);
                ++total_releases_;
            } else {
                ++iterator;
            }
        }

        for (auto iterator = pending_data_.begin();
             iterator != pending_data_.end();) {
            if (iterator->wait_sequence <= completed_sequence) {
                completed_data_release_bytes_ += iterator->bytes;
                for (ReleasedHpaRange& range : iterator->ranges) {
                    released_data_ranges_.push_back(range);
                }
                iterator = pending_data_.erase(iterator);
            } else {
                ++iterator;
            }
        }
    }

    Status validate_table_page(const TablePage* page) const {
        if (page == nullptr) {
            return Status::InternalError;
        }
        for (std::size_t index = 0U; index < kEntriesPerTable; ++index) {
            std::uint64_t raw = page->entries[index];
            const TablePage* child = page->children[index].get();
            if (raw == 0ULL) {
                if (child != nullptr) {
                    return Status::InternalError;
                }
                continue;
            }

            EntryFields fields;
            Status status = decode_entry_fields(raw, page->level, fields);
            if (status != Status::Ok) {
                return status;
            }
            bool leaf = (page->level == PageLevel::Pt) || fields.large_page;
            if (leaf) {
                if (child != nullptr) {
                    return Status::InternalError;
                }
                continue;
            }
            if (!fields.present) {
                if (child != nullptr) {
                    return Status::InternalError;
                }
                continue;
            }
            if (page->level == PageLevel::Pt || child == nullptr) {
                return Status::InternalError;
            }
            if (child->level !=
                static_cast<PageLevel>(
                    static_cast<unsigned>(page->level) - 1U)) {
                return Status::InternalError;
            }
            if (child->frame != fields.physical_address) {
                return Status::InternalError;
            }
            status = validate_table_page(child);
            if (status != Status::Ok) {
                return status;
            }
        }
        return Status::Ok;
    }

    Config config_;
    Status initialization_status_ = Status::InvalidConfiguration;
    std::unique_ptr<TablePage> root_;
    std::uint64_t next_frame_ = 0ULL;
    std::vector<std::uint64_t> free_frames_;
    std::vector<PendingFrame> pending_frames_;
    std::vector<PendingData> pending_data_;
    std::uint64_t live_page_tables_ = 0ULL;
    std::uint64_t total_allocations_ = 0ULL;
    std::uint64_t total_releases_ = 0ULL;
    std::uint64_t completed_data_release_bytes_ = 0ULL;
    std::vector<ReleasedHpaRange> released_data_ranges_;
    std::list<CacheEntry> cache_;
    IotlbStats iotlb_stats_;
    std::vector<Command> commands_;
    std::uint64_t next_sequence_ = 1ULL;
    std::uint64_t last_wait_sequence_ = 0ULL;
};

Slpt::Slpt(Config config)
    : impl_(new Impl(config)) {}

Slpt::~Slpt() = default;
Slpt::Slpt(Slpt&&) noexcept = default;
Slpt& Slpt::operator=(Slpt&&) noexcept = default;

const Config& Slpt::config() const noexcept {
    return impl_->config_;
}

Status Slpt::initialization_status() const noexcept {
    return impl_->initialization_status_;
}

std::uint64_t Slpt::encode_leaf(std::uint64_t hpa,
                                Permissions permissions,
                                bool large_page) noexcept {
    std::uint64_t entry = (hpa & kEntryAddressMask) |
                          permission_bits(permissions);
    if (large_page) {
        entry |= kEntryPageSize;
    }
    return entry;
}

std::uint64_t Slpt::encode_table(std::uint64_t table_hpa) noexcept {
    return (table_hpa & kEntryAddressMask) | kEntryRead | kEntryWrite;
}

std::uint64_t Slpt::entry_physical_address(std::uint64_t entry) noexcept {
    return entry & kEntryAddressMask;
}

std::uint64_t Slpt::page_size(PageLevel level) noexcept {
    return level_size(level);
}

Status Slpt::map(std::uint64_t iova, std::uint64_t hpa,
                 std::uint64_t size, Permissions permissions) {
    if (initialization_status() != Status::Ok) {
        return initialization_status();
    }
    Status status = impl_->validate_guest_range(iova, size);
    if (status != Status::Ok) {
        return status;
    }
    status = impl_->validate_physical_range(hpa, size);
    if (status != Status::Ok) {
        return status;
    }
    status = impl_->validate_permissions(permissions);
    if (status != Status::Ok) {
        return status;
    }
    status = impl_->detect_overlap(impl_->root_.get(), iova, size);
    if (status != Status::Ok) {
        return status;
    }

    status = impl_->insert_range(impl_->root_.get(), iova, hpa, size,
                                 permissions);
    if (status != Status::Ok) {
        return status;
    }

    std::vector<std::unique_ptr<Impl::TablePage>> retired;
    impl_->promote_tree(impl_->root_.get(), retired);
    std::vector<ReleasedHpaRange> no_data_ranges;
    return impl_->commit_change(iova, size, true, retired, no_data_ranges);
}

Status Slpt::unmap(std::uint64_t iova, std::uint64_t size) {
    if (initialization_status() != Status::Ok) {
        return initialization_status();
    }
    Status status = impl_->validate_guest_range(iova, size);
    if (status != Status::Ok) {
        return status;
    }
    status = impl_->require_range_mapped(impl_->root_.get(), iova, size);
    if (status != Status::Ok) {
        return status;
    }

    std::vector<std::unique_ptr<Impl::TablePage>> retired;
    std::vector<ReleasedHpaRange> data_ranges;
    status = impl_->remove_range(impl_->root_.get(), iova, size, retired,
                                 data_ranges);
    if (status != Status::Ok) {
        return status;
    }
    return impl_->commit_change(iova, size, true, retired, data_ranges);
}

Status Slpt::protect(std::uint64_t iova, std::uint64_t size,
                     Permissions permissions) {
    if (initialization_status() != Status::Ok) {
        return initialization_status();
    }
    Status status = impl_->validate_guest_range(iova, size);
    if (status != Status::Ok) {
        return status;
    }
    status = impl_->validate_permissions(permissions);
    if (status != Status::Ok) {
        return status;
    }
    status = impl_->require_range_mapped(impl_->root_.get(), iova, size);
    if (status != Status::Ok) {
        return status;
    }

    bool changed = false;
    status = impl_->apply_permissions(impl_->root_.get(), iova, size,
                                      permissions, changed);
    if (status != Status::Ok) {
        return status;
    }
    if (!changed) {
        return Status::Ok;
    }

    std::vector<std::unique_ptr<Impl::TablePage>> retired;
    std::vector<ReleasedHpaRange> no_data_ranges;
    return impl_->commit_change(iova, size, true, retired, no_data_ranges);
}

Translation Slpt::translate(std::uint64_t iova, AccessType access,
                            std::uint64_t length) {
    Translation result;
    result.iova = iova;
    result.fault_iova = iova;

    if (initialization_status() != Status::Ok) {
        result.status = initialization_status();
        result.fault = DmaFault::InvalidRequest;
        return result;
    }
    if (length == 0ULL) {
        result.status = Status::InvalidArgument;
        result.fault = DmaFault::InvalidRequest;
        return result;
    }

    std::uint64_t end = 0ULL;
    if (!checked_add_size(iova, length, end)) {
        result.status = Status::SizeOverflow;
        result.fault = DmaFault::AddressOutOfRange;
        return result;
    }
    if (iova >= impl_->guest_limit() || end > impl_->guest_limit()) {
        result.status = Status::AddressOutOfRange;
        result.fault = DmaFault::AddressOutOfRange;
        return result;
    }

    bool have_previous = false;
    std::uint64_t expected_hpa = 0ULL;
    std::uint64_t cursor = iova;
    bool first = true;

    while (cursor < end) {
        Impl::CacheEntry cached;
        bool cache_hit = impl_->cache_lookup(cursor, cached);
        std::uint64_t segment_iova_base = 0ULL;
        std::uint64_t segment_hpa_base = 0ULL;
        std::uint64_t segment_size = 0ULL;
        Permissions segment_permissions;

        if (cache_hit) {
            segment_iova_base = cached.iova_base;
            segment_hpa_base = cached.hpa_base;
            segment_size = cached.page_size;
            segment_permissions = cached.permissions;
        } else {
            Impl::LeafView leaf;
            Status status = impl_->lookup_leaf(cursor, leaf);
            if (status != Status::Ok) {
                result.status = status;
                result.fault = DmaFault::ReservedBitViolation;
                if (status == Status::WriteWithoutRead) {
                    result.fault = DmaFault::WriteWithoutRead;
                } else if (status == Status::AddressOutOfRange) {
                    result.fault = DmaFault::AddressOutOfRange;
                }
                result.fault_iova = cursor;
                return result;
            }
            if (!leaf.found) {
                result.status = Status::NotMapped;
                result.fault = DmaFault::NotPresent;
                result.fault_iova = cursor;
                result.fault_page_size = kPage4K;
                return result;
            }
            segment_iova_base = leaf.iova_base;
            segment_hpa_base = leaf.hpa_base;
            segment_size = leaf.page_size;
            segment_permissions = leaf.permissions;
            impl_->cache_fill(leaf);
        }

        std::uint64_t physical =
            segment_hpa_base + (cursor - segment_iova_base);
        std::uint64_t segment_end =
            segment_iova_base + segment_size;
        std::uint64_t consume_end = std::min(end, segment_end);
        std::uint64_t consume = consume_end - cursor;

        bool allowed = true;
        DmaFault permission_fault = DmaFault::None;
        Status permission_status = Status::Ok;
        if (access == AccessType::Write && !segment_permissions.write) {
            allowed = false;
            permission_fault = DmaFault::WriteNotAllowed;
            permission_status = Status::PermissionDenied;
        } else if (access == AccessType::Write &&
                   !segment_permissions.read &&
                   !impl_->config_.allow_write_only) {
            allowed = false;
            permission_fault = DmaFault::WriteWithoutRead;
            permission_status = Status::WriteWithoutRead;
        } else if (access == AccessType::Read &&
                   !segment_permissions.read) {
            allowed = false;
            permission_fault = DmaFault::ReadNotAllowed;
            permission_status = Status::PermissionDenied;
        }

        if (!allowed) {
            result.status = permission_status;
            result.fault = permission_fault;
            result.fault_iova = cursor;
            result.fault_hpa = physical;
            result.fault_page_size = segment_size;
            return result;
        }

        if (impl_->config_.require_dma_continuity && have_previous &&
            physical != expected_hpa) {
            result.status = Status::Discontinuous;
            result.fault = DmaFault::Discontinuous;
            result.fault_iova = cursor;
            result.fault_hpa = physical;
            result.fault_page_size = segment_size;
            return result;
        }

        if (first) {
            result.hpa = physical;
            first = false;
        }
        have_previous = true;
        expected_hpa = physical + consume;
        result.translated_length += consume;
        cursor += consume;
    }

    result.status = Status::Ok;
    result.fault = DmaFault::None;
    result.fault_iova = 0ULL;
    return result;
}

Status Slpt::query(std::uint64_t iova, MappingInfo& info) const {
    info = MappingInfo{};
    if (initialization_status() != Status::Ok) {
        info.status = initialization_status();
        return info.status;
    }
    if (iova >= impl_->guest_limit()) {
        info.status = Status::AddressOutOfRange;
        return info.status;
    }

    Impl::LeafView leaf;
    Status status = impl_->lookup_leaf(iova, leaf);
    if (status != Status::Ok) {
        info.status = status;
        return status;
    }
    if (!leaf.found) {
        info.status = Status::NotMapped;
        info.iova_base = align_down(iova, kPage4K);
        info.page_size = kPage4K;
        return Status::NotMapped;
    }

    info.present = true;
    info.status = Status::Ok;
    info.level = leaf.level;
    info.iova_base = leaf.iova_base;
    info.hpa_base = leaf.hpa_base;
    info.page_size = leaf.page_size;
    info.raw_entry = leaf.raw_entry;
    info.permissions = leaf.permissions;
    return Status::Ok;
}

Status Slpt::validate_entry(std::uint64_t entry, PageLevel level,
                            EntryFields* fields) const {
    EntryFields decoded;
    Status status = impl_->decode_entry_fields(entry, level, decoded);
    if (fields != nullptr) {
        *fields = decoded;
    }
    return status;
}

Status Slpt::validate_page_tables() const {
    if (initialization_status() != Status::Ok) {
        return initialization_status();
    }
    return impl_->validate_table_page(impl_->root_.get());
}

std::uint64_t Slpt::queue_page_invalidation(std::uint64_t iova,
                                            std::uint64_t size) {
    if (initialization_status() != Status::Ok) {
        return 0ULL;
    }
    return impl_->enqueue_page_invalidation(iova, size);
}

std::uint64_t Slpt::queue_domain_invalidation() {
    if (initialization_status() != Status::Ok) {
        return 0ULL;
    }
    return impl_->enqueue_domain_invalidation();
}

std::uint64_t Slpt::queue_inv_wait() {
    if (initialization_status() != Status::Ok) {
        return 0ULL;
    }
    return impl_->enqueue_inv_wait();
}

Status Slpt::process_invalidation_queue() {
    if (initialization_status() != Status::Ok) {
        return initialization_status();
    }
    return impl_->process_queue();
}

Status Slpt::complete_inv_wait(std::uint64_t wait_sequence) {
    if (initialization_status() != Status::Ok) {
        return initialization_status();
    }
    if (wait_sequence == 0ULL) {
        wait_sequence = impl_->last_wait_sequence_;
    }
    if (wait_sequence == 0ULL) {
        return Status::InvalidArgument;
    }

    bool exact_wait_found = false;
    for (const Impl::Command& command : impl_->commands_) {
        if (command.kind == InvalidationKind::Wait &&
            command.sequence == wait_sequence) {
            exact_wait_found = true;
            break;
        }
    }
    if (!exact_wait_found) {
        return Status::InvalidArgument;
    }

    Status status = impl_->process_queue();
    if (status != Status::Ok) {
        return status;
    }

    bool found = false;
    for (Impl::Command& command : impl_->commands_) {
        if (command.kind != InvalidationKind::Wait ||
            command.sequence > wait_sequence) {
            continue;
        }
        found = true;
        if (command.state == InvalidationState::WaitPending ||
            command.state == InvalidationState::Queued) {
            command.state = InvalidationState::Completed;
        }
    }
    if (!found) {
        return Status::InvalidArgument;
    }

    impl_->release_completed(wait_sequence);
    return Status::Ok;
}

Status Slpt::complete_all_inv_waits() {
    if (initialization_status() != Status::Ok) {
        return initialization_status();
    }
    if (impl_->last_wait_sequence_ == 0ULL) {
        return Status::Ok;
    }
    return complete_inv_wait(impl_->last_wait_sequence_);
}

Status Slpt::fence_invalidations() {
    if (initialization_status() != Status::Ok) {
        return initialization_status();
    }
    Status status = impl_->process_queue();
    if (status != Status::Ok) {
        return status;
    }
    return complete_all_inv_waits();
}

std::size_t Slpt::pending_invalidation_count() const noexcept {
    std::size_t count = 0U;
    for (const Impl::Command& command : impl_->commands_) {
        if (command.state == InvalidationState::Queued ||
            command.state == InvalidationState::WaitPending) {
            ++count;
        }
    }
    return count;
}

std::uint64_t Slpt::last_inv_wait_sequence() const noexcept {
    return impl_->last_wait_sequence_;
}

bool Slpt::inv_wait_completed(std::uint64_t wait_sequence) const noexcept {
    for (const Impl::Command& command : impl_->commands_) {
        if (command.kind == InvalidationKind::Wait &&
            command.sequence == wait_sequence) {
            return command.state == InvalidationState::Completed;
        }
    }
    return false;
}

std::vector<InvalidationCommandInfo> Slpt::invalidation_commands() const {
    std::vector<InvalidationCommandInfo> result;
    result.reserve(impl_->commands_.size());
    for (const Impl::Command& command : impl_->commands_) {
        InvalidationCommandInfo info;
        info.sequence = command.sequence;
        info.kind = command.kind;
        info.state = command.state;
        info.iova = command.iova;
        info.size = command.size;
        result.push_back(info);
    }
    return result;
}

void Slpt::invalidate_iotlb_range(std::uint64_t iova,
                                  std::uint64_t size) noexcept {
    impl_->invalidate_range_impl(iova, size);
}

void Slpt::invalidate_iotlb_domain() noexcept {
    impl_->invalidate_domain_impl();
}

void Slpt::clear_iotlb() noexcept {
    impl_->cache_.clear();
}

std::size_t Slpt::iotlb_size() const noexcept {
    return impl_->cache_.size();
}

IotlbStats Slpt::iotlb_stats() const noexcept {
    return impl_->iotlb_stats_;
}

std::vector<IotlbEntryInfo> Slpt::iotlb_entries() const {
    std::vector<IotlbEntryInfo> result;
    result.reserve(impl_->cache_.size());
    for (const Impl::CacheEntry& entry : impl_->cache_) {
        IotlbEntryInfo info;
        info.iova_base = entry.iova_base;
        info.hpa_base = entry.hpa_base;
        info.page_size = entry.page_size;
        info.permissions = entry.permissions;
        result.push_back(info);
    }
    return result;
}

PagePoolStats Slpt::page_pool_stats() const noexcept {
    PagePoolStats stats;
    stats.live_page_tables = impl_->live_page_tables_;
    stats.free_frames = static_cast<std::uint64_t>(impl_->free_frames_.size());
    stats.pending_free_frames =
        static_cast<std::uint64_t>(impl_->pending_frames_.size());
    stats.total_allocations = impl_->total_allocations_;
    stats.total_releases = impl_->total_releases_;
    stats.pending_data_release_bytes = 0ULL;
    for (const Impl::PendingData& pending : impl_->pending_data_) {
        stats.pending_data_release_bytes += pending.bytes;
    }
    stats.completed_data_release_bytes =
        impl_->completed_data_release_bytes_;
    stats.pending_data_release_pages =
        stats.pending_data_release_bytes / kPage4K;
    stats.completed_data_release_pages =
        stats.completed_data_release_bytes / kPage4K;
    return stats;
}

std::vector<ReleasedHpaRange> Slpt::take_released_data_ranges() {
    std::vector<ReleasedHpaRange> released =
        std::move(impl_->released_data_ranges_);
    impl_->released_data_ranges_.clear();
    return released;
}

}  // namespace vtd
