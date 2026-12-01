#pragma once

#include <cstdint>
#include <string>
#include <vector>

namespace nft_audit {

struct Interval {
    std::uint64_t lo = 0;
    std::uint64_t hi = 0;
};

bool intervalValid(const Interval& interval);

std::vector<Interval> normalizeIntervals(std::vector<Interval> intervals);

bool intervalsIntersect(const Interval& left, const Interval& right);

std::vector<Interval> intersectIntervals(const std::vector<Interval>& left,
                                         const std::vector<Interval>& right);

bool intervalSetContains(const std::vector<Interval>& intervals, std::uint64_t value);

// Returns true when every value in subset is contained by superset.
bool intervalSetCovers(const std::vector<Interval>& superset,
                       const std::vector<Interval>& subset);

bool parseUInt64(const std::string& text, std::uint64_t& value);

bool parseInt32(const std::string& text, std::int32_t& value);

bool parseIpv4Address(const std::string& text, std::uint32_t& address);

// Accepts an IPv4 address, a CIDR prefix, or an inclusive "start-end" range.
bool parseIpv4Interval(const std::string& text, Interval& interval);

std::string ipv4ToString(std::uint32_t address);

} // namespace nft_audit
