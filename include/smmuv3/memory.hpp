#ifndef SMMUV3_MEMORY_HPP
#define SMMUV3_MEMORY_HPP

#include "smmuv3/types.hpp"

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <vector>

namespace smmuv3 {

class Memory {
public:
    virtual ~Memory() = default;

    [[nodiscard]] virtual bool read(std::uint64_t address, void* destination,
                                    std::size_t length) const = 0;
    [[nodiscard]] virtual bool write(std::uint64_t address, const void* source,
                                     std::size_t length) = 0;
};

class FlatMemory final : public Memory {
public:
    explicit FlatMemory(std::size_t bytes = 1024U * 1024U) : bytes_(bytes, 0U) {}

    [[nodiscard]] bool read(std::uint64_t address, void* destination,
                            std::size_t length) const override {
        if (!range_ok(address, length) || destination == nullptr) {
            return false;
        }
        const auto offset = static_cast<std::size_t>(address);
        const auto* begin = bytes_.data() + offset;
        auto* out = static_cast<std::uint8_t*>(destination);
        std::copy(begin, begin + length, out);
        return true;
    }

    [[nodiscard]] bool write(std::uint64_t address, const void* source,
                             std::size_t length) override {
        if (!range_ok(address, length) || source == nullptr) {
            return false;
        }
        const auto offset = static_cast<std::size_t>(address);
        const auto* in = static_cast<const std::uint8_t*>(source);
        std::copy(in, in + length, bytes_.begin() + static_cast<std::ptrdiff_t>(offset));
        return true;
    }

    [[nodiscard]] bool read64(std::uint64_t address, std::uint64_t& value) const {
        std::array<std::uint8_t, 8> raw{};
        if (!read(address, raw.data(), raw.size())) {
            return false;
        }
        value = detail::load_le64(raw.data());
        return true;
    }

    [[nodiscard]] bool write64(std::uint64_t address, std::uint64_t value) {
        std::array<std::uint8_t, 8> raw{};
        detail::store_le64(raw.data(), value);
        return write(address, raw.data(), raw.size());
    }

    [[nodiscard]] std::size_t size() const noexcept { return bytes_.size(); }

    [[nodiscard]] std::uint8_t* data() noexcept { return bytes_.data(); }
    [[nodiscard]] const std::uint8_t* data() const noexcept { return bytes_.data(); }

private:
    [[nodiscard]] bool range_ok(std::uint64_t address, std::size_t length) const noexcept {
        const auto size = static_cast<std::uint64_t>(bytes_.size());
        if (address > size) {
            return false;
        }
        return length <= static_cast<std::size_t>(size - address);
    }

    std::vector<std::uint8_t> bytes_;
};

} // namespace smmuv3

#endif // SMMUV3_MEMORY_HPP
