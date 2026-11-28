#include "tzc400/model.hpp"

#include <sstream>

namespace tzc400 {
namespace {

using u128 = __uint128_t;

uint64_t region_size(uint64_t base, uint64_t top) {
    return static_cast<uint64_t>(static_cast<u128>(top) - base + 1u);
}

} // namespace

bool Report::has_error() const {
    for (const Issue &issue : issues_) {
        if (issue.severity == Severity::Error) {
            return true;
        }
    }
    return false;
}

bool Report::has_code(const std::string &code) const {
    for (const Issue &issue : issues_) {
        if (issue.code == code) {
            return true;
        }
    }
    return false;
}

std::size_t Report::count_code(const std::string &code) const {
    std::size_t count = 0;
    for (const Issue &issue : issues_) {
        if (issue.code == code) {
            ++count;
        }
    }
    return count;
}

std::string Report::to_string() const {
    std::ostringstream stream;
    for (const Issue &issue : issues_) {
        const char *severity = "INFO";
        if (issue.severity == Severity::Error) {
            severity = "ERROR";
        } else if (issue.severity == Severity::Warning) {
            severity = "WARN";
        }
        stream << '[' << severity << "] " << issue.code << ": "
               << issue.message;
        if (issue.has_region) {
            stream << " (region " << issue.region_index << ')';
        }
        if (issue.has_filter) {
            stream << " (filter " << issue.filter_index << ')';
        }
        if (issue.has_nsaid) {
            stream << " (nsaid " << issue.nsaid << ')';
        }
        if (issue.has_address) {
            stream << " (addr 0x" << std::hex << issue.address << std::dec
                   << ')';
        }
        stream << '\n';
    }
    return stream.str();
}

uint32_t RegionModel::subregion_of(uint64_t address) const {
    const uint64_t size = region_size(base, top);
    // Enabled subregions are only defined when the mask is non-zero, which
    // guarantees a size that is a multiple of eight (validated by parser).
    const uint64_t subregion_size = size / kSubregionCount;
    const uint64_t offset = address - base;
    return static_cast<uint32_t>(offset / subregion_size);
}

bool RegionModel::contains(uint64_t address) const {
    if (!enabled || address < base || address > top) {
        return false;
    }
    if (subregion_disable_mask == 0u) {
        return true;
    }
    const uint32_t subregion = subregion_of(address);
    return (subregion_disable_mask &
            static_cast<uint8_t>(uint8_t{1u} << subregion)) == 0u;
}

uint64_t TzcModel::space_top() const {
    if (address_width >= 64u) {
        return UINT64_MAX;
    }
    return (uint64_t{1u} << address_width) - 1u;
}

bool TzcModel::gate_read_open(uint32_t filter) const {
    if (!gate_keeper_present) {
        return true;
    }
    return (gate_keeper & (uint32_t{1u} << (kGateOpenReadShift + filter))) !=
           0u;
}

bool TzcModel::gate_write_open(uint32_t filter) const {
    if (!gate_keeper_present) {
        return true;
    }
    return (gate_keeper & (uint32_t{1u} << (kGateOpenWriteShift + filter))) !=
           0u;
}

} // namespace tzc400
