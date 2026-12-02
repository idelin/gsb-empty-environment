#pragma once

#include <cstddef>
#include <cstdint>
#include <vector>

namespace radix_audit {

class MemorySource {
public:
    virtual ~MemorySource() = default;

    virtual bool read(uint64_t physical_address, uint8_t* output,
                      std::size_t length) const = 0;

    virtual bool containsRange(uint64_t physical_address,
                              std::size_t length) const = 0;
};

class ContiguousMemory : public MemorySource {
public:
    ContiguousMemory(uint64_t base, std::vector<uint8_t> bytes);

    bool read(uint64_t physical_address, uint8_t* output,
              std::size_t length) const override;
    bool containsRange(uint64_t physical_address,
                      std::size_t length) const override;

    uint64_t base() const noexcept { return base_; }
    const std::vector<uint8_t>& bytes() const noexcept { return bytes_; }

private:
    uint64_t base_;
    std::vector<uint8_t> bytes_;
};

class MemorySnapshot : public MemorySource {
public:
    struct Region {
        uint64_t base = 0;
        std::vector<uint8_t> bytes;
    };

    void addRegion(uint64_t base, std::vector<uint8_t> bytes);
    void addZeroRegion(uint64_t base, std::size_t size);

    bool writeByte(uint64_t physical_address, uint8_t value);
    bool writeBe16(uint64_t physical_address, uint16_t value);
    bool writeBe32(uint64_t physical_address, uint32_t value);
    bool writeBe64(uint64_t physical_address, uint64_t value);

    bool read(uint64_t physical_address, uint8_t* output,
              std::size_t length) const override;
    bool containsRange(uint64_t physical_address,
                      std::size_t length) const override;

    const std::vector<Region>& regions() const noexcept { return regions_; }

private:
    const Region* findRegion(uint64_t physical_address,
                              std::size_t length) const;

    std::vector<Region> regions_;
};

}  // namespace radix_audit
