#include "mptcp/reassembly.hpp"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <iterator>
#include <optional>
#include <utility>
#include <vector>

namespace mptcp {
namespace {

constexpr std::uint64_t kMaxForwardDistance = 0x7FFFFFFFFFFFFFFFULL;

template <typename Entry>
[[nodiscard]] std::uint64_t range_size(const Entry& entry) {
    return static_cast<std::uint64_t>(entry.second.bytes.size());
}

}  // namespace

Reassembler::Reassembler(std::uint64_t initial_dsn) noexcept
    : initial_dsn_(initial_dsn) {}

ReassemblyResult Reassembler::insert(std::uint64_t dsn,
                                     ByteView bytes,
                                     bool data_fin) {
    const std::uint64_t raw_offset = dsn - initial_dsn_;
    if (raw_offset > kMaxForwardDistance) {
        ReassemblyResult result{};
        result.status = ReassemblyStatus::OutOfRange;
        result.conflict_dsn = dsn;
        return result;
    }
    return insert_offset(raw_offset, bytes, data_fin);
}

ReassemblyResult Reassembler::insert(
    std::uint64_t dsn,
    const std::vector<std::uint8_t>& bytes,
    bool data_fin) {
    return insert(dsn, ByteView(bytes), data_fin);
}

ReassemblyResult Reassembler::insert_fin(std::uint64_t dsn) {
    return insert(dsn, ByteView{}, true);
}

std::uint64_t Reassembler::next_dsn() const noexcept {
    return initial_dsn_ + next_offset_;
}

std::uint64_t Reassembler::buffered_bytes() const noexcept {
    std::uint64_t total = 0;
    for (const auto& entry : ranges_) {
        const std::uint64_t begin = entry.first;
        const std::uint64_t end = begin + range_size(entry);
        if (end <= next_offset_) {
            continue;
        }
        const std::uint64_t undelivered_begin =
            std::max(begin, next_offset_);
        total += end - undelivered_begin;
    }
    return total;
}

std::optional<std::uint64_t> Reassembler::fin_dsn() const noexcept {
    if (!fin_known_) {
        return std::nullopt;
    }
    return initial_dsn_ + fin_offset_;
}

std::vector<std::pair<std::uint64_t, std::uint64_t>>
Reassembler::known_ranges() const {
    std::vector<std::pair<std::uint64_t, std::uint64_t>> ranges;
    ranges.reserve(ranges_.size());
    for (const auto& entry : ranges_) {
        const std::uint64_t begin = initial_dsn_ + entry.first;
        const std::uint64_t end = begin + range_size(entry);
        ranges.emplace_back(begin, end);
    }
    return ranges;
}

bool Reassembler::range_contains_offset(std::uint64_t offset) const {
    auto it = ranges_.upper_bound(offset);
    if (it == ranges_.begin()) {
        return false;
    }
    --it;
    return offset >= it->first && offset < it->first + range_size(*it);
}

bool Reassembler::compare_overlap(std::uint64_t begin,
                                  std::uint64_t end,
                                  ByteView bytes,
                                  std::uint64_t& conflict_offset) const {
    auto it = ranges_.lower_bound(begin);
    if (it != ranges_.begin()) {
        auto previous = std::prev(it);
        if (previous->first + range_size(*previous) > begin) {
            it = previous;
        }
    }

    while (it != ranges_.end() && it->first < end) {
        const std::uint64_t range_begin = it->first;
        const std::uint64_t range_end = range_begin + range_size(*it);
        const std::uint64_t overlap_begin = std::max(begin, range_begin);
        const std::uint64_t overlap_end = std::min(end, range_end);
        if (overlap_begin < overlap_end) {
            const auto byte_count =
                static_cast<std::size_t>(overlap_end - overlap_begin);
            const auto new_offset =
                static_cast<std::size_t>(overlap_begin - begin);
            const auto old_offset =
                static_cast<std::size_t>(overlap_begin - range_begin);
            for (std::size_t i = 0; i < byte_count; ++i) {
                if (bytes.data_ptr[new_offset + i] !=
                    it->second.bytes[old_offset + i]) {
                    conflict_offset = overlap_begin + i;
                    return true;
                }
            }
        }
        ++it;
    }
    return false;
}

ReassemblyResult Reassembler::insert_offset(std::uint64_t offset,
                                            ByteView bytes,
                                            bool data_fin) {
    ReassemblyResult result{};
    const std::uint64_t length = static_cast<std::uint64_t>(bytes.size_bytes);

    if (offset > kMaxForwardDistance ||
        length > kMaxForwardDistance - offset) {
        result.status = ReassemblyStatus::OutOfRange;
        result.conflict_dsn = initial_dsn_ + offset;
        return result;
    }

    const std::uint64_t end = offset + length;
    const std::uint64_t fin_offset = end;

    if (fin_known_) {
        if (data_fin && fin_offset != fin_offset_) {
            result.status = ReassemblyStatus::ConflictingFin;
            result.conflict_dsn = initial_dsn_ + fin_offset;
            return result;
        }
        if (end > fin_offset_) {
            result.status = ReassemblyStatus::DataAfterFin;
            result.conflict_dsn = initial_dsn_ + fin_offset_;
            return result;
        }
    }

    if (data_fin) {
        if (fin_known_ && fin_offset != fin_offset_) {
            result.status = ReassemblyStatus::ConflictingFin;
            result.conflict_dsn = initial_dsn_ + fin_offset;
            return result;
        }
        if (!fin_known_ && range_contains_offset(fin_offset)) {
            result.status = ReassemblyStatus::DataOverlapsFin;
            result.conflict_dsn = initial_dsn_ + fin_offset;
            return result;
        }
        if (!fin_known_ &&
            ranges_.upper_bound(fin_offset) != ranges_.end()) {
            result.status = ReassemblyStatus::DataAfterFin;
            result.conflict_dsn = initial_dsn_ + fin_offset;
            return result;
        }
    }

    std::uint64_t conflict_offset = 0;
    if (compare_overlap(offset, end, bytes, conflict_offset)) {
        result.status = ReassemblyStatus::InconsistentOverlap;
        result.conflict_dsn = initial_dsn_ + conflict_offset;
        return result;
    }

    if (data_fin && !fin_known_) {
        fin_known_ = true;
        fin_offset_ = fin_offset;
        result.inserted_new = true;
    } else if (data_fin && fin_known_) {
        // Exact duplicate DATA_FIN: idempotent.
    }

    bool inserted_data = false;
    std::uint64_t cursor = offset;
    auto it = ranges_.lower_bound(offset);
    if (it != ranges_.begin()) {
        auto previous = std::prev(it);
        if (previous->first + range_size(*previous) > offset) {
            it = previous;
        }
    }

    while (it != ranges_.end() && it->first < end) {
        const std::uint64_t range_begin = it->first;
        const std::uint64_t range_end = range_begin + range_size(*it);
        if (cursor < range_begin) {
            const std::uint64_t gap_end = std::min(range_begin, end);
            if (cursor < gap_end) {
                const auto source_offset =
                    static_cast<std::size_t>(cursor - offset);
                const auto count =
                    static_cast<std::size_t>(gap_end - cursor);
                StoredRange stored;
                stored.bytes.assign(bytes.data_ptr + source_offset,
                                    bytes.data_ptr + source_offset + count);
                ranges_.emplace(cursor, std::move(stored));
                inserted_data = true;
            }
        }
        cursor = std::max(cursor, range_end);
        if (cursor >= end) {
            break;
        }
        ++it;
    }

    if (cursor < end) {
        const auto source_offset = static_cast<std::size_t>(cursor - offset);
        const auto count = static_cast<std::size_t>(end - cursor);
        StoredRange stored;
        stored.bytes.assign(bytes.data_ptr + source_offset,
                            bytes.data_ptr + source_offset + count);
        ranges_.emplace(cursor, std::move(stored));
        inserted_data = true;
    }

    result.inserted_new = result.inserted_new || inserted_data;
    deliver(result);
    return result;
}

void Reassembler::deliver(ReassemblyResult& result) {
    while (true) {
        if (fin_known_ && next_offset_ == fin_offset_) {
            fin_delivered_ = true;
            result.data_fin = true;
            result.connection_closed = true;
            ++next_offset_;
            break;
        }

        auto it = ranges_.upper_bound(next_offset_);
        if (it == ranges_.begin()) {
            break;
        }
        --it;
        const std::uint64_t range_begin = it->first;
        const std::uint64_t range_end = range_begin + range_size(*it);
        if (range_end <= next_offset_ || range_begin > next_offset_) {
            break;
        }

        const auto offset = static_cast<std::size_t>(next_offset_ - range_begin);
        result.data.insert(result.data.end(),
                           it->second.bytes.begin() +
                               static_cast<std::ptrdiff_t>(offset),
                           it->second.bytes.end());
        next_offset_ = range_end;
    }

    result.connection_closed = fin_delivered_;
}

}  // namespace mptcp
