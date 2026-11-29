#pragma once

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <vector>

#include "ibrc/bytes.hpp"

namespace ibrc {

// Simple flat remote-memory model.  Atomics are 8-byte, naturally aligned and
// stored in network byte order, matching the RC AtomicETH payload encoding.
class MemoryRegion {
public:
    explicit MemoryRegion(std::size_t size, std::uint32_t rkey = 0)
        : bytes_(size, 0), rkey_(rkey) {}

    MemoryRegion(const std::vector<std::uint8_t>& init, std::uint32_t rkey = 0)
        : bytes_(init), rkey_(rkey) {}

    std::size_t size() const noexcept { return bytes_.size(); }
    std::uint32_t rkey() const noexcept { return rkey_; }
    void set_rkey(std::uint32_t rkey) noexcept { rkey_ = rkey; }

    std::uint8_t* data() noexcept { return bytes_.data(); }
    const std::uint8_t* data() const noexcept { return bytes_.data(); }

    bool contains(std::uint64_t address, std::size_t length) const noexcept {
        if (address > static_cast<std::uint64_t>(bytes_.size())) {
            return false;
        }
        const std::uint64_t remaining =
            static_cast<std::uint64_t>(bytes_.size()) - address;
        return static_cast<std::uint64_t>(length) <= remaining;
    }

    bool read(std::uint64_t address, std::uint8_t* out,
              std::size_t length) const noexcept {
        if (out == nullptr && length != 0) {
            return false;
        }
        if (!contains(address, length)) {
            return false;
        }
        if (length != 0) {
            std::memcpy(out,
                        bytes_.data() + static_cast<std::size_t>(address),
                        length);
        }
        return true;
    }

    bool write(std::uint64_t address, const std::uint8_t* in,
               std::size_t length) noexcept {
        if (in == nullptr && length != 0) {
            return false;
        }
        if (!contains(address, length)) {
            return false;
        }
        if (length != 0) {
            std::memcpy(bytes_.data() + static_cast<std::size_t>(address), in,
                        length);
        }
        return true;
    }

    bool load_u64(std::uint64_t address, std::uint64_t* value) const noexcept {
        if (value == nullptr || (address % 8u) != 0 || !contains(address, 8)) {
            return false;
        }
        *value = detail::load_be64(
            bytes_.data() + static_cast<std::size_t>(address));
        return true;
    }

    bool store_u64(std::uint64_t address, std::uint64_t value) noexcept {
        if ((address % 8u) != 0 || !contains(address, 8)) {
            return false;
        }
        detail::store_be64(bytes_.data() + static_cast<std::size_t>(address),
                           value);
        return true;
    }

    bool fetch_add(std::uint64_t address, std::uint64_t addend,
                   std::uint64_t* old_value) noexcept {
        std::uint64_t current = 0;
        if (!load_u64(address, &current)) {
            return false;
        }
        if (old_value != nullptr) {
            *old_value = current;
        }
        return store_u64(address, current + addend);
    }

    bool compare_swap(std::uint64_t address, std::uint64_t compare,
                      std::uint64_t swap,
                      std::uint64_t* old_value) noexcept {
        std::uint64_t current = 0;
        if (!load_u64(address, &current)) {
            return false;
        }
        if (old_value != nullptr) {
            *old_value = current;
        }
        if (current == compare) {
            return store_u64(address, swap);
        }
        return true;
    }

private:
    std::vector<std::uint8_t> bytes_;
    std::uint32_t rkey_ = 0;
};

}  // namespace ibrc
