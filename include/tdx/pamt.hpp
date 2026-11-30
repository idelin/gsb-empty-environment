#pragma once

#include "tdx/types.hpp"

#include <map>
#include <utility>
#include <vector>

namespace tdx {

struct PamtPage {
    PamtLevel level{PamtLevel::LEVEL_4K};
    Frame frame{0};
    PageType type{PageType::PT_NDA};
    TdId owner{0};
    Epoch bepoch{0};
};

class Pamt {
public:
    [[nodiscard]] PamtPage at(PamtLevel level, Frame frame) const;
    [[nodiscard]] const PamtPage* find(PamtLevel level,
                                       Frame frame) const noexcept;

    void assign(PamtLevel level, Frame frame, PageType type, TdId owner,
                Epoch bepoch);
    void mark_free(PamtLevel level, Frame frame, Epoch bepoch);
    void release_range(Frame base, std::uint64_t size, Epoch bepoch);

    [[nodiscard]] const PamtPage* conflicting_owner(Frame frame,
                                                    TdId owner) const noexcept;
    [[nodiscard]] const PamtPage* covering_conflicting_owner(
        Frame frame, TdId owner) const noexcept;
    [[nodiscard]] const PamtPage* range_conflicting_owner(
        Frame base, std::uint64_t size, TdId owner) const noexcept;
    [[nodiscard]] std::vector<PamtPage> pages() const;
    [[nodiscard]] std::vector<PamtPage> pages_in_range(
        Frame base, std::uint64_t size) const;
    void clear() noexcept;

private:
    using Key = std::pair<PamtLevel, Frame>;
    std::map<Key, PamtPage> pages_;
};

}  // namespace tdx
