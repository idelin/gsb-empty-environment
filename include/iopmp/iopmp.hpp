#pragma once

#include <vector>

#include "domain.hpp"
#include "srcmd.hpp"
#include "types.hpp"

namespace iopmp {

struct IopmpConfig {
    AddressGeometry geometry{};
    std::size_t domainCount = 0;
    std::size_t entriesPerDomain = 0;
    std::size_t sourceCount = 0;
};

// Full IOPMP enforcement model: memory domains (entry tables) plus the SRCMD
// source mapping. All mutating paths honour the entry / MDLCK / SRCMD locks.
class Iopmp {
public:
    Iopmp() = default;

    static Result<Iopmp> create(const IopmpConfig& config);

    const AddressGeometry& geometry() const { return geometry_; }
    std::size_t domainCount() const { return domains_.size(); }
    std::size_t entriesPerDomain() const { return entriesPerDomain_; }
    std::size_t sourceCount() const { return srcmd_.sourceCount(); }

    MemoryDomain& domain(DomainId id);
    const MemoryDomain& domain(DomainId id) const;
    SrcmdTable& srcmd() { return srcmd_; }
    const SrcmdTable& srcmd() const { return srcmd_; }

    Status programEntry(DomainId domain, EntryIndex index,
                        const EntryConfig& config);
    Status lockEntry(DomainId domain, EntryIndex index);
    Status lockDomain(DomainId domain);

    Status mapSource(Rrid rrid, DomainId domain);
    Status lockSource(Rrid rrid);
    void lockAll();

    // Enforce one bus transaction: RRID -> SRCMD domain -> first-match entry.
    // Unmapped RRIDs and unmatched / non-permitted addresses are denied.
    Decision enforce(Rrid rrid, Pa address, AccessType access) const;

    bool sameGeometry(const Iopmp& other) const;
    void reset();

private:
    Iopmp(AddressGeometry geometry, std::size_t entriesPerDomain,
          std::vector<MemoryDomain> domains, SrcmdTable srcmd);

    AddressGeometry geometry_{};
    std::size_t entriesPerDomain_ = 0;
    std::vector<MemoryDomain> domains_;
    SrcmdTable srcmd_;
};

inline Iopmp::Iopmp(AddressGeometry geometry, std::size_t entriesPerDomain,
                    std::vector<MemoryDomain> domains, SrcmdTable srcmd)
    : geometry_(geometry),
      entriesPerDomain_(entriesPerDomain),
      domains_(std::move(domains)),
      srcmd_(std::move(srcmd)) {}

inline Result<Iopmp> Iopmp::create(const IopmpConfig& config) {
    auto geometry =
        AddressGeometry::create(config.geometry.addrBits,
                                config.geometry.granuleShift);
    if (!geometry) {
        return geometry.status();
    }
    if (config.domainCount == 0 || config.entriesPerDomain == 0 ||
        config.sourceCount == 0) {
        return Status::InvalidArgument;
    }

    std::vector<MemoryDomain> domains;
    domains.reserve(config.domainCount);
    for (std::size_t i = 0; i < config.domainCount; ++i) {
        auto made = MemoryDomain::create(config.entriesPerDomain,
                                         geometry.value());
        if (!made) {
            return made.status();
        }
        domains.push_back(std::move(made.value()));
    }

    auto srcmd = SrcmdTable::create(config.sourceCount);
    if (!srcmd) {
        return srcmd.status();
    }
    return Iopmp(geometry.value(), config.entriesPerDomain,
                 std::move(domains), std::move(srcmd.value()));
}

inline MemoryDomain& Iopmp::domain(DomainId id) {
    return domains_.at(id);
}

inline const MemoryDomain& Iopmp::domain(DomainId id) const {
    return domains_.at(id);
}

inline Status Iopmp::programEntry(DomainId dom, EntryIndex index,
                                  const EntryConfig& config) {
    if (dom >= domains_.size()) {
        return Status::OutOfRange;
    }
    return domains_[dom].programEntry(index, config);
}

inline Status Iopmp::lockEntry(DomainId dom, EntryIndex index) {
    if (dom >= domains_.size()) {
        return Status::OutOfRange;
    }
    return domains_[dom].lockEntry(index);
}

inline Status Iopmp::lockDomain(DomainId dom) {
    if (dom >= domains_.size()) {
        return Status::OutOfRange;
    }
    domains_[dom].lockDomain();
    return Status::Ok;
}

inline Status Iopmp::mapSource(Rrid rrid, DomainId dom) {
    if (dom >= domains_.size()) {
        return Status::OutOfRange;
    }
    return srcmd_.map(rrid, dom);
}

inline Status Iopmp::lockSource(Rrid rrid) {
    return srcmd_.lockEntry(rrid);
}

inline void Iopmp::lockAll() {
    for (auto& dom : domains_) {
        dom.lockDomain();
    }
    srcmd_.lockAll();
}

inline Decision Iopmp::enforce(Rrid rrid, Pa address,
                               AccessType access) const {
    auto mapped = srcmd_.resolve(rrid);
    if (!mapped) {
        return Decision::deny();
    }
    const DomainId dom = mapped.value();
    Decision decision = domains_[dom].check(address, access);
    decision.domain = dom;
    return decision;
}

inline bool Iopmp::sameGeometry(const Iopmp& other) const {
    return geometry_.addrBits == other.geometry_.addrBits &&
           geometry_.granuleShift == other.geometry_.granuleShift &&
           entriesPerDomain_ == other.entriesPerDomain_ &&
           domains_.size() == other.domains_.size() &&
           srcmd_.sourceCount() == other.srcmd_.sourceCount();
}

inline void Iopmp::reset() {
    for (auto& dom : domains_) {
        dom.reset();
    }
    srcmd_.reset();
}

}  // namespace iopmp
