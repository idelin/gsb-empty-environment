#pragma once

#include "zns/types.hpp"

#include <cstddef>
#include <cstdint>
#include <vector>

namespace zns {

class BlockDevice {
public:
    virtual ~BlockDevice() = default;

    virtual uint32_t sectorSize() const noexcept = 0;
    virtual uint64_t sectorCount() const noexcept = 0;

    virtual void readSectors(uint64_t lba, uint8_t* destination,
                             std::size_t sector_count) const = 0;
    virtual void writeSectors(uint64_t lba, const uint8_t* source,
                              std::size_t sector_count) = 0;

    virtual void flush() {}
    virtual void sync() { flush(); }
};

class MemoryBlockDevice : public BlockDevice {
public:
    MemoryBlockDevice(uint32_t sector_size, uint64_t sector_count);

    uint32_t sectorSize() const noexcept override { return sector_size_; }
    uint64_t sectorCount() const noexcept override { return sector_count_; }

    void readSectors(uint64_t lba, uint8_t* destination,
                    std::size_t sector_count) const override;
    void writeSectors(uint64_t lba, const uint8_t* source,
                      std::size_t sector_count) override;

    const std::vector<uint8_t>& storage() const noexcept { return storage_; }
    std::vector<uint8_t>& storageMutable() noexcept { return storage_; }

protected:
    void checkRange(uint64_t lba, std::size_t sector_count) const;

    uint32_t sector_size_;
    uint64_t sector_count_;
    std::vector<uint8_t> storage_;
};

enum class DeviceFaultMode {
    None,
    TornPrefix,
    DropNextWrite,
    CorruptWrittenByte
};

class FaultInjectingBlockDevice : public MemoryBlockDevice {
public:
    using MemoryBlockDevice::MemoryBlockDevice;

    void writeSectors(uint64_t lba, const uint8_t* source,
                      std::size_t sector_count) override;

    void clearFault() noexcept;
    void setTornNextWrite(std::size_t prefix_bytes) noexcept;
    void setDropNextWrite() noexcept;
    void setCorruptNextWrittenByte(uint64_t absolute_byte_offset,
                                   uint8_t xor_mask = 0xFFU) noexcept;
    void corruptByteAt(uint64_t absolute_byte_offset,
                       uint8_t xor_mask = 0xFFU);

    uint64_t writeCallCount() const noexcept { return write_calls_; }
    DeviceFaultMode faultMode() const noexcept { return fault_mode_; }

private:
    DeviceFaultMode fault_mode_ = DeviceFaultMode::None;
    std::size_t torn_prefix_bytes_ = 0;
    uint64_t corrupt_byte_offset_ = 0;
    uint8_t corrupt_xor_mask_ = 0xFFU;
    uint64_t write_calls_ = 0;
};

}  // namespace zns
