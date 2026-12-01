#pragma once

#include <cstddef>
#include <cstdint>

namespace cowbtree {

class Crc32c {
public:
    Crc32c() noexcept = default;

    void update(const uint8_t* data, std::size_t size) noexcept;
    uint32_t finalize() const noexcept { return crc_ ^ 0xFFFFFFFFU; }

    static uint32_t checksum(const uint8_t* data, std::size_t size) noexcept;

private:
    uint32_t crc_ = 0xFFFFFFFFU;
};

uint32_t crc32c(const void* data, std::size_t size) noexcept;

}  // namespace cowbtree
