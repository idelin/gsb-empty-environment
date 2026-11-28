#pragma once

#include <cstdint>
#include <string>
#include <vector>

#include "tzc400/registers.hpp"

namespace tzc400 {

enum class Severity { Error, Warning, Info };

enum class SecurityState { Secure, NonSecure };

enum class AccessKind { Read, Write };

enum class Decision { Allow, Deny, Conflict };

// One validation/audit finding. Context fields are optional and help locate
// the offending register, physical address or NSAID master precisely.
struct Issue {
    Severity severity = Severity::Error;
    std::string code;
    std::string message;
    uint32_t region_index = 0;
    uint32_t filter_index = 0;
    uint32_t nsaid = 0;
    uint64_t address = 0u;
    bool has_region = false;
    bool has_filter = false;
    bool has_nsaid = false;
    bool has_address = false;

    Issue &with_region(uint32_t index) {
        region_index = index;
        has_region = true;
        return *this;
    }
    Issue &with_filter(uint32_t index) {
        filter_index = index;
        has_filter = true;
        return *this;
    }
    Issue &with_nsaid(uint32_t id) {
        nsaid = id;
        has_nsaid = true;
        return *this;
    }
    Issue &with_address(uint64_t addr) {
        address = addr;
        has_address = true;
        return *this;
    }
};

// Accumulator of findings produced by parsing, table building and auditing.
class Report {
public:
    void add(Issue issue) { issues_.push_back(std::move(issue)); }

    Issue &error(const std::string &code, const std::string &message) {
        issues_.push_back(Issue{Severity::Error, code, message});
        return issues_.back();
    }
    Issue &warning(const std::string &code, const std::string &message) {
        issues_.push_back(Issue{Severity::Warning, code, message});
        return issues_.back();
    }
    Issue &info(const std::string &code, const std::string &message) {
        issues_.push_back(Issue{Severity::Info, code, message});
        return issues_.back();
    }

    const std::vector<Issue> &issues() const { return issues_; }
    bool has_error() const;
    bool has_code(const std::string &code) const;
    std::size_t count_code(const std::string &code) const;
    std::string to_string() const;

private:
    std::vector<Issue> issues_;
};

// Decoded region filter (inclusive address interval [base, top]).
struct RegionModel {
    uint32_t index = 0;
    bool enabled = false;
    uint64_t base = 0u;
    uint64_t top = 0u;
    bool secure_read_enable = false;
    bool secure_write_enable = false;
    // Bit f set -> the region is active on filter f.
    uint32_t filter_enable_mask = 0u;
    // Bit s set -> subregion s of the region is disabled.
    uint8_t subregion_disable_mask = 0u;
    uint16_t nsaid_read_enable = 0u;
    uint16_t nsaid_write_enable = 0u;

    bool active_on_filter(uint32_t filter) const {
        return (filter_enable_mask & (uint32_t{1u} << filter)) != 0u;
    }

    // True when the given address falls in an enabled subregion.
    bool contains(uint64_t address) const;

    // Returns the 0..7 subregion index of an address inside the region.
    uint32_t subregion_of(uint64_t address) const;
};

// Fully decoded TZC-400 configuration.
struct TzcModel {
    uint32_t address_width = 0u; // physical address bits, 12..64
    uint32_t filter_count = 0u; // physical filter units, 1..4
    bool gate_keeper_present = false;
    bool speculation_ctrl_present = false;
    uint32_t gate_keeper = 0u;
    uint32_t speculation_ctrl = 0u;
    std::array<RegionModel, kRegionCount> regions{};

    uint64_t space_top() const;
    bool gate_read_open(uint32_t filter) const;
    bool gate_write_open(uint32_t filter) const;
};

} // namespace tzc400
