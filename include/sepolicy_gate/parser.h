#pragma once

#include "sepolicy_gate/policy.h"

#include <string>
#include <vector>

namespace sepgate {

struct ParseResult {
    Policy policy;
    std::vector<Finding> diagnostics;
    bool ok = true; // True when no Error-severity diagnostic was produced.
};

// Parse a policy document from text. `sourceName` is used in locations.
ParseResult parsePolicyText(const std::string& text, const std::string& sourceName = "<policy>");

// Parse one file. Returns a result with an Error diagnostic on IO failure.
ParseResult parsePolicyFile(const std::string& path);

// Parse and merge several policy files (a policy set split across documents).
ParseResult parsePolicyFiles(const std::vector<std::string>& paths);

// Merge a second policy into `merged` (used by parsePolicyFiles).
// Rule/set-expression trees are move-only, so `other` is consumed by move.
void mergePolicyInto(Policy& merged, Policy&& other);

} // namespace sepgate
