#include "nft_audit/intervals.hpp"

#include <algorithm>
#include <cerrno>
#include <cstdlib>
#include <limits>
#include <sstream>
#include <utility>

namespace nft_audit {

bool intervalValid(const Interval& interval) {
    return interval.lo <= interval.hi;
}

std::vector<Interval> normalizeIntervals(std::vector<Interval> intervals) {
    std::sort(intervals.begin(), intervals.end(), [](const Interval& left, const Interval& right) {
        if (left.lo != right.lo) {
            return left.lo < right.lo;
        }
        return left.hi < right.hi;
    });

    std::vector<Interval> result;
    for (const Interval& interval : intervals) {
        if (!intervalValid(interval)) {
            continue;
        }
        if (result.empty()) {
            result.push_back(interval);
            continue;
        }

        Interval& last = result.back();
        const bool adjacent = last.hi < std::numeric_limits<std::uint64_t>::max() &&
                              interval.lo <= last.hi + 1U;
        if (interval.lo <= last.hi || adjacent) {
            last.hi = std::max(last.hi, interval.hi);
        } else {
            result.push_back(interval);
        }
    }
    return result;
}

bool intervalsIntersect(const Interval& left, const Interval& right) {
    return left.lo <= right.hi && right.lo <= left.hi;
}

std::vector<Interval> intersectIntervals(const std::vector<Interval>& left,
                                         const std::vector<Interval>& right) {
    std::vector<Interval> result;
    std::size_t left_index = 0;
    std::size_t right_index = 0;

    while (left_index < left.size() && right_index < right.size()) {
        const Interval& current_left = left[left_index];
        const Interval& current_right = right[right_index];
        const std::uint64_t low = std::max(current_left.lo, current_right.lo);
        const std::uint64_t high = std::min(current_left.hi, current_right.hi);
        if (low <= high) {
            result.push_back(Interval{low, high});
        }

        if (current_left.hi < current_right.hi) {
            ++left_index;
        } else if (current_right.hi < current_left.hi) {
            ++right_index;
        } else {
            ++left_index;
            ++right_index;
        }
    }
    return normalizeIntervals(std::move(result));
}

bool intervalSetContains(const std::vector<Interval>& intervals, std::uint64_t value) {
    for (const Interval& interval : intervals) {
        if (interval.lo <= value && value <= interval.hi) {
            return true;
        }
        if (interval.lo > value) {
            return false;
        }
    }
    return false;
}

bool intervalSetCovers(const std::vector<Interval>& superset,
                       const std::vector<Interval>& subset) {
    std::size_t superset_index = 0;
    for (const Interval& part : subset) {
        while (superset_index < superset.size() && superset[superset_index].hi < part.lo) {
            ++superset_index;
        }
        if (superset_index >= superset.size()) {
            return false;
        }
        const Interval& container = superset[superset_index];
        if (container.lo > part.lo || container.hi < part.hi) {
            return false;
        }
    }
    return true;
}

bool parseUInt64(const std::string& text, std::uint64_t& value) {
    if (text.empty()) {
        return false;
    }

    int base = 10;
    std::size_t offset = 0;
    if (text.size() >= 2 && text[0] == '0' &&
        (text[1] == 'x' || text[1] == 'X')) {
        base = 16;
        offset = 2;
    }

    errno = 0;
    char* end = nullptr;
    const unsigned long long parsed =
        std::strtoull(text.c_str() + offset, &end, base);
    if (errno == ERANGE || end != text.c_str() + text.size()) {
        return false;
    }
    value = static_cast<std::uint64_t>(parsed);
    return true;
}

bool parseInt32(const std::string& text, std::int32_t& value) {
    if (text.empty()) {
        return false;
    }
    errno = 0;
    char* end = nullptr;
    const long parsed = std::strtol(text.c_str(), &end, 10);
    if (errno == ERANGE || end != text.c_str() + text.size() ||
        parsed < std::numeric_limits<std::int32_t>::min() ||
        parsed > std::numeric_limits<std::int32_t>::max()) {
        return false;
    }
    value = static_cast<std::int32_t>(parsed);
    return true;
}

bool parseIpv4Address(const std::string& text, std::uint32_t& address) {
    std::uint32_t result = 0;
    std::size_t position = 0;
    for (int part_index = 0; part_index < 4; ++part_index) {
        const std::size_t dot = text.find('.', position);
        const std::string part = text.substr(
            position, dot == std::string::npos ? std::string::npos : dot - position);
        std::uint64_t octet = 0;
        if (!parseUInt64(part, octet) || octet > 255U) {
            return false;
        }
        result = static_cast<std::uint32_t>(
            (result << 8) | static_cast<std::uint32_t>(octet));
        if (part_index < 3) {
            if (dot == std::string::npos) {
                return false;
            }
            position = dot + 1;
        } else if (dot != std::string::npos) {
            return false;
        }
    }
    address = result;
    return true;
}

bool parseIpv4Interval(const std::string& text, Interval& interval) {
    const std::size_t slash = text.find('/');
    if (slash != std::string::npos) {
        const std::string address_text = text.substr(0, slash);
        const std::string prefix_text = text.substr(slash + 1);
        std::uint32_t address = 0;
        std::int32_t prefix = 0;
        if (!parseIpv4Address(address_text, address) || !parseInt32(prefix_text, prefix) ||
            prefix < 0 || prefix > 32) {
            return false;
        }
        if (prefix == 0) {
            interval = Interval{0, std::numeric_limits<std::uint32_t>::max()};
            return true;
        }
        const std::uint32_t mask =
            std::numeric_limits<std::uint32_t>::max() << (32 - prefix);
        const std::uint32_t network = address & mask;
        const std::uint32_t broadcast = network | ~mask;
        interval = Interval{static_cast<std::uint64_t>(network),
                             static_cast<std::uint64_t>(broadcast)};
        return true;
    }

    const std::size_t dash = text.find('-');
    if (dash != std::string::npos && dash > 0 && dash + 1 < text.size()) {
        std::uint32_t low = 0;
        std::uint32_t high = 0;
        if (!parseIpv4Address(text.substr(0, dash), low) ||
            !parseIpv4Address(text.substr(dash + 1), high) || low > high) {
            return false;
        }
        interval = Interval{static_cast<std::uint64_t>(low),
                            static_cast<std::uint64_t>(high)};
        return true;
    }

    std::uint32_t address = 0;
    if (!parseIpv4Address(text, address)) {
        return false;
    }
    interval = Interval{static_cast<std::uint64_t>(address),
                         static_cast<std::uint64_t>(address)};
    return true;
}

std::string ipv4ToString(std::uint32_t address) {
    std::ostringstream stream;
    stream << static_cast<unsigned>((address >> 24) & 0xffU) << '.'
           << static_cast<unsigned>((address >> 16) & 0xffU) << '.'
           << static_cast<unsigned>((address >> 8) & 0xffU) << '.'
           << static_cast<unsigned>(address & 0xffU);
    return stream.str();
}

} // namespace nft_audit
