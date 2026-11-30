#include "tdx/sept.hpp"

#include <limits>

namespace tdx {
namespace {

[[nodiscard]] std::uint64_t range_end(Gpa base, std::uint64_t size) noexcept {
    constexpr std::uint64_t max_value =
        std::numeric_limits<std::uint64_t>::max();
    if (size == 0U) {
        return base;
    }
    if (base > max_value - size) {
        return max_value;
    }
    return base + size;
}

[[nodiscard]] bool ranges_overlap(Gpa first_base, std::uint64_t first_size,
                                  Gpa second_base,
                                  std::uint64_t second_size) noexcept {
    if (first_size == 0U || second_size == 0U) {
        return false;
    }
    const std::uint64_t first_end = range_end(first_base, first_size);
    const std::uint64_t second_end = range_end(second_base, second_size);
    return first_base < second_end && second_base < first_end;
}

[[nodiscard]] bool is_live(const SeptEntry& entry) noexcept {
    return entry.state != SeptState::FREE &&
           entry.state != SeptState::REMOVED;
}

}  // namespace

bool SeptTablePage::has_children() const noexcept {
    for (const bool occupied : occupied) {
        if (occupied) {
            return true;
        }
    }
    return false;
}

std::size_t SeptTablePage::child_count() const noexcept {
    std::size_t count = 0U;
    for (const bool occupied : occupied) {
        if (occupied) {
            ++count;
        }
    }
    return count;
}

const SeptEntry* SecureEpt::find(TdId td, Gpa gpa) const noexcept {
    const auto iter = entries_.find(Key{td, gpa});
    return iter == entries_.end() ? nullptr : &iter->second;
}

std::vector<SeptEntry> SecureEpt::entries() const {
    std::vector<SeptEntry> result;
    result.reserve(entries_.size());
    for (const auto& item : entries_) {
        result.push_back(item.second);
    }
    return result;
}

std::vector<SeptEntry> SecureEpt::entries_in_range(
    TdId td, Gpa base, std::uint64_t size) const {
    std::vector<SeptEntry> result;
    for (const auto& item : entries_) {
        if (item.first.first != td) {
            continue;
        }
        const SeptEntry& entry = item.second;
        if (is_live(entry) &&
            ranges_overlap(entry.gpa, page_size_bytes(entry.page_size), base,
                           size)) {
            result.push_back(entry);
        }
    }
    return result;
}

const SeptEntry* SecureEpt::overlapping_entry(TdId td, Gpa base,
                                              std::uint64_t size) const {
    for (const auto& item : entries_) {
        if (item.first.first != td) {
            continue;
        }
        const SeptEntry& entry = item.second;
        if (is_live(entry) &&
            ranges_overlap(entry.gpa, page_size_bytes(entry.page_size), base,
                           size)) {
            return &entry;
        }
    }
    return nullptr;
}

const SeptEntry* SecureEpt::frame_alias(Frame frame, TdId owner) const
    noexcept {
    for (const auto& item : entries_) {
        const SeptEntry& entry = item.second;
        if (entry.td == owner || !is_live(entry)) {
            continue;
        }
        const std::uint64_t size = page_size_bytes(entry.page_size);
        if (frame >= entry.hpa && (frame - entry.hpa) < size) {
            return &entry;
        }
    }
    return nullptr;
}

const SeptEntry* SecureEpt::frame_mapping(Frame frame) const noexcept {
    for (const auto& item : entries_) {
        const SeptEntry& entry = item.second;
        if (!is_live(entry)) {
            continue;
        }
        const std::uint64_t size = page_size_bytes(entry.page_size);
        if (frame >= entry.hpa && (frame - entry.hpa) < size) {
            return &entry;
        }
    }
    return nullptr;
}

bool SecureEpt::insert(const SeptEntry& entry) {
    const auto exact = entries_.find(Key{entry.td, entry.gpa});
    if (exact != entries_.end() && is_live(exact->second)) {
        return false;
    }

    const std::uint64_t size = page_size_bytes(entry.page_size);
    for (const auto& item : entries_) {
        if (item.first == Key{entry.td, entry.gpa} ||
            item.first.first != entry.td || !is_live(item.second)) {
            continue;
        }
        if (ranges_overlap(item.second.gpa,
                           page_size_bytes(item.second.page_size), entry.gpa,
                           size)) {
            return false;
        }
    }

    entries_[Key{entry.td, entry.gpa}] = entry;
    return true;
}

bool SecureEpt::erase(TdId td, Gpa gpa) {
    return entries_.erase(Key{td, gpa}) != 0U;
}

void SecureEpt::clear() noexcept { entries_.clear(); }

const SeptTablePage* SeptTableSet::find(TdId td, Frame frame) const noexcept {
    const auto iter = tables_.find(Key{td, frame});
    return iter == tables_.end() ? nullptr : &iter->second;
}

const SeptTablePage* SeptTableSet::find_by_frame(Frame frame) const noexcept {
    for (const auto& item : tables_) {
        if (item.first.second == frame) {
            return &item.second;
        }
    }
    return nullptr;
}

bool SeptTableSet::insert(const SeptTablePage& table) {
    return tables_.emplace(Key{table.td, table.frame}, table).second;
}

bool SeptTableSet::erase(TdId td, Frame frame) {
    return tables_.erase(Key{td, frame}) != 0U;
}

std::vector<SeptTablePage> SeptTableSet::tables() const {
    std::vector<SeptTablePage> result;
    result.reserve(tables_.size());
    for (const auto& item : tables_) {
        result.push_back(item.second);
    }
    return result;
}

void SeptTableSet::clear() noexcept { tables_.clear(); }

}  // namespace tdx
