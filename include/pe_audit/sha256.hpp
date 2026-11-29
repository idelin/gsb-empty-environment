#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <string>

namespace pe_audit {

class Sha256 final {
public:
    Sha256() noexcept;
    Sha256(const Sha256&) = default;
    Sha256& operator=(const Sha256&) = default;
    ~Sha256() = default;

    void Update(const std::uint8_t* data, std::size_t size) noexcept;
    std::array<std::uint8_t, 32> Final() noexcept;

    static std::array<std::uint8_t, 32> Hash(const std::uint8_t* data,
                                             std::size_t size) noexcept;

private:
    void Transform(const std::uint8_t block[64]) noexcept;

    std::array<std::uint32_t, 8> state_{};
    std::array<std::uint8_t, 64> buffer_{};
    std::size_t buffer_size_{0};
    std::uint64_t bit_length_{0};
    bool finalized_{false};
};

std::string ToHex(const std::array<std::uint8_t, 32>& digest);

}  // namespace pe_audit
