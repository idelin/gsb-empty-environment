#pragma once

#include <cstddef>
#include <cstdint>
#include <vector>

namespace nvme {

constexpr std::uint32_t kPageSize4K = 4096U;
constexpr std::uint32_t kPageSize16K = 16384U;
constexpr std::uint32_t kPageSize64K = 65536U;

enum class Status : std::uint8_t {
    Ok = 0,
    INVALID_FIELD,
    INVALID_PAGE_SIZE,
    ADDRESS_OVERFLOW,
    PRP_LIST_TOO_DEEP,
    PRP_LIST_CYCLE,
    MEMORY_ACCESS_ERROR,
    BUFFER_TOO_SMALL,
    SGL_DESCRIPTOR_TYPE_INVALID,
    DATA_SGL_LENGTH_INVALID,
    SGL_CHAIN_TOO_DEEP,
    SGL_CHAIN_CYCLE,
    BIT_BUCKET_NOT_ALLOWED,
    INVALID_ARGUMENT,
};

const char* status_name(Status status) noexcept;

struct Error {
    Status status = Status::Ok;
    const char* message = "";
    std::uint64_t address = 0;
    std::uint64_t logical_offset = 0;

    explicit operator bool() const noexcept { return status != Status::Ok; }
};

enum class Direction : std::uint8_t {
    Read = 0,
    Write = 1,
};

enum class SglType : std::uint8_t {
    DataBlock = 0,
    BitBucket = 1,
    Segment = 2,
    LastSegment = 3,
};

struct SglDescriptor {
    std::uint64_t address = 0;
    std::uint32_t length = 0;
    SglType type = SglType::DataBlock;
};

struct DmaSegment {
    std::uint64_t address = 0;
    std::uint64_t length = 0;
    std::uint64_t logical_offset = 0;
};

struct Translation {
    std::vector<DmaSegment> segments;
    std::uint64_t logical_length = 0;
    Error error;

    bool ok() const noexcept { return error.status == Status::Ok; }
};

struct PrpOptions {
    std::size_t max_list_pages = 65536U;
    std::size_t max_segments = 1048576U;
    bool coalesce = true;
};

struct SglOptions {
    std::size_t max_chain_depth = 64U;  // hard-capped at 4096 links
    std::size_t max_descriptors = 1048576U;
    std::size_t max_segments = 1048576U;
    bool coalesce = true;
};

bool is_supported_page_size(std::uint32_t page_size) noexcept;
std::uint32_t page_size_from_mps(std::uint8_t mps) noexcept;

class MemoryAccess {
public:
    virtual ~MemoryAccess() = default;

    virtual bool read(std::uint64_t address, void* destination,
                      std::size_t length) const = 0;
    virtual bool write(std::uint64_t address, const void* source,
                       std::size_t length) = 0;
};

struct MemoryRegion {
    std::uint64_t base = 0;
    std::vector<std::uint8_t> bytes;
};

class HostMemory final : public MemoryAccess {
public:
    HostMemory() = default;
    HostMemory(std::uint64_t base, std::size_t size);
    explicit HostMemory(std::vector<MemoryRegion> regions);

    bool add_region(std::uint64_t base, std::size_t size);
    bool add_region(std::uint64_t base, std::vector<std::uint8_t> bytes);

    bool read(std::uint64_t address, void* destination,
              std::size_t length) const override;
    bool write(std::uint64_t address, const void* source,
               std::size_t length) override;

    std::uint8_t* data(std::uint64_t address, std::size_t length) noexcept;
    const std::uint8_t* data(std::uint64_t address,
                             std::size_t length) const noexcept;

    const std::vector<MemoryRegion>& regions() const noexcept {
        return regions_;
    }

private:
    bool insert_region(MemoryRegion region);

    std::vector<MemoryRegion> regions_;
};

Translation translate_prp(const MemoryAccess& memory, std::uint64_t prp1,
                          std::uint64_t prp2, std::uint64_t total_length,
                          std::uint32_t page_size,
                          const PrpOptions& options = PrpOptions{});

SglDescriptor decode_sgl_descriptor(const std::uint8_t bytes[16]) noexcept;

Translation translate_sgl(const MemoryAccess& memory,
                          const std::uint8_t* descriptors,
                          std::size_t descriptor_bytes,
                          std::uint64_t total_length, Direction direction,
                          const SglOptions& options = SglOptions{});

Translation translate_sgl(const MemoryAccess& memory,
                          const std::vector<std::uint8_t>& descriptors,
                          std::uint64_t total_length, Direction direction,
                          const SglOptions& options = SglOptions{});

Translation coalesce_segments(std::vector<DmaSegment> segments,
                              std::uint64_t logical_length);

Status copy_to_host(const Translation& translation,
                    const std::uint8_t* source, std::size_t source_size,
                    MemoryAccess& host);

Status copy_to_host(const Translation& translation,
                    const std::vector<std::uint8_t>& source,
                    MemoryAccess& host);

Status copy_from_host(const Translation& translation,
                      const MemoryAccess& host, std::uint8_t* destination,
                      std::size_t destination_size);

Status copy_from_host(const Translation& translation,
                      const MemoryAccess& host,
                      std::vector<std::uint8_t>& destination);

}  // namespace nvme
