#include "detail/checks.hpp"

#include <map>
#include <set>

namespace arinc653::detail {

const HmRule* findCoveringRule(const SystemConfig& config, HmEvent event,
                               const std::string& entity,
                               const std::string& partitionOwner) {
    auto consider = [&](const HmTable& table) -> const HmRule* {
        for (const HmRule& rule : table.rules) {
            if (rule.event == event && targetMatches(rule.target, entity)) {
                return &rule;
            }
        }
        return nullptr;
    };

    if (!partitionOwner.empty()) {
        auto it = config.hm.partitions.find(partitionOwner);
        if (it != config.hm.partitions.end()) {
            if (const HmRule* rule = consider(it->second)) return rule;
        }
    }
    return consider(config.hm.module);
}

const HmRule* resolveTerminalRule(const SystemConfig& config, const HmRule* rule) {
    if (rule == nullptr) return nullptr;
    std::set<std::string> visited;
    const HmRule* current = rule;
    while (current != nullptr && current->action == HmAction::Escalate) {
        if (current->escalatesTo.empty()) return current;
        if (!visited.insert(current->id).second) return current; // cycle guard
        const HmRule* next = findHmRule(config, current->escalatesTo);
        if (next == nullptr) return current;
        current = next;
    }
    return current;
}

void checkIdentifiers(const SystemConfig& config, ValidationReport& report) {
    std::set<std::string> partitionIds;
    for (std::size_t i = 0; i < config.partitions.size(); ++i) {
        const Partition& partition = config.partitions[i];
        const std::string path = "partitions[" + std::to_string(i) + "].id";
        if (partition.id.empty()) {
            report.addError("PARTITION_ID_MISSING",
                            "Partition at index " + std::to_string(i) + " has no id", path);
            continue;
        }
        if (!partitionIds.insert(partition.id).second) {
            report.addError("PARTITION_DUPLICATE_ID",
                            "Duplicate partition id '" + partition.id + "'", path,
                            {partition.id});
        }
    }

    std::set<std::string> windowIds;
    for (std::size_t i = 0; i < config.schedule.windows.size(); ++i) {
        const TimeWindow& window = config.schedule.windows[i];
        if (window.id.empty()) continue;
        const std::string path = "schedule.windows[" + std::to_string(i) + "].id";
        if (!windowIds.insert(window.id).second) {
            report.addError("WINDOW_DUPLICATE_ID",
                            "Duplicate time window id '" + window.id + "'", path,
                            {window.id});
        }
    }

    std::set<std::string> portIds;
    for (std::size_t i = 0; i < config.ports.size(); ++i) {
        const Port& port = config.ports[i];
        if (port.id.empty()) {
            report.addError("PORT_ID_MISSING",
                           "Port at index " + std::to_string(i) + " has no id",
                           "ports[" + std::to_string(i) + "].id");
            continue;
        }
        if (!portIds.insert(port.id).second) {
            report.addError("PORT_DUPLICATE_ID", "Duplicate port id '" + port.id + "'",
                            "ports[" + std::to_string(i) + "].id", {port.id});
        }
    }

    std::set<std::string> ruleIds;
    auto checkRuleId = [&](const HmRule& rule, const std::string& path) {
        if (rule.id.empty()) {
            report.addError("HM_RULE_ID_MISSING", "Health-monitor rule has no id", path);
            return;
        }
        if (!ruleIds.insert(rule.id).second) {
            report.addError("HM_RULE_DUPLICATE_ID",
                            "Duplicate health-monitor rule id '" + rule.id + "'", path,
                            {rule.id});
        }
    };
    for (std::size_t i = 0; i < config.hm.module.rules.size(); ++i) {
        checkRuleId(config.hm.module.rules[i],
                    "health_monitor.module[" + std::to_string(i) + "].id");
    }
    for (const auto& entry : config.hm.partitions) {
        for (std::size_t i = 0; i < entry.second.rules.size(); ++i) {
            checkRuleId(entry.second.rules[i],
                        "health_monitor.partitions." + entry.first + "[" +
                            std::to_string(i) + "].id");
        }
    }
}

} // namespace arinc653::detail
