#include "capsule_audit/physical_memory.hpp"

#include <cstring>

namespace capsule_audit {

FlatSnapshotMemory::FlatSnapshotMemory(PhysAddr base_address,
                                       std::vector<std::uint8_t> snapshot)
    : base_address_(base_address), snapshot_(std::move(snapshot)) {}

bool FlatSnapshotMemory::contains(PhysAddr address,
                                  std::uint64_t size) const noexcept {
    if (size == 0) {
        return address >= base_address_;
    }
    PhysAddr end = 0;
    if (!add_checked(address, size, end)) {
        return false;
    }
    PhysAddr window_end = 0;
    if (!add_checked(base_address_,
                     static_cast<std::uint64_t>(snapshot_.size()),
                     window_end)) {
        return false;
    }
    return address >= base_address_ && end <= window_end;
}

bool FlatSnapshotMemory::read(PhysAddr address,
                              std::size_t size,
                              std::uint8_t* output) const {
    if (size == 0) {
        return true;
    }
    if (output == nullptr || !contains(address, static_cast<std::uint64_t>(size))) {
        return false;
    }
    const std::uint64_t offset = address - base_address_;
    std::memcpy(output,
                snapshot_.data() + static_cast<std::size_t>(offset),
                size);
    return true;
}

bool FlatSnapshotMemory::is_backed(PhysAddr address, std::size_t size) const {
    return contains(address, static_cast<std::uint64_t>(size));
}

std::uint16_t load_le16(const std::uint8_t* bytes) noexcept {
    return static_cast<std::uint16_t>(
        static_cast<std::uint16_t>(bytes[0]) |
        (static_cast<std::uint16_t>(bytes[1]) << 8));
}

std::uint32_t load_le32(const std::uint8_t* bytes) noexcept {
    return static_cast<std::uint32_t>(bytes[0]) |
           (static_cast<std::uint32_t>(bytes[1]) << 8) |
           (static_cast<std::uint32_t>(bytes[2]) << 16) |
           (static_cast<std::uint32_t>(bytes[3]) << 24);
}

std::uint64_t load_le64(const std::uint8_t* bytes) noexcept {
    return static_cast<std::uint64_t>(bytes[0]) |
           (static_cast<std::uint64_t>(bytes[1]) << 8) |
           (static_cast<std::uint64_t>(bytes[2]) << 16) |
           (static_cast<std::uint64_t>(bytes[3]) << 24) |
           (static_cast<std::uint64_t>(bytes[4]) << 32) |
           (static_cast<std::uint64_t>(bytes[5]) << 40) |
           (static_cast<std::uint64_t>(bytes[6]) << 48) |
           (static_cast<std::uint64_t>(bytes[7]) << 56);
}

bool add_checked(PhysAddr base,
                 std::uint64_t length,
                 PhysAddr& end) noexcept {
    if (length == 0) {
        end = base;
        return true;
    }
    end = base + length;
    return end >= base;
}

}  // namespace capsule_audit
