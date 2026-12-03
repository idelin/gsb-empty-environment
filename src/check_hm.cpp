#include "detail/checks.hpp"

#include <algorithm>
#include <map>
#include <set>

namespace arinc653::detail {

namespace {

// Required fault coverage keys: every partition must be covered for out-of-bounds
// and deadline faults; every port with a timeout contract must be covered for
// port timeout faults.
struct CoverageRequirement {
    HmEvent event;
    std::string entity;
    std::string owner;
    const char* code;
    std::string description;
};

} // namespace

void checkHealthMonitor(const SystemConfig& config, const ValidationOptions& options,
                        ValidationReport& report) {
    if (!options.check_health_monitor) return;

    // Referential integrity and escalation graph.
    std::set<std::string> knownRuleIds;
    for (const HmRule& rule : config.hm.module.rules) knownRuleIds.insert(rule.id);
    for (const auto& entry : config.hm.partitions) {
        for (const HmRule& rule : entry.second.rules) knownRuleIds.insert(rule.id);
    }

    std::map<std::string, std::string> escalationEdge; // rule id -> target id
    auto checkRuleGraph = [&](const HmRule& rule, const std::string& path) {
        if (rule.action == HmAction::Escalate && rule.escalatesTo.empty()) {
            report.addError("HM_ESCALATION_MISSING_TARGET",
                            "HM rule '" + rule.id + "' uses action 'escalate' without "
                            "escalates_to",
                            path + ".escalates_to", {rule.id});
        }
        if (!rule.escalatesTo.empty()) {
            if (knownRuleIds.find(rule.escalatesTo) == knownRuleIds.end()) {
                report.addError("HM_ESCALATION_UNKNOWN_TARGET",
                                "HM rule '" + rule.id + "' escalates to unknown rule '" +
                                    rule.escalatesTo + "'",
                                path + ".escalates_to", {rule.id, rule.escalatesTo});
            } else {
                escalationEdge[rule.id] = rule.escalatesTo;
            }
        }
    };
    for (std::size_t i = 0; i < config.hm.module.rules.size(); ++i) {
        checkRuleGraph(config.hm.module.rules[i],
                       "health_monitor.module[" + std::to_string(i) + "]");
    }
    for (const auto& entry : config.hm.partitions) {
        for (std::size_t i = 0; i < entry.second.rules.size(); ++i) {
            checkRuleGraph(entry.second.rules[i],
                           "health_monitor.partitions." + entry.first + "[" +
                               std::to_string(i) + "]");
        }
    }

    // Cycle detection over the escalation graph (deterministic recovery must
    // always reach a terminal action).
    std::set<std::string> reportedCycles;
    for (const auto& [start, target] : escalationEdge) {
        (void)target;
        std::vector<std::string> path;
        std::set<std::string> onPath;
        std::string current = start;
        while (!current.empty()) {
            if (onPath.count(current)) {
                auto first = std::find(path.begin(), path.end(), current);
                std::vector<std::string> cycleNodes(first, path.end());
                if (cycleNodes.empty()) cycleNodes.push_back(current);

                // Canonical rotation so the same cycle reached from different
                // entry rules is reported exactly once.
                std::size_t bestRotation = 0;
                for (std::size_t r = 1; r < cycleNodes.size(); ++r) {
                    bool smaller = false;
                    for (std::size_t k = 0; k < cycleNodes.size(); ++k) {
                        const std::string& candidate =
                            cycleNodes[(r + k) % cycleNodes.size()];
                        const std::string& incumbent =
                            cycleNodes[(bestRotation + k) % cycleNodes.size()];
                        if (candidate != incumbent) {
                            smaller = candidate < incumbent;
                            break;
                        }
                    }
                    if (smaller) bestRotation = r;
                }
                std::string canonicalKey;
                for (std::size_t k = 0; k < cycleNodes.size(); ++k) {
                    if (k) canonicalKey += "->";
                    canonicalKey += cycleNodes[(bestRotation + k) % cycleNodes.size()];
                }

                if (reportedCycles.insert(canonicalKey).second) {
                    std::string chain;
                    bool inCycle = false;
                    for (const std::string& node : path) {
                        if (node == current) inCycle = true;
                        if (inCycle) {
                            if (!chain.empty()) chain += " -> ";
                            chain += node;
                        }
                    }
                    chain += " -> " + current;
                    report.addError("HM_ESCALATION_CYCLE",
                                    "Health-monitor escalation chain contains a cycle: " + chain +
                                        "; recovery can never reach a deterministic action",
                                    "health_monitor", {current});
                }
                break;
            }
            if (!knownRuleIds.count(current)) break;
            onPath.insert(current);
            path.push_back(current);
            auto edge = escalationEdge.find(current);
            if (edge == escalationEdge.end()) break;
            current = edge->second;
        }
    }

    // Coverage of every fault that the platform can raise.
    std::vector<CoverageRequirement> requirements;
    for (const Partition& partition : config.partitions) {
        requirements.push_back({HmEvent::MemoryViolation, partition.id, partition.id,
                               "HM_COVERAGE_MISSING",
                               "memory out-of-bounds violation"});
        requirements.push_back({HmEvent::DeadlineMiss, partition.id, partition.id,
                               "HM_COVERAGE_MISSING",
                               "scheduling deadline/timeout"});
    }
    for (const Port& port : config.ports) {
        requirements.push_back({HmEvent::PortTimeout, port.id, port.source,
                               "HM_COVERAGE_MISSING",
                               "port timeout on " + std::string(portKindCode(port.kind)) +
                                   " port"});
    }

    for (const CoverageRequirement& requirement : requirements) {
        const HmRule* rule = findCoveringRule(config, requirement.event, requirement.entity,
                                               requirement.owner);
        if (rule == nullptr) {
            report.addError(
                requirement.code,
                "No hierarchical health-monitor rule covers " + requirement.description +
                    " for entity '" + requirement.entity +
                    "' (checked partition table and module table)",
                "health_monitor", {requirement.entity});
            continue;
        }

        // Safety-critical faults must not be swallowed by an Ignore action at
        // the effective end of the escalation chain.
        const HmRule* terminal = resolveTerminalRule(config, rule);
        if (terminal != nullptr && terminal->action == HmAction::Ignore &&
            (requirement.event == HmEvent::MemoryViolation ||
             requirement.event == HmEvent::DeadlineMiss)) {
            report.addError(
                "HM_ACTION_IGNORES_FAULT",
                "Effective recovery for " + requirement.description + " on '" + requirement.entity +
                    "' resolves to action 'ignore' (rule '" + terminal->id +
                    "'); out-of-bounds and deadline faults require deterministic recovery",
                "health_monitor", {requirement.entity, terminal->id});
        }
    }
}

} // namespace arinc653::detail
