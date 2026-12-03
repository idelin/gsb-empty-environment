#include "detail/checks.hpp"

#include <set>

namespace arinc653::detail {

void checkPorts(const SystemConfig& config, const ValidationOptions& options,
                ValidationReport& report) {
    if (!options.check_ports) return;

    for (std::size_t i = 0; i < config.ports.size(); ++i) {
        const Port& port = config.ports[i];
        const std::string path = "ports[" + std::to_string(i) + "]";
        const std::string label =
            port.id.empty() ? ("port #" + std::to_string(i)) : ("port '" + port.id + "'");

        if (port.maxMessageSize == 0) {
            report.addError("PORT_INVALID_MAX_MESSAGE_SIZE",
                            label + " declares max_message_size = 0", path + ".max_message_size",
                            {port.id});
        }

        if (port.source.empty()) {
            report.addError("PORT_NO_SOURCE", label + " has no source partition",
                            path + ".source", {port.id});
        } else if (findPartition(config, port.source) == nullptr) {
            report.addError("PORT_UNKNOWN_SOURCE",
                            label + " source partition '" + port.source + "' does not exist",
                            path + ".source", {port.id, port.source});
        }

        if (port.destinations.empty()) {
            report.addError("PORT_NO_DESTINATION",
                            label + " has no destination partition(s)", path + ".destinations",
                            {port.id});
        }

        std::set<std::string> seenDestinations;
        for (std::size_t d = 0; d < port.destinations.size(); ++d) {
            const std::string& destination = port.destinations[d];
            const std::string destPath =
                path + ".destinations[" + std::to_string(d) + "]";
            if (destination.empty()) {
                report.addError("PORT_DESTINATION_MISSING",
                                label + " has an empty destination id", destPath, {port.id});
                continue;
            }
            if (findPartition(config, destination) == nullptr) {
                report.addError("PORT_UNKNOWN_DESTINATION",
                                label + " destination partition '" + destination +
                                    "' does not exist",
                                destPath, {port.id, destination});
            }
            if (!seenDestinations.insert(destination).second) {
                report.addWarning("PORT_DUPLICATE_DESTINATION",
                                  label + " lists destination '" + destination + "' more than once",
                                  destPath, {port.id, destination});
            }
            if (!port.source.empty() && destination == port.source) {
                report.addError("PORT_SELF_LOOP",
                                label + " connects partition '" + destination +
                                    "' to itself; ports must cross partition boundaries",
                                destPath, {port.id, destination});
            }
        }

        if (port.kind == PortKind::Queuing && port.queueCapacity == 0) {
            report.addError("QUEUE_INVALID_CAPACITY",
                            "Queuing " + label + " declares queue_capacity = 0; at least one "
                            "buffered message slot is required",
                            path + ".queue_capacity", {port.id});
        }

        if (port.kind == PortKind::Sampling && port.refreshPeriodUs > 0 &&
            port.validityTimeoutUs > 0 &&
            port.validityTimeoutUs < port.refreshPeriodUs) {
            report.addWarning(
                "PORT_TIMEOUT_SHORTER_THAN_REFRESH",
                "Sampling " + label + " validity timeout (" +
                    std::to_string(port.validityTimeoutUs) +
                    " us) is shorter than its refresh period (" +
                    std::to_string(port.refreshPeriodUs) +
                    " us); fresh data can never be observed before expiry",
                path + ".validity_timeout_us", {port.id});
        }

        // Criticality-aware information-flow policy. A port is the only legal
        // channel between partitions; the policy decides whether a flow that
        // crosses assurance levels is advisory or blocking.
        if (options.criticality_flow != CriticalityFlowPolicy::Off) {
            const Partition* source = findPartition(config, port.source);
            for (const std::string& destinationId : port.destinations) {
                const Partition* destination = findPartition(config, destinationId);
                if (source == nullptr || destination == nullptr) continue;
                if (source->criticality == destination->criticality) continue;
                const bool lowerToHigher =
                    static_cast<int>(source->criticality) <
                    static_cast<int>(destination->criticality);
                const std::string detail =
                    "Unidirectional " + std::string(portKindCode(port.kind)) + " port '" +
                    port.id + "' flows " + source->id + " (" +
                    criticalityCode(source->criticality) + ") -> " + destination->id + " (" +
                    criticalityCode(destination->criticality) + ")";
                if (options.criticality_flow == CriticalityFlowPolicy::EnforceHighToLow &&
                    lowerToHigher) {
                    report.addError("CRITICALITY_FLOW_VIOLATION",
                                    detail + " violates high-to-low criticality flow policy",
                                    path, {port.id, source->id, destination->id});
                } else if (lowerToHigher) {
                    report.addWarning("CROSS_CRITICALITY_FLOW",
                                      detail + "; lower-assurance partition feeds a higher-assurance "
                                      "partition and requires explicit HM timeout/error coverage",
                                      path, {port.id, source->id, destination->id});
                } else {
                    report.addInfo("CROSS_CRITICALITY_FLOW", detail +
                                   "; high-assurance to lower-assurance flow", path,
                                   {port.id, source->id, destination->id});
                }
            }
        }
    }
}

} // namespace arinc653::detail
