#pragma once

#include "arinc653/report.hpp"
#include "arinc653/types.hpp"
#include "arinc653/validator.hpp"

#include <cstdint>
#include <limits>

namespace arinc653::detail {

// Half-open interval overlap test: [aStart, aEnd) vs [bStart, bEnd).
inline bool intervalsOverlap(U64 aStart, U64 aEnd, U64 bStart, U64 bEnd) {
    return aStart < bEnd && bStart < aEnd;
}

// Computes base + size without wrapping. Returns false on overflow.
inline bool checkedEnd(U64 base, U64 size, U64& end) {
    if (size > std::numeric_limits<U64>::max() - base) return false;
    end = base + size;
    return true;
}

// True when an HM rule target selector matches an entity id. "*" and ""
// are wildcards.
inline bool targetMatches(const std::string& target, const std::string& entity) {
    return target.empty() || target == "*" || target == entity;
}

// Finds the first rule covering (event, entity) in the partition-level table
// of `partitionOwner` (when present) and then in the module table.
const HmRule* findCoveringRule(const SystemConfig& config, HmEvent event,
                               const std::string& entity,
                               const std::string& partitionOwner);

// Follows an Escalate chain to its terminal action. Returns the terminal
// rule (or the last reachable rule when the chain is broken/cyclic).
const HmRule* resolveTerminalRule(const SystemConfig& config, const HmRule* rule);

// Verifies unique, non-empty identifiers across all top-level entities.
void checkIdentifiers(const SystemConfig& config, ValidationReport& report);

void checkMemory(const SystemConfig& config, const ValidationOptions& options,
                 ValidationReport& report);
void checkSchedule(const SystemConfig& config, const ValidationOptions& options,
                  ValidationReport& report);
void checkPorts(const SystemConfig& config, const ValidationOptions& options,
               ValidationReport& report);
void checkHealthMonitor(const SystemConfig& config, const ValidationOptions& options,
                        ValidationReport& report);
void checkCascade(const SystemConfig& config, const ValidationOptions& options,
                  ValidationReport& report);

} // namespace arinc653::detail
