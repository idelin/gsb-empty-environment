#pragma once

#include <cstdint>
#include <mutex>
#include <unordered_map>

namespace mvcc {

inline constexpr std::uint8_t kVisibilityMapAllVisible = 0x01U;
inline constexpr std::uint8_t kVisibilityMapAllFrozen = 0x02U;

class VisibilityMap {
public:
    [[nodiscard]] std::uint8_t GetFlags(std::uint32_t page) const;
    [[nodiscard]] bool IsAllVisible(std::uint32_t page) const;
    [[nodiscard]] bool IsAllFrozen(std::uint32_t page) const;

    void MarkAllVisible(std::uint32_t page);
    void MarkAllFrozen(std::uint32_t page);
    void Clear(std::uint32_t page);
    void ClearAll();

private:
    mutable std::mutex mutex_;
    std::unordered_map<std::uint32_t, std::uint8_t> flags_;
};

}  // namespace mvcc
