#include "nvme/prp_sgl.hpp"

#include <algorithm>
#include <cstring>
#include <limits>
#include <unordered_set>
#include <utility>

namespace nvme {
namespace {

constexpr std::uint64_t kU64Max = std::numeric_limits<std::uint64_t>::max();
constexpr std::size_t kHardMaxSglChainDepth = 4096U;

bool checked_add(std::uint64_t left, std::uint64_t right,
                 std::uint64_t& result) noexcept {
    if (right > kU64Max - left) {
        return false;
    }
    result = left + right;
    return true;
}

std::uint64_t read_le64(const std::uint8_t* bytes) noexcept {
    std::uint64_t value = 0;
    for (unsigned int index = 0; index < 8U; ++index) {
        value |= static_cast<std::uint64_t>(bytes[index])
                 << (static_cast<unsigned int>(index) * 8U);
    }
    return value;
}

std::uint32_t read_le32(const std::uint8_t* bytes) noexcept {
    std::uint32_t value = 0;
    for (unsigned int index = 0; index < 4U; ++index) {
        value |= static_cast<std::uint32_t>(bytes[index])
                 << (static_cast<unsigned int>(index) * 8U);
    }
    return value;
}

Translation failed_translation(Status status, const char* message,
                               std::uint64_t logical_length,
                               std::uint64_t address = 0,
                               std::uint64_t logical_offset = 0) {
    Translation translation;
    translation.logical_length = logical_length;
    translation.error.status = status;
    translation.error.message = message;
    translation.error.address = address;
    translation.error.logical_offset = logical_offset;
    return translation;
}

Translation finished_translation(std::vector<DmaSegment> segments,
                                 std::uint64_t logical_length,
                                 bool coalesce) {
    if (!coalesce) {
        Translation translation;
        translation.segments = std::move(segments);
        translation.logical_length = logical_length;
        return translation;
    }
    return coalesce_segments(std::move(segments), logical_length);
}

class SglWalker {
public:
    SglWalker(const MemoryAccess& memory, std::uint64_t total_length,
              Direction direction, const SglOptions& options)
        : memory_(memory),
          total_length_(total_length),
          direction_(direction),
          options_(options) {}

    Translation walk(const std::uint8_t* root, std::size_t root_bytes) {
        if (root_bytes == 0U) {
            return fail(Status::INVALID_FIELD,
                        "SGL descriptor table must not be empty", 0, 0);
        }
        if (root == nullptr) {
            return fail(Status::INVALID_ARGUMENT,
                        "SGL descriptor pointer is null", 0, 0);
        }
        if ((root_bytes % 16U) != 0U) {
            return fail(Status::INVALID_FIELD,
                        "SGL descriptor table length is not a multiple of 16",
                        0, 0);
        }

        const Status status = walk_table(root, 0U, root_bytes, false, 0);
        if (status != Status::Ok) {
            return fail(status, error_message_, error_address_,
                        error_logical_offset_);
        }
        if (observed_length_ != total_length_) {
            return fail(Status::DATA_SGL_LENGTH_INVALID,
                        "SGL byte count does not match the command length", 0,
                        observed_length_);
        }

        return finished_translation(std::move(segments_), total_length_,
                                    options_.coalesce);
    }

private:
    Translation fail(Status status, const char* message, std::uint64_t address,
                     std::uint64_t logical_offset) const {
        return failed_translation(status, message, total_length_, address,
                                  logical_offset);
    }

    Status walk_table(const std::uint8_t* root, std::uint64_t table_address,
                      std::size_t table_bytes, bool final,
                      std::size_t chain_links) {
        if ((table_bytes % 16U) != 0U || table_bytes == 0U) {
            return set_error(Status::INVALID_FIELD,
                             "SGL segment length is not a positive multiple of 16",
                             table_address);
        }

        const std::size_t descriptor_count = table_bytes / 16U;
        for (std::size_t index = 0; index < descriptor_count; ++index) {
            if (descriptor_count_ >= options_.max_descriptors) {
                return set_error(Status::SGL_DESCRIPTOR_TYPE_INVALID,
                                 "SGL descriptor limit exceeded",
                                 table_address);
            }

            std::uint8_t bytes[16] = {};
            if (root != nullptr) {
                std::memcpy(bytes, root + index * 16U, sizeof(bytes));
            } else {
                std::uint64_t address = 0;
                if (!checked_add(table_address,
                                 static_cast<std::uint64_t>(index * 16U),
                                 address)) {
                    return set_error(Status::ADDRESS_OVERFLOW,
                                     "SGL descriptor address overflow",
                                     table_address);
                }
                if (!memory_.read(address, bytes, sizeof(bytes))) {
                    return set_error(Status::MEMORY_ACCESS_ERROR,
                                     "host memory read failed for SGL descriptor",
                                     address);
                }
            }
            ++descriptor_count_;

            const std::uint8_t raw_type = bytes[15];
            const std::uint8_t type_code = raw_type & 0x0FU;
            const std::uint8_t subtype = raw_type >> 4U;
            if (subtype != 0U) {
                return set_error(Status::SGL_DESCRIPTOR_TYPE_INVALID,
                                 "unsupported SGL descriptor subtype",
                                 table_address);
            }

            const std::uint64_t address = read_le64(bytes);
            const std::uint32_t length = read_le32(bytes + 8U);
            const bool last_descriptor = (index + 1U) == descriptor_count;

            switch (type_code) {
                case 0U:
                    if (!append_data(address, length)) {
                        return last_error_;
                    }
                    break;
                case 1U:
                    if (direction_ == Direction::Write) {
                        return set_error(
                            Status::BIT_BUCKET_NOT_ALLOWED,
                            "BIT_BUCKET is not valid for a write command",
                            address);
                    }
                    if (!append_logical(length)) {
                        return last_error_;
                    }
                    break;
                case 2U:
                    if (final) {
                        return set_error(
                            Status::SGL_DESCRIPTOR_TYPE_INVALID,
                            "SEGMENT descriptor nested inside LAST_SEGMENT",
                            address);
                    }
                    if (!last_descriptor) {
                        return set_error(
                            Status::INVALID_FIELD,
                            "SEGMENT descriptor must terminate its table",
                            address);
                    }
                    return follow_link(address, length, false, chain_links);
                case 3U:
                    if (final) {
                        return set_error(
                            Status::SGL_DESCRIPTOR_TYPE_INVALID,
                            "LAST_SEGMENT descriptor nested inside LAST_SEGMENT",
                            address);
                    }
                    if (!last_descriptor) {
                        return set_error(
                            Status::INVALID_FIELD,
                            "LAST_SEGMENT descriptor must terminate its table",
                            address);
                    }
                    return follow_link(address, length, true, chain_links);
                default:
                    return set_error(Status::SGL_DESCRIPTOR_TYPE_INVALID,
                                     "unsupported SGL descriptor type",
                                     address);
            }
        }
        return Status::Ok;
    }

    Status follow_link(std::uint64_t address, std::uint32_t length, bool final,
                       std::size_t chain_links) {
        if (length == 0U || (length % 16U) != 0U) {
            return set_error(Status::INVALID_FIELD,
                             "SGL segment length is invalid", address);
        }
        std::uint64_t end = 0;
        if (!checked_add(address, static_cast<std::uint64_t>(length), end)) {
            return set_error(Status::ADDRESS_OVERFLOW,
                             "SGL segment address overflow", address);
        }
        (void)end;
        const std::size_t max_depth =
            std::min(options_.max_chain_depth, kHardMaxSglChainDepth);
        if (chain_links >= max_depth) {
            return set_error(Status::SGL_DESCRIPTOR_TYPE_INVALID,
                             "SGL chain depth limit exceeded", address);
        }
        if (!visited_segments_.insert(address).second) {
            return set_error(Status::SGL_DESCRIPTOR_TYPE_INVALID,
                             "SGL segment cycle detected", address);
        }
        return walk_table(nullptr, address, static_cast<std::size_t>(length),
                          final, chain_links + 1U);
    }

    bool append_data(std::uint64_t address, std::uint32_t length) {
        std::uint64_t end = 0;
        if (!checked_add(address, static_cast<std::uint64_t>(length), end)) {
            last_error_ = set_error(Status::ADDRESS_OVERFLOW,
                                    "DATA_BLOCK address overflow", address);
            return false;
        }
        (void)end;
        if (length == 0U) {
            return true;
        }
        if (segments_.size() >= options_.max_segments) {
            last_error_ = set_error(Status::SGL_DESCRIPTOR_TYPE_INVALID,
                                    "SGL segment limit exceeded", address);
            return false;
        }
        if (static_cast<std::uint64_t>(length) > total_length_ - observed_length_) {
            last_error_ = set_error(Status::DATA_SGL_LENGTH_INVALID,
                                    "SGL byte count exceeds the command length",
                                    address);
            return false;
        }
        DmaSegment segment;
        segment.address = address;
        segment.length = static_cast<std::uint64_t>(length);
        segment.logical_offset = observed_length_;
        segments_.push_back(segment);
        observed_length_ += static_cast<std::uint64_t>(length);
        return true;
    }

    bool append_logical(std::uint32_t length) {
        if (static_cast<std::uint64_t>(length) > total_length_ - observed_length_) {
            last_error_ = set_error(Status::DATA_SGL_LENGTH_INVALID,
                                    "SGL byte count exceeds the command length",
                                    0);
            return false;
        }
        observed_length_ += static_cast<std::uint64_t>(length);
        return true;
    }

    Status set_error(Status status, const char* message,
                     std::uint64_t address) {
        last_error_ = status;
        error_message_ = message;
        error_address_ = address;
        error_logical_offset_ = observed_length_;
        return status;
    }

    const MemoryAccess& memory_;
    std::uint64_t total_length_;
    Direction direction_;
    const SglOptions& options_;
    std::vector<DmaSegment> segments_;
    std::uint64_t observed_length_ = 0;
    std::size_t descriptor_count_ = 0;
    std::unordered_set<std::uint64_t> visited_segments_;
    Status last_error_ = Status::Ok;
    const char* error_message_ = "";
    std::uint64_t error_address_ = 0;
    std::uint64_t error_logical_offset_ = 0;
};

}  // namespace

const char* status_name(Status status) noexcept {
    switch (status) {
        case Status::Ok:
            return "OK";
        case Status::INVALID_FIELD:
            return "INVALID_FIELD";
        case Status::INVALID_PAGE_SIZE:
            return "INVALID_PAGE_SIZE";
        case Status::ADDRESS_OVERFLOW:
            return "ADDRESS_OVERFLOW";
        case Status::PRP_LIST_TOO_DEEP:
            return "PRP_LIST_TOO_DEEP";
        case Status::PRP_LIST_CYCLE:
            return "PRP_LIST_CYCLE";
        case Status::MEMORY_ACCESS_ERROR:
            return "MEMORY_ACCESS_ERROR";
        case Status::BUFFER_TOO_SMALL:
            return "BUFFER_TOO_SMALL";
        case Status::SGL_DESCRIPTOR_TYPE_INVALID:
            return "SGL_DESCRIPTOR_TYPE_INVALID";
        case Status::DATA_SGL_LENGTH_INVALID:
            return "DATA_SGL_LENGTH_INVALID";
        case Status::SGL_CHAIN_TOO_DEEP:
            return "SGL_CHAIN_TOO_DEEP";
        case Status::SGL_CHAIN_CYCLE:
            return "SGL_CHAIN_CYCLE";
        case Status::BIT_BUCKET_NOT_ALLOWED:
            return "BIT_BUCKET_NOT_ALLOWED";
        case Status::INVALID_ARGUMENT:
            return "INVALID_ARGUMENT";
    }
    return "UNKNOWN";
}

bool is_supported_page_size(std::uint32_t page_size) noexcept {
    return page_size == kPageSize4K || page_size == kPageSize16K ||
           page_size == kPageSize64K;
}

std::uint32_t page_size_from_mps(std::uint8_t mps) noexcept {
    switch (mps) {
        case 0U:
            return kPageSize4K;
        case 2U:
            return kPageSize16K;
        case 4U:
            return kPageSize64K;
        default:
            return 0U;
    }
}

HostMemory::HostMemory(std::uint64_t base, std::size_t size) {
    (void)add_region(base, size);
}

HostMemory::HostMemory(std::vector<MemoryRegion> regions) {
    for (MemoryRegion& region : regions) {
        if (!insert_region(std::move(region))) {
            regions_.clear();
            break;
        }
    }
}

bool HostMemory::add_region(std::uint64_t base, std::size_t size) {
    MemoryRegion region;
    region.base = base;
    region.bytes.assign(size, 0U);
    return insert_region(std::move(region));
}

bool HostMemory::add_region(std::uint64_t base,
                            std::vector<std::uint8_t> bytes) {
    MemoryRegion region;
    region.base = base;
    region.bytes = std::move(bytes);
    return insert_region(std::move(region));
}

bool HostMemory::insert_region(MemoryRegion region) {
    if (region.bytes.empty()) {
        return true;
    }
    std::uint64_t region_end = 0;
    if (!checked_add(region.base,
                     static_cast<std::uint64_t>(region.bytes.size()),
                     region_end)) {
        return false;
    }
    for (const MemoryRegion& existing : regions_) {
        std::uint64_t existing_end = 0;
        if (!checked_add(existing.base,
                         static_cast<std::uint64_t>(existing.bytes.size()),
                         existing_end)) {
            return false;
        }
        if (region.base < existing_end && existing.base < region_end) {
            return false;
        }
    }

    auto position = std::lower_bound(
        regions_.begin(), regions_.end(), region.base,
        [](const MemoryRegion& current, std::uint64_t address) {
            return current.base < address;
        });
    regions_.insert(position, std::move(region));
    return true;
}

bool HostMemory::read(std::uint64_t address, void* destination,
                      std::size_t length) const {
    if (length == 0U) {
        return true;
    }
    if (destination == nullptr || length > kU64Max - address) {
        return false;
    }

    std::uint8_t* output = static_cast<std::uint8_t*>(destination);
    std::size_t remaining = length;
    std::uint64_t current = address;
    while (remaining != 0U) {
        const auto region = std::find_if(
            regions_.begin(), regions_.end(),
            [current](const MemoryRegion& candidate) {
                const std::uint64_t size =
                    static_cast<std::uint64_t>(candidate.bytes.size());
                return candidate.base <= current &&
                       current - candidate.base < size;
            });
        if (region == regions_.end()) {
            return false;
        }

        const std::uint64_t offset = current - region->base;
        const std::uint64_t available64 =
            static_cast<std::uint64_t>(region->bytes.size()) - offset;
        const std::size_t available = static_cast<std::size_t>(available64);
        const std::size_t chunk = std::min(remaining, available);
        const std::size_t source_offset = static_cast<std::size_t>(offset);
        std::memcpy(output, region->bytes.data() + source_offset, chunk);
        output += chunk;
        current += static_cast<std::uint64_t>(chunk);
        remaining -= chunk;
    }
    return true;
}

bool HostMemory::write(std::uint64_t address, const void* source,
                       std::size_t length) {
    if (length == 0U) {
        return true;
    }
    if (source == nullptr || length > kU64Max - address) {
        return false;
    }

    const std::uint8_t* input = static_cast<const std::uint8_t*>(source);
    std::size_t remaining = length;
    std::uint64_t current = address;
    while (remaining != 0U) {
        auto region = std::find_if(
            regions_.begin(), regions_.end(),
            [current](const MemoryRegion& candidate) {
                const std::uint64_t size =
                    static_cast<std::uint64_t>(candidate.bytes.size());
                return candidate.base <= current &&
                       current - candidate.base < size;
            });
        if (region == regions_.end()) {
            return false;
        }

        const std::uint64_t offset = current - region->base;
        const std::uint64_t available64 =
            static_cast<std::uint64_t>(region->bytes.size()) - offset;
        const std::size_t available = static_cast<std::size_t>(available64);
        const std::size_t chunk = std::min(remaining, available);
        const std::size_t destination_offset = static_cast<std::size_t>(offset);
        std::memcpy(region->bytes.data() + destination_offset, input, chunk);
        input += chunk;
        current += static_cast<std::uint64_t>(chunk);
        remaining -= chunk;
    }
    return true;
}

std::uint8_t* HostMemory::data(std::uint64_t address,
                               std::size_t length) noexcept {
    if (length == 0U) {
        return nullptr;
    }
    for (MemoryRegion& region : regions_) {
        const std::uint64_t region_size =
            static_cast<std::uint64_t>(region.bytes.size());
        if (address < region.base) {
            continue;
        }
        const std::uint64_t offset = address - region.base;
        if (offset >= region_size) {
            continue;
        }
        const std::uint64_t available = region_size - offset;
        if (static_cast<std::uint64_t>(length) > available) {
            return nullptr;
        }
        return region.bytes.data() + static_cast<std::size_t>(offset);
    }
    return nullptr;
}

const std::uint8_t* HostMemory::data(std::uint64_t address,
                                     std::size_t length) const noexcept {
    return const_cast<HostMemory*>(this)->data(address, length);
}

Translation translate_prp(const MemoryAccess& memory, std::uint64_t prp1,
                          std::uint64_t prp2, std::uint64_t total_length,
                          std::uint32_t page_size,
                          const PrpOptions& options) {
    if (!is_supported_page_size(page_size)) {
        return failed_translation(Status::INVALID_PAGE_SIZE,
                                  "MPS must be 4 KiB, 16 KiB, or 64 KiB",
                                  total_length);
    }
    if (total_length == 0U) {
        return finished_translation({}, total_length, options.coalesce);
    }
    if ((prp1 & 0x3U) != 0U) {
        return failed_translation(
            Status::INVALID_FIELD,
            "PRP1 must be at least dword aligned", total_length, prp1);
    }

    const std::uint64_t page_mask =
        static_cast<std::uint64_t>(page_size) - 1U;
    const std::uint64_t offset = prp1 & page_mask;
    const std::uint64_t first_capacity =
        static_cast<std::uint64_t>(page_size) - offset;
    const std::uint64_t first_length = std::min(total_length, first_capacity);

    std::uint64_t first_end = 0;
    if (!checked_add(prp1, first_length, first_end)) {
        return failed_translation(Status::ADDRESS_OVERFLOW,
                                  "PRP1 data address overflow", total_length,
                                  prp1);
    }
    (void)first_end;

    if (options.max_segments == 0U) {
        return failed_translation(Status::INVALID_ARGUMENT,
                                  "PRP segment limit is zero", total_length,
                                  prp1);
    }

    std::vector<DmaSegment> segments;
    segments.reserve(4U);
    segments.push_back(DmaSegment{prp1, first_length, 0});

    std::uint64_t remaining = total_length - first_length;
    if (remaining == 0U) {
        return finished_translation(std::move(segments), total_length,
                                    options.coalesce);
    }

    if ((prp2 & page_mask) != 0U) {
        return failed_translation(Status::INVALID_FIELD,
                                  "PRP2 must be page aligned", total_length,
                                  prp2, first_length);
    }

    if (remaining <= static_cast<std::uint64_t>(page_size)) {
        std::uint64_t end = 0;
        if (!checked_add(prp2, remaining, end)) {
            return failed_translation(Status::ADDRESS_OVERFLOW,
                                      "PRP2 data address overflow",
                                      total_length, prp2, first_length);
        }
        (void)end;
        if (segments.size() >= options.max_segments) {
            return failed_translation(Status::INVALID_ARGUMENT,
                                      "PRP segment limit exceeded",
                                      total_length, prp2, first_length);
        }
        segments.push_back(
            DmaSegment{prp2, remaining, first_length});
        return finished_translation(std::move(segments), total_length,
                                    options.coalesce);
    }

    const std::size_t entries_per_page =
        static_cast<std::size_t>(page_size / 8U);
    std::vector<std::uint8_t> list_page(page_size);
    std::unordered_set<std::uint64_t> visited_lists;
    std::uint64_t list_address = prp2;
    std::size_t list_pages = 0U;

    while (remaining != 0U) {
        if (list_pages >= options.max_list_pages) {
            return failed_translation(Status::PRP_LIST_TOO_DEEP,
                                      "PRP list chain depth limit exceeded",
                                      total_length, list_address,
                                      total_length - remaining);
        }
        if (!visited_lists.insert(list_address).second) {
            return failed_translation(Status::PRP_LIST_CYCLE,
                                      "PRP list cycle detected", total_length,
                                      list_address,
                                      total_length - remaining);
        }
        ++list_pages;

        std::uint64_t list_end = 0;
        if (!checked_add(list_address,
                         static_cast<std::uint64_t>(page_size), list_end)) {
            return failed_translation(Status::ADDRESS_OVERFLOW,
                                      "PRP list page address overflow",
                                      total_length, list_address,
                                      total_length - remaining);
        }
        (void)list_end;
        if (!memory.read(list_address, list_page.data(), list_page.size())) {
            return failed_translation(Status::MEMORY_ACCESS_ERROR,
                                      "host memory read failed for PRP list",
                                      total_length, list_address,
                                      total_length - remaining);
        }

        const std::uint64_t pages_needed =
            remaining / static_cast<std::uint64_t>(page_size) +
            (remaining % static_cast<std::uint64_t>(page_size) != 0U ? 1U : 0U);

        if (pages_needed <= static_cast<std::uint64_t>(entries_per_page)) {
            const std::size_t data_entries =
                static_cast<std::size_t>(pages_needed);
            for (std::size_t index = 0; index < data_entries; ++index) {
                const std::uint64_t data_address =
                    read_le64(list_page.data() + index * 8U);
                if ((data_address & page_mask) != 0U) {
                    return failed_translation(
                        Status::INVALID_FIELD,
                        "PRP list data entry must be page aligned",
                        total_length, data_address,
                        total_length - remaining);
                }
                const std::uint64_t length =
                    std::min(remaining,
                             static_cast<std::uint64_t>(page_size));
                std::uint64_t end = 0;
                if (!checked_add(data_address, length, end)) {
                    return failed_translation(Status::ADDRESS_OVERFLOW,
                                              "PRP data address overflow",
                                              total_length, data_address,
                                              total_length - remaining);
                }
                (void)end;
                if (segments.size() >= options.max_segments) {
                    return failed_translation(Status::INVALID_ARGUMENT,
                                              "PRP segment limit exceeded",
                                              total_length, data_address,
                                              total_length - remaining);
                }
                segments.push_back(DmaSegment{
                    data_address, length, total_length - remaining});
                remaining -= length;
            }
        } else {
            const std::size_t data_entries = entries_per_page - 1U;
            for (std::size_t index = 0; index < data_entries; ++index) {
                const std::uint64_t data_address =
                    read_le64(list_page.data() + index * 8U);
                if ((data_address & page_mask) != 0U) {
                    return failed_translation(
                        Status::INVALID_FIELD,
                        "PRP list data entry must be page aligned",
                        total_length, data_address,
                        total_length - remaining);
                }
                std::uint64_t end = 0;
                if (!checked_add(
                        data_address, static_cast<std::uint64_t>(page_size),
                        end)) {
                    return failed_translation(Status::ADDRESS_OVERFLOW,
                                              "PRP data address overflow",
                                              total_length, data_address,
                                              total_length - remaining);
                }
                (void)end;
                if (segments.size() >= options.max_segments) {
                    return failed_translation(Status::INVALID_ARGUMENT,
                                              "PRP segment limit exceeded",
                                              total_length, data_address,
                                              total_length - remaining);
                }
                segments.push_back(
                    DmaSegment{data_address,
                               static_cast<std::uint64_t>(page_size),
                               total_length - remaining});
                remaining -= static_cast<std::uint64_t>(page_size);
            }

            list_address =
                read_le64(list_page.data() + (entries_per_page - 1U) * 8U);
            if ((list_address & page_mask) != 0U) {
                return failed_translation(
                    Status::INVALID_FIELD,
                    "next PRP list address must be page aligned", total_length,
                    list_address, total_length - remaining);
            }
        }
    }

    return finished_translation(std::move(segments), total_length,
                                options.coalesce);
}

SglDescriptor decode_sgl_descriptor(const std::uint8_t bytes[16]) noexcept {
    SglDescriptor descriptor;
    descriptor.address = read_le64(bytes);
    descriptor.length = read_le32(bytes + 8U);
    descriptor.type = static_cast<SglType>(bytes[15] & 0x0FU);
    return descriptor;
}

Translation translate_sgl(const MemoryAccess& memory,
                          const std::uint8_t* descriptors,
                          std::size_t descriptor_bytes,
                          std::uint64_t total_length, Direction direction,
                          const SglOptions& options) {
    SglWalker walker(memory, total_length, direction, options);
    return walker.walk(descriptors, descriptor_bytes);
}

Translation translate_sgl(const MemoryAccess& memory,
                          const std::vector<std::uint8_t>& descriptors,
                          std::uint64_t total_length, Direction direction,
                          const SglOptions& options) {
    return translate_sgl(memory, descriptors.data(), descriptors.size(),
                         total_length, direction, options);
}

Translation coalesce_segments(std::vector<DmaSegment> segments,
                              std::uint64_t logical_length) {
    std::vector<DmaSegment> merged;
    merged.reserve(segments.size());
    for (const DmaSegment& segment : segments) {
        if (segment.length == 0U) {
            continue;
        }
        std::uint64_t physical_end = 0;
        if (!checked_add(segment.address, segment.length, physical_end)) {
            return failed_translation(Status::ADDRESS_OVERFLOW,
                                      "segment physical address overflow",
                                      logical_length, segment.address,
                                      segment.logical_offset);
        }
        if (segment.logical_offset > logical_length ||
            segment.length > logical_length - segment.logical_offset) {
            return failed_translation(
                Status::INVALID_FIELD,
                "segment logical range exceeds translation length",
                logical_length, segment.address, segment.logical_offset);
        }
        (void)physical_end;

        if (!merged.empty()) {
            DmaSegment& previous = merged.back();
            const std::uint64_t previous_physical_end =
                previous.address + previous.length;
            const std::uint64_t previous_logical_end =
                previous.logical_offset + previous.length;
            if (previous_physical_end == segment.address &&
                previous_logical_end == segment.logical_offset) {
                previous.length += segment.length;
                continue;
            }
        }
        merged.push_back(segment);
    }

    Translation translation;
    translation.segments = std::move(merged);
    translation.logical_length = logical_length;
    return translation;
}

Status copy_to_host(const Translation& translation,
                    const std::uint8_t* source, std::size_t source_size,
                    MemoryAccess& host) {
    if (!translation.ok()) {
        return translation.error.status;
    }
    if (translation.logical_length > static_cast<std::uint64_t>(source_size)) {
        return Status::BUFFER_TOO_SMALL;
    }
    if (translation.logical_length != 0U && source == nullptr) {
        return Status::INVALID_ARGUMENT;
    }

    for (const DmaSegment& segment : translation.segments) {
        if (segment.logical_offset > translation.logical_length ||
            segment.length >
                translation.logical_length - segment.logical_offset) {
            return Status::INVALID_ARGUMENT;
        }
        const std::size_t offset = static_cast<std::size_t>(
            segment.logical_offset);
        const std::size_t length = static_cast<std::size_t>(segment.length);
        if (!host.write(segment.address, source + offset, length)) {
            return Status::MEMORY_ACCESS_ERROR;
        }
    }
    return Status::Ok;
}

Status copy_to_host(const Translation& translation,
                    const std::vector<std::uint8_t>& source,
                    MemoryAccess& host) {
    return copy_to_host(translation, source.data(), source.size(), host);
}

Status copy_from_host(const Translation& translation,
                      const MemoryAccess& host, std::uint8_t* destination,
                      std::size_t destination_size) {
    if (!translation.ok()) {
        return translation.error.status;
    }
    if (translation.logical_length >
        static_cast<std::uint64_t>(destination_size)) {
        return Status::BUFFER_TOO_SMALL;
    }
    if (translation.logical_length != 0U && destination == nullptr) {
        return Status::INVALID_ARGUMENT;
    }
    if (translation.logical_length != 0U) {
        std::memset(destination, 0,
                    static_cast<std::size_t>(translation.logical_length));
    }

    for (const DmaSegment& segment : translation.segments) {
        if (segment.logical_offset > translation.logical_length ||
            segment.length >
                translation.logical_length - segment.logical_offset) {
            return Status::INVALID_ARGUMENT;
        }
        const std::size_t offset = static_cast<std::size_t>(
            segment.logical_offset);
        const std::size_t length = static_cast<std::size_t>(segment.length);
        if (!host.read(segment.address, destination + offset, length)) {
            return Status::MEMORY_ACCESS_ERROR;
        }
    }
    return Status::Ok;
}

Status copy_from_host(const Translation& translation,
                      const MemoryAccess& host,
                      std::vector<std::uint8_t>& destination) {
    if (!translation.ok()) {
        return translation.error.status;
    }
    if (translation.logical_length >
        static_cast<std::uint64_t>(
            std::numeric_limits<std::size_t>::max())) {
        return Status::BUFFER_TOO_SMALL;
    }
    destination.assign(static_cast<std::size_t>(translation.logical_length),
                       0U);
    return copy_from_host(translation, host, destination.data(),
                          destination.size());
}

}  // namespace nvme
