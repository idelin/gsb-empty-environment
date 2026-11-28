#include "mvcc/visibility_map.hpp"

#include <mutex>

namespace mvcc {

std::uint8_t VisibilityMap::GetFlags(std::uint32_t page) const
{
    std::lock_guard<std::mutex> guard(mutex_);
    const auto found = flags_.find(page);
    return found == flags_.end() ? 0U : found->second;
}

bool VisibilityMap::IsAllVisible(std::uint32_t page) const
{
    return (GetFlags(page) & kVisibilityMapAllVisible) != 0U;
}

bool VisibilityMap::IsAllFrozen(std::uint32_t page) const
{
    return (GetFlags(page) & kVisibilityMapAllFrozen) != 0U;
}

void VisibilityMap::MarkAllVisible(std::uint32_t page)
{
    std::lock_guard<std::mutex> guard(mutex_);
    flags_[page] |= kVisibilityMapAllVisible;
}

void VisibilityMap::MarkAllFrozen(std::uint32_t page)
{
    std::lock_guard<std::mutex> guard(mutex_);
    flags_[page] |= static_cast<std::uint8_t>(
        kVisibilityMapAllVisible | kVisibilityMapAllFrozen);
}

void VisibilityMap::Clear(std::uint32_t page)
{
    std::lock_guard<std::mutex> guard(mutex_);
    flags_.erase(page);
}

void VisibilityMap::ClearAll()
{
    std::lock_guard<std::mutex> guard(mutex_);
    flags_.clear();
}

}  // namespace mvcc
