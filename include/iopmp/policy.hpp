#pragma once

#include <vector>

#include "domain.hpp"
#include "types.hpp"

namespace iopmp {

// Declarative description of one entry.
//  TOR:   [base, top)
//  NA4:   [base, base + 4)
//  NAPOT: [base, base + regionSize), regionSize a power of two
struct EntryRule {
    AddressMode mode = AddressMode::Off;
    Pa base = 0;
    Pa top = 0;
    std::uint64_t regionSize = 0;
    bool readable = false;
    bool writable = false;
};

struct DomainPolicy {
    std::vector<EntryRule> rules;
};

struct SourceMapping {
    Rrid rrid = kInvalidRrid;
    DomainId domain = 0;
};

struct IopmpPolicy {
    AddressGeometry geometry{};
    std::vector<DomainPolicy> domains;
    std::vector<SourceMapping> sources;
};

// Encode one declarative rule into a hardware entry configuration.
// For TOR, previousTorBase must be the decoded base of the preceding entry
// (0 for the first entry); the library verifies the intervals are chained.
Result<EntryConfig> encodeRule(const EntryRule& rule,
                               const AddressGeometry& geom,
                               Pa previousTorBase = 0);

// Static priority analysis on a declarative policy before it is programmed.
PriorityReport analyzePolicyPriority(const IopmpPolicy& policy);

inline Result<EntryConfig> encodeRule(const EntryRule& rule,
                                      const AddressGeometry& geom,
                                      Pa previousTorBase) {
    EntryConfig config{};
    config.mode = rule.mode;
    config.readable = rule.readable;
    config.writable = rule.writable;

    switch (rule.mode) {
        case AddressMode::Off:
            return config;

        case AddressMode::Tor: {
            if (rule.base != previousTorBase) {
                return Status::MisalignedBoundary;
            }
            auto packed = encodeTorTop(rule.top, geom);
            if (!packed) {
                return packed.status();
            }
            if (rule.base >= rule.top ||
                !isAligned(rule.base, geom.granule())) {
                return Status::MisalignedBoundary;
            }
            config.addressReg = packed.value();
            return config;
        }

        case AddressMode::Na4: {
            auto packed = encodeNa4(rule.base, geom);
            if (!packed) {
                return packed.status();
            }
            config.addressReg = packed.value();
            return config;
        }

        case AddressMode::Napot: {
            auto packed =
                encodeNapot(rule.base, rule.regionSize, geom);
            if (!packed) {
                return packed.status();
            }
            config.addressReg = packed.value();
            return config;
        }
    }
    return Status::InvalidArgument;
}

inline PriorityReport analyzePolicyPriority(const IopmpPolicy& policy) {
    PriorityReport merged;
    merged.wellOrdered = true;

    for (const DomainPolicy& domainPolicy : policy.domains) {
        std::vector<Region> regions;
        std::vector<EntryConfig> configs;
        Pa previousTorBase = 0;

        regions.reserve(domainPolicy.rules.size());
        configs.reserve(domainPolicy.rules.size());

        for (const EntryRule& rule : domainPolicy.rules) {
            auto config =
                encodeRule(rule, policy.geometry, previousTorBase);
            if (!config) {
                regions.push_back(Region{});
                configs.push_back(EntryConfig{});
                continue;
            }
            if (rule.mode == AddressMode::Tor) {
                previousTorBase = rule.top;
            }
            const std::uint64_t previous = configs.empty()
                                               ? 0u
                                               : configs.back().addressReg;
            auto region = decodeRegion(config.value().mode,
                                       config.value().addressReg, previous,
                                       policy.geometry);
            regions.push_back(region ? region.value() : Region{});
            configs.push_back(config.value());
        }

        for (EntryIndex lower = 0; lower < regions.size(); ++lower) {
            if (regions[lower].empty()) {
                continue;
            }
            for (EntryIndex higher = 0; higher < lower; ++higher) {
                if (regions[higher].empty()) {
                    continue;
                }
                const Pa low = regions[higher].base > regions[lower].base
                                   ? regions[higher].base
                                   : regions[lower].base;
                const Pa high = regions[higher].top < regions[lower].top
                                    ? regions[higher].top
                                    : regions[lower].top;
                if (low >= high) {
                    continue;
                }
                const EntryConfig& hi = configs[higher];
                const EntryConfig& lo = configs[lower];
                if (hi.readable == lo.readable &&
                    hi.writable == lo.writable) {
                    continue;
                }
                merged.wellOrdered = false;
                merged.issues.push_back(
                    PriorityIssue{higher, lower, Region{low, high}});
            }
        }
    }
    return merged;
}

}  // namespace iopmp
