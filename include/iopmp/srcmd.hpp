#pragma once

#include <vector>

#include "types.hpp"

namespace iopmp {

struct SrcmdEntry {
    bool mapped = false;
    DomainId domain = 0;
    bool locked = false;  // per-RRID lock bit
};

// Source-command (SRCMD) table: maps a bus initiator's Routing Resource ID
// (RRID) onto the memory domain that authorizes its transactions.
class SrcmdTable {
public:
    SrcmdTable() = default;

    static Result<SrcmdTable> create(std::size_t sourceCount);

    std::size_t sourceCount() const { return entries_.size(); }
    bool globalLocked() const { return globalLocked_; }
    const SrcmdEntry& entry(std::size_t index) const;

    Status map(Rrid rrid, DomainId domain);
    Status lockEntry(Rrid rrid);

    // Global SRCMD lock: freezes every RRID mapping at once.
    void lockAll();

    Result<DomainId> resolve(Rrid rrid) const;

    void reset();

private:
    explicit SrcmdTable(std::size_t sourceCount)
        : entries_(sourceCount) {}

    std::vector<SrcmdEntry> entries_;
    bool globalLocked_ = false;
};

inline Result<SrcmdTable> SrcmdTable::create(std::size_t sourceCount) {
    if (sourceCount == 0) {
        return Status::InvalidArgument;
    }
    return SrcmdTable(sourceCount);
}

inline const SrcmdEntry& SrcmdTable::entry(std::size_t index) const {
    return entries_.at(index);
}

inline Status SrcmdTable::map(Rrid rrid, DomainId domain) {
    if (rrid >= entries_.size()) {
        return Status::OutOfRange;
    }
    if (globalLocked_ || entries_[rrid].locked) {
        return Status::SrcmdLocked;
    }
    entries_[rrid].mapped = true;
    entries_[rrid].domain = domain;
    return Status::Ok;
}

inline Status SrcmdTable::lockEntry(Rrid rrid) {
    if (rrid >= entries_.size()) {
        return Status::OutOfRange;
    }
    if (globalLocked_) {
        return Status::SrcmdLocked;
    }
    entries_[rrid].locked = true;
    return Status::Ok;
}

inline void SrcmdTable::lockAll() {
    globalLocked_ = true;
    for (auto& entry : entries_) {
        entry.locked = true;
    }
}

inline Result<DomainId> SrcmdTable::resolve(Rrid rrid) const {
    if (rrid >= entries_.size()) {
        return Status::OutOfRange;
    }
    if (!entries_[rrid].mapped) {
        return Status::NoMapping;
    }
    return entries_[rrid].domain;
}

inline void SrcmdTable::reset() {
    globalLocked_ = false;
    for (auto& entry : entries_) {
        entry = SrcmdEntry{};
    }
}

}  // namespace iopmp
