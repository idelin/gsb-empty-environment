#pragma once

#include "tdx/types.hpp"

#include <array>
#include <map>
#include <utility>
#include <vector>

namespace tdx {

struct SeptEntry {
    TdId td{0};
    Gpa gpa{0};
    Frame hpa{0};
    SeptState state{SeptState::FREE};
    SeptPageSize page_size{SeptPageSize::SIZE_4K};
    SeptPermissions permissions{};
    Epoch epoch{0};
    bool shared{false};
    Epoch blocked_epoch{0};
    std::uint64_t blocked_track_serial{0};
};

struct SeptTablePage {
    TdId td{0};
    Frame frame{0};
    unsigned level{1};
    Gpa gpa_base{0};
    std::array<bool, kEntriesPerTable> occupied{};

    [[nodiscard]] bool has_children() const noexcept;
    [[nodiscard]] std::size_t child_count() const noexcept;
    [[nodiscard]] bool empty() const noexcept { return !has_children(); }
};

class SecureEpt {
public:
    [[nodiscard]] const SeptEntry* find(TdId td, Gpa gpa) const noexcept;
    [[nodiscard]] std::vector<SeptEntry> entries() const;
    [[nodiscard]] std::vector<SeptEntry> entries_in_range(
        TdId td, Gpa base, std::uint64_t size) const;
    [[nodiscard]] const SeptEntry* overlapping_entry(
        TdId td, Gpa base, std::uint64_t size) const;
    [[nodiscard]] const SeptEntry* frame_mapping(Frame frame) const noexcept;
    [[nodiscard]] const SeptEntry* frame_alias(Frame frame,
                                               TdId owner) const noexcept;

    bool insert(const SeptEntry& entry);
    bool erase(TdId td, Gpa gpa);
    void clear() noexcept;

private:
    using Key = std::pair<TdId, Gpa>;
    std::map<Key, SeptEntry> entries_;
};

class SeptTableSet {
public:
    [[nodiscard]] const SeptTablePage* find(TdId td,
                                            Frame frame) const noexcept;
    [[nodiscard]] const SeptTablePage* find_by_frame(
        Frame frame) const noexcept;
    bool insert(const SeptTablePage& table);
    bool erase(TdId td, Frame frame);
    [[nodiscard]] std::vector<SeptTablePage> tables() const;
    void clear() noexcept;

private:
    using Key = std::pair<TdId, Frame>;
    std::map<Key, SeptTablePage> tables_;
};

}  // namespace tdx
