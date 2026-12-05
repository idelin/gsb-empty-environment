#include "gsb/route.hpp"

namespace gsb::route {

bool isValid(RouteString route, Error* reason) {
    auto fail = [reason](Error error) {
        if (reason != nullptr) *reason = error;
        return false;
    };

    // Bytes 6 and 7 (bits 48..63) are unused at maximum depth 6 and must be
    // strictly zero. A nonzero value means either a 7th hop or a malformed
    // high byte.
    if ((route & kHighUnusedMask) != 0) {
        return fail(Error::RouteHighBytesNonZero);
    }

    // The used port bytes must be a contiguous prefix starting at byte 0.
    bool terminated = false;
    for (int level = 0; level < kMaxDepth; ++level) {
        uint8_t port = portAt(route, level);
        if (!terminated) {
            if (port == 0) terminated = true;
        } else if (port != 0) {
            return fail(Error::RouteNonContiguous);
        }
    }
    return true;
}

int depth(RouteString route) {
    int result = 0;
    for (int level = 0; level < kMaxDepth; ++level) {
        if (portAt(route, level) == 0) break;
        ++result;
    }
    return result;
}

uint8_t portAt(RouteString route, int level) {
    if (level < 0 || level >= kMaxDepth) return 0;
    return static_cast<uint8_t>((route >> (kBitsPerLevel * level)) & 0xFFu);
}

RouteString makeRoute(std::initializer_list<uint8_t> ports) {
    RouteString route = 0;
    int level = 0;
    for (uint8_t port : ports) {
        if (level >= kMaxDepth) break;
        route |= static_cast<RouteString>(port) << (kBitsPerLevel * level);
        ++level;
    }
    return route;
}

RouteString parentOf(RouteString route) {
    int current_depth = depth(route);
    if (current_depth <= 1) return 0;
    // Keep only the low (current_depth - 1) port bytes.
    RouteString keep_mask =
        (RouteString(1) << (kBitsPerLevel * (current_depth - 1))) - 1;
    return route & keep_mask;
}

bool isAncestor(RouteString ancestor, RouteString candidate) {
    int ancestor_depth = depth(ancestor);
    int candidate_depth = depth(candidate);
    if (ancestor_depth >= candidate_depth) return false;

    RouteString prefix_mask =
        (ancestor_depth == 0)
            ? RouteString(0)
            : (RouteString(1) << (kBitsPerLevel * ancestor_depth)) - 1;
    return (candidate & prefix_mask) == ancestor;
}

std::vector<RouteString> ancestorChain(RouteString route) {
    std::vector<RouteString> chain;
    if (route == 0) return chain;

    RouteString current = route;
    while (true) {
        current = parentOf(current);
        chain.push_back(current);
        if (current == 0) break;
    }
    return chain;
}

std::string toPathString(RouteString route) {
    if (route == 0) return "host";
    std::string result;
    int current_depth = depth(route);
    for (int level = 0; level < current_depth; ++level) {
        if (level > 0) result.push_back('.');
        result += std::to_string(portAt(route, level));
    }
    return result;
}

} // namespace gsb::route
