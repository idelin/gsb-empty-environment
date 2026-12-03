#include "detail/checks.hpp"

#include <functional>
#include <map>
#include <set>
#include <vector>

namespace arinc653::detail {

namespace {

// A data-dependency edge producer -> consumer through one port.
struct FlowEdge {
    std::string producer;
    std::string consumer;
    std::string portId;
};

// The terminal recovery posture of a partition after its local HM chain.
enum class Posture {
    Unknown,
    Contained,      // concrete local/process/log recovery, partition stays up
    Restart,        // partition is restarted (bounded outage)
    Stopped,        // partition is stopped permanently
    ModuleReset     // escalation reaches module restart
};

Posture postureFor(const SystemConfig& config, const std::string& partitionId,
                    HmEvent event) {
    const HmRule* rule = findCoveringRule(config, event, partitionId, partitionId);
    if (rule == nullptr) return Posture::Unknown;
    const HmRule* terminal = resolveTerminalRule(config, rule);
    if (terminal == nullptr) return Posture::Unknown;
    switch (terminal->action) {
    case HmAction::StopPartition: return Posture::Stopped;
    case HmAction::RestartPartition: return Posture::Restart;
    case HmAction::RestartModule: return Posture::ModuleReset;
    case HmAction::RestartProcess:
    case HmAction::Log:
    case HmAction::Ignore:
        return Posture::Contained;
    case HmAction::Escalate:
        return Posture::Unknown;
    }
    return Posture::Unknown;
}

} // namespace

void checkCascade(const SystemConfig& config, const ValidationOptions& options,
                  ValidationReport& report) {
    if (!options.check_cascade) return;

    std::vector<FlowEdge> edges;
    std::map<std::string, std::vector<std::string>> graph;
    for (const Port& port : config.ports) {
        for (const std::string& destination : port.destinations) {
            edges.push_back({port.source, destination, port.id});
            graph[port.source].push_back(destination);
            graph[destination]; // ensure node exists
        }
    }

    // Propagation analysis: if a producer partition's out-of-bounds recovery
    // restarts or stops it, every consuming partition must have a deterministic
    // port-timeout recovery for the linking port; otherwise the fault cascades.
    for (const FlowEdge& edge : edges) {
        if (edge.producer.empty() || edge.consumer.empty()) continue;
        if (findPartition(config, edge.producer) == nullptr ||
            findPartition(config, edge.consumer) == nullptr) {
            continue; // endpoint errors are reported by checkPorts
        }

        const Posture memoryPosture = postureFor(config, edge.producer,
                                                 HmEvent::MemoryViolation);
        const Posture deadlinePosture = postureFor(config, edge.producer,
                                                    HmEvent::DeadlineMiss);
        const bool producerOutage = memoryPosture == Posture::Restart ||
                                    memoryPosture == Posture::Stopped ||
                                    deadlinePosture == Posture::Restart ||
                                    deadlinePosture == Posture::Stopped;
        const bool producerModuleReset = memoryPosture == Posture::ModuleReset ||
                                         deadlinePosture == Posture::ModuleReset;
        if (!producerOutage && !producerModuleReset) continue;

        // Module-level reset is the hierarchy's last-resort deterministic
        // recovery and is therefore treated as contained at this level.
        if (producerModuleReset && !producerOutage) continue;

        const HmRule* timeoutRule = findCoveringRule(config, HmEvent::PortTimeout,
                                                      edge.portId, edge.consumer);
        if (timeoutRule == nullptr) {
            report.addError(
                "CASCADE_UNPROTECTED_FLOW",
                "Failure of producer partition '" + edge.producer +
                    "' (recovery restarts/stops it) propagates through port '" + edge.portId +
                    "' to consumer '" + edge.consumer +
                    "' with no port_timeout health-monitor rule; the timeout can cascade into "
                    "a secondary failure",
                "ports." + edge.portId, {edge.producer, edge.consumer, edge.portId});
            continue;
        }

        const HmRule* terminal = resolveTerminalRule(config, timeoutRule);
        if (terminal != nullptr && terminal->action == HmAction::Ignore) {
            report.addError(
                "CASCADE_TIMEOUT_IGNORED",
                "Port timeout on '" + edge.portId + "' (producer '" + edge.producer +
                    "' -> consumer '" + edge.consumer + "') is recovered as 'ignore' by rule '" +
                    terminal->id + "'; cascading failure is not contained",
                "health_monitor", {edge.producer, edge.consumer, edge.portId, terminal->id});
        }
    }

    // Informational detection of cyclic data dependencies (legal via separate
    // unidirectional ports, but a review point for cascade reasoning).
    std::set<std::string> visited;
    std::set<std::string> reportedCycles;
    for (const auto& [start, neighbours] : graph) {
        (void)neighbours;
        if (visited.count(start)) continue;
        std::vector<std::string> stack;
        std::set<std::string> onStack;
        std::function<bool(const std::string&)> dfs = [&](const std::string& node) -> bool {
            visited.insert(node);
            stack.push_back(node);
            onStack.insert(node);
            auto it = graph.find(node);
            if (it != graph.end()) {
                for (const std::string& next : it->second) {
                    if (!graph.count(next)) continue;
                    if (onStack.count(next)) {
                        std::string cycle;
                        bool inCycle = false;
                        for (const std::string& member : stack) {
                            if (member == next) inCycle = true;
                            if (inCycle) {
                                if (!cycle.empty()) cycle += " -> ";
                                cycle += member;
                            }
                        }
                        cycle += " -> " + next;
                        if (reportedCycles.insert(next).second) {
                            report.addInfo("DATA_FLOW_CYCLE",
                                           "Cyclic data dependency detected across unidirectional "
                                           "ports: " + cycle +
                                               "; verify HM timeout coverage on every edge",
                                           "ports", {next});
                        }
                        continue;
                    }
                    if (!visited.count(next) && dfs(next)) return true;
                }
            }
            stack.pop_back();
            onStack.erase(node);
            return false;
        };
        dfs(start);
    }
}

} // namespace arinc653::detail
