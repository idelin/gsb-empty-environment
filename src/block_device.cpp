#include "zns/block_device.hpp"

#include <algorithm>
#include <cstring>
#include <limits>

namespace zns {

MemoryBlockDevice::MemoryBlockDevice(uint32_t sector_size,
                                     uint64_t sector_count)
    : sector_size_(sector_size), sector_count_(sector_count) {
    if (sector_size_ == 0U) {
        throwError(ErrorCode::InvalidArgument, "sector_size must be nonzero");
    }
    const uint64_t byte_count = sector_count_ * static_cast<uint64_t>(sector_size_);
    if (byte_count > static_cast<uint64_t>(std::numeric_limits<std::size_t>::max())) {
        throwError(ErrorCode::OutOfRange, "block device is too large");
    }
    storage_.resize(static_cast<std::size_t>(byte_count), 0);
}

void MemoryBlockDevice::checkRange(uint64_t lba,
                                   std::size_t sector_count) const {
    const uint64_t requested = static_cast<uint64_t>(sector_count);
    if (lba > sector_count_ || requested > sector_count_ - lba) {
        throwError(ErrorCode::OutOfRange, "sector write/read is outside device");
    }
}

void MemoryBlockDevice::readSectors(uint64_t lba, uint8_t* destination,
                                   std::size_t sector_count) const {
    checkRange(lba, sector_count);
    if (sector_count == 0U) {
        return;
    }
    const uint64_t byte_offset = lba * static_cast<uint64_t>(sector_size_);
    const std::size_t byte_count =
        sector_count * static_cast<std::size_t>(sector_size_);
    std::memcpy(destination,
                 storage_.data() + static_cast<std::size_t>(byte_offset),
                 byte_count);
}

void MemoryBlockDevice::writeSectors(uint64_t lba, const uint8_t* source,
                                     std::size_t sector_count) {
    checkRange(lba, sector_count);
    if (sector_count == 0U) {
        return;
    }
    const uint64_t byte_offset = lba * static_cast<uint64_t>(sector_size_);
    const std::size_t byte_count =
        sector_count * static_cast<std::size_t>(sector_size_);
    std::memcpy(storage_.data() + static_cast<std::size_t>(byte_offset),
                source, byte_count);
}

void FaultInjectingBlockDevice::writeSectors(uint64_t lba,
                                            const uint8_t* source,
                                            std::size_t sector_count) {
    checkRange(lba, sector_count);
    ++write_calls_;

    if (sector_count == 0U) {
        return;
    }

    const uint64_t byte_offset = lba * static_cast<uint64_t>(sectorSize());
    const std::size_t byte_count =
        sector_count * static_cast<std::size_t>(sectorSize());
    uint8_t* destination =
        storageMutable().data() + static_cast<std::size_t>(byte_offset);

    switch (fault_mode_) {
        case DeviceFaultMode::None:
            std::memcpy(destination, source, byte_count);
            break;

        case DeviceFaultMode::TornPrefix: {
            const std::size_t persisted =
                std::min(torn_prefix_bytes_, byte_count);
            if (persisted != 0U) {
                std::memcpy(destination, source, persisted);
            }
            clearFault();
            return;
        }

        case DeviceFaultMode::DropNextWrite:
            clearFault();
            return;

        case DeviceFaultMode::CorruptWrittenByte:
            std::memcpy(destination, source, byte_count);
            if (corrupt_byte_offset_ >= byte_offset &&
                corrupt_byte_offset_ < byte_offset + static_cast<uint64_t>(byte_count)) {
                storageMutable()[static_cast<std::size_t>(corrupt_byte_offset_)] ^=
                    corrupt_xor_mask_;
            }
            clearFault();
            return;
    }
}

void FaultInjectingBlockDevice::clearFault() noexcept {
    fault_mode_ = DeviceFaultMode::None;
    torn_prefix_bytes_ = 0;
    corrupt_byte_offset_ = 0;
    corrupt_xor_mask_ = 0xFFU;
}

void FaultInjectingBlockDevice::setTornNextWrite(std::size_t prefix_bytes) noexcept {
    fault_mode_ = DeviceFaultMode::TornPrefix;
    torn_prefix_bytes_ = prefix_bytes;
}

void FaultInjectingBlockDevice::setDropNextWrite() noexcept {
    fault_mode_ = DeviceFaultMode::DropNextWrite;
}

void FaultInjectingBlockDevice::setCorruptNextWrittenByte(
    uint64_t absolute_byte_offset, uint8_t xor_mask) noexcept {
    fault_mode_ = DeviceFaultMode::CorruptWrittenByte;
    corrupt_byte_offset_ = absolute_byte_offset;
    corrupt_xor_mask_ = xor_mask;
}

void FaultInjectingBlockDevice::corruptByteAt(uint64_t absolute_byte_offset,
                                             uint8_t xor_mask) {
    if (absolute_byte_offset > storage().size()) {
        throwError(ErrorCode::OutOfRange, "corruption offset is outside device");
    }
    storageMutable()[static_cast<std::size_t>(absolute_byte_offset)] ^= xor_mask;
}

}  // namespace zns
