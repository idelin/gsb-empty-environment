#include "tdx/pamt.hpp"

#include <limits>

namespace tdx {
namespace {

[[nodiscard]] bool frame_in_range(Frame frame, Frame base,
                                  std::uint64_t size) noexcept {
    if (size == 0U) {
        return false;
    }
    if (base > std::numeric_limits<Frame>::max() - size) {
        return frame >= base;
    }
    return frame >= base && (frame - base) < size;
}

[[nodiscard]] bool ranges_overlap(Frame first_base, std::uint64_t first_size,
                                  Frame second_base,
                                  std::uint64_t second_size) noexcept {
    if (first_size == 0U || second_size == 0U) {
        return false;
    }
    const Frame max_frame = std::numeric_limits<Frame>::max();
    const Frame first_end =
        first_base > max_frame - first_size ? max_frame
                                            : first_base + first_size;
    const Frame second_end =
        second_base > max_frame - second_size ? max_frame
                                              : second_base + second_size;
    return first_base < second_end && second_base < first_end;
}

}  // namespace

PamtPage Pamt::at(PamtLevel level, Frame frame) const {
    const auto iter = pages_.find(Key{level, frame});
    if (iter != pages_.end()) {
        return iter->second;
    }
    PamtPage page;
    page.level = level;
    page.frame = frame;
    return page;
}

const PamtPage* Pamt::find(PamtLevel level, Frame frame) const noexcept {
    const auto iter = pages_.find(Key{level, frame});
    return iter == pages_.end() ? nullptr : &iter->second;
}

void Pamt::assign(PamtLevel level, Frame frame, PageType type, TdId owner,
                  Epoch bepoch) {
    pages_[Key{level, frame}] =
        PamtPage{level, frame, type, owner, bepoch};
}

void Pamt::mark_free(PamtLevel level, Frame frame, Epoch bepoch) {
    pages_[Key{level, frame}] =
        PamtPage{level, frame, PageType::PT_NDA, 0U, bepoch};
}

void Pamt::release_range(Frame base, std::uint64_t size, Epoch bepoch) {
    for (auto& item : pages_) {
        if (frame_in_range(item.first.second, base, size)) {
            item.second.type = PageType::PT_NDA;
            item.second.owner = 0U;
            item.second.bepoch = bepoch;
        }
    }
}

const PamtPage* Pamt::conflicting_owner(Frame frame, TdId owner) const
    noexcept {
    for (const auto& item : pages_) {
        if (item.first.second != frame) {
            continue;
        }
        if (item.second.owner != 0U && item.second.owner != owner) {
            return &item.second;
        }
    }
    return nullptr;
}

const PamtPage* Pamt::covering_conflicting_owner(Frame frame,
                                                 TdId owner) const noexcept {
    for (const auto& item : pages_) {
        if (item.second.owner == 0U || item.second.owner == owner) {
            continue;
        }
        const std::uint64_t span = pamt_level_bytes(item.first.first);
        if (frame >= item.first.second &&
            (frame - item.first.second) < span) {
            return &item.second;
        }
    }
    return nullptr;
}

const PamtPage* Pamt::range_conflicting_owner(
    Frame base, std::uint64_t size, TdId owner) const noexcept {
    for (const auto& item : pages_) {
        if (item.second.owner == 0U || item.second.owner == owner) {
            continue;
        }
        const std::uint64_t span = pamt_level_bytes(item.first.first);
        if (ranges_overlap(item.first.second, span, base, size)) {
            return &item.second;
        }
    }
    return nullptr;
}

std::vector<PamtPage> Pamt::pages() const {
    std::vector<PamtPage> result;
    result.reserve(pages_.size());
    for (const auto& item : pages_) {
        result.push_back(item.second);
    }
    return result;
}

std::vector<PamtPage> Pamt::pages_in_range(Frame base,
                                           std::uint64_t size) const {
    std::vector<PamtPage> result;
    for (const auto& item : pages_) {
        if (frame_in_range(item.first.second, base, size)) {
            result.push_back(item.second);
        }
    }
    return result;
}

void Pamt::clear() noexcept { pages_.clear(); }

}  // namespace tdx
