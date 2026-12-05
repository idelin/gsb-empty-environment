#pragma once

#include "gsb/types.hpp"

#include <initializer_list>
#include <string>
#include <vector>

namespace gsb::route {

constexpr int kMaxDepth = 6;
constexpr int kBitsPerLevel = 8;

// Bits 48..63 (the two most significant bytes) must always be zero.
constexpr RouteString kHighUnusedMask = 0xFFFF000000000000ULL;

// Validates a Route String. When `reason` is non-null it receives the first
// violation code.
bool isValid(RouteString route, Error* reason = nullptr);

// Number of packed downstream-port bytes in the contiguous prefix (0 for the
// host router route 0).
int depth(RouteString route);

// Downstream port number encoded at `level` (0 = first hop from host).
uint8_t portAt(RouteString route, int level);

// Builds a route from an ordered list of port numbers (first = depth 1).
RouteString makeRoute(std::initializer_list<uint8_t> ports);

// Removes the deepest hop. Route 0 stays 0.
RouteString parentOf(RouteString route);

// True when `ancestor` is a strict prefix of `candidate` (route 0 is the
// ancestor of every non-root route).
bool isAncestor(RouteString ancestor, RouteString candidate);

// Strict ancestor chain of `route`, ordered immediate parent first and ending
// with the host router (0). Route 0 yields an empty chain.
std::vector<RouteString> ancestorChain(RouteString route);

// Human readable path, e.g. "1.2" for route 0x0000000000000201.
std::string toPathString(RouteString route);

} // namespace gsb::route
