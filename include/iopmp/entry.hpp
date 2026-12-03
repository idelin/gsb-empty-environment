#pragma once

#include "address.hpp"
#include "types.hpp"

namespace iopmp {

struct EntryConfig {
    AddressMode mode = AddressMode::Off;
    std::uint64_t addressReg = 0;  // packed hardware address register
    bool readable = false;
    bool writable = false;
};

// One IOPMP entry (one row of a memory-domain entry table).
// Once locked the entry becomes immutable; every subsequent rewrite is
// rejected with Status::EntryLocked, modelling the hardware L bit.
class IopmpEntry {
public:
    IopmpEntry() = default;
    explicit IopmpEntry(EntryConfig config) : config_(config) {}

    AddressMode mode() const { return config_.mode; }
    std::uint64_t addressReg() const { return config_.addressReg; }
    bool readable() const { return config_.readable; }
    bool writable() const { return config_.writable; }
    bool locked() const { return locked_; }

    // Validate a candidate configuration against the geometry. For TOR the
    // raw register only carries the region top; the preceding entry's register
    // is supplied so the decoded interval can be sanity checked.
    static Status validate(const EntryConfig& config,
                           std::uint64_t previousReg,
                           const AddressGeometry& geom);

    Status program(const EntryConfig& config,
                   std::uint64_t previousReg,
                   const AddressGeometry& geom);

    // Locking is idempotent and irreversible until an explicit reset.
    void lock() { locked_ = true; }
    void reset();

    bool permits(AccessType access) const;

private:
    EntryConfig config_{};
    bool locked_ = false;
};

inline bool IopmpEntry::permits(AccessType access) const {
    return access == AccessType::Read ? readable() : writable();
}

inline Status IopmpEntry::validate(const EntryConfig& config,
                                   std::uint64_t previousReg,
                                   const AddressGeometry& geom) {
    if (config.addressReg & ~geom.registerMask()) {
        return Status::OutOfRange;
    }
    if (config.mode == AddressMode::Off) {
        return Status::Ok;
    }
    if (config.mode == AddressMode::Na4 && geom.granuleShift != 0) {
        return Status::ModeUnsupported;
    }

    auto region = decodeRegion(config.mode, config.addressReg, previousReg,
                               geom);
    if (!region) {
        return region.status();
    }
    return Status::Ok;
}

inline Status IopmpEntry::program(const EntryConfig& config,
                                  std::uint64_t previousReg,
                                  const AddressGeometry& geom) {
    if (locked_) {
        return Status::EntryLocked;
    }
    Status status = validate(config, previousReg, geom);
    if (status != Status::Ok) {
        return status;
    }
    config_ = config;
    return Status::Ok;
}

inline void IopmpEntry::reset() {
    locked_ = false;
    config_ = EntryConfig{};
}

}  // namespace iopmp
