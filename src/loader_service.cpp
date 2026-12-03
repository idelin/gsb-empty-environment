#include "arinc653/loader_service.hpp"

#include "arinc653/config.hpp"

#include "detail/checks.hpp"

#include <fstream>
#include <sstream>
#include <utility>

namespace arinc653 {

DeploymentRejected::DeploymentRejected(ValidationReport report)
    : std::runtime_error("ARINC 653 configuration verification gate rejected deployment"),
      report_(std::move(report)) {}

PartitionLoadingService::PartitionLoadingService(ValidationOptions options)
    : options_(options) {}

ValidationReport PartitionLoadingService::inspect(const SystemConfig& config) const {
    return validate(config, options_);
}

ValidationReport PartitionLoadingService::inspectJsonText(const std::string& jsonText) const {
    return validateJsonText(jsonText, options_);
}

LoadOutcome PartitionLoadingService::load(const SystemConfig& config) const {
    LoadOutcome outcome;
    outcome.report = validate(config, options_);
    outcome.accepted = acceptedForDeployment(outcome.report, options_);
    if (!outcome.accepted) {
        outcome.trace.push_back("loader: verification gate rejected configuration; "
                                "no partition will be loaded");
        return outcome;
    }

    outcome.trace.push_back("loader: verification gate passed");

    for (const Partition& partition : config.partitions) {
        LoadedPartition loaded;
        loaded.id = partition.id;
        loaded.name = partition.name;
        loaded.criticality = partition.criticality;

        for (const MemoryRegion& region : partition.memory) {
            LoadedMemoryMapping mapping;
            mapping.partitionId = partition.id;
            mapping.regionId = region.id;
            mapping.base = region.base;
            mapping.size = region.size;
            for (std::size_t i = 0; i < config.platform.memory.size(); ++i) {
                const MemoryRegion& platformRegion = config.platform.memory[i];
                U64 end = 0;
                if (detail::checkedEnd(region.base, region.size, end) &&
                    platformRegion.base <= region.base &&
                    end <= platformRegion.exclusiveEnd()) {
                    mapping.platformRegionIndex = i;
                    break;
                }
            }
            loaded.memory.push_back(mapping);
        }

        for (const TimeWindow& window : config.schedule.windows) {
            if (window.partition != partition.id) continue;
            LoadedWindow loadedWindow;
            loadedWindow.partitionId = partition.id;
            loadedWindow.windowId = window.id;
            loadedWindow.startUs = window.startUs;
            loadedWindow.durationUs = window.durationUs;
            loaded.windows.push_back(loadedWindow);
        }

        for (const Port& port : config.ports) {
            if (port.source == partition.id) loaded.sourcedPorts.push_back(port.id);
            for (const std::string& destination : port.destinations) {
                if (destination == partition.id) {
                    loaded.consumedPorts.push_back(port.id);
                    break;
                }
            }
        }

        auto hmIt = config.hm.partitions.find(partition.id);
        if (hmIt != config.hm.partitions.end()) {
            for (const HmRule& rule : hmIt->second.rules) {
                loaded.hmRuleIds.push_back(rule.id);
            }
        }

        outcome.trace.push_back(
            "loader: partition '" + partition.id + "' (" +
            criticalityCode(partition.criticality) + ") mapped " +
            std::to_string(loaded.memory.size()) + " memory region(s), assigned " +
            std::to_string(loaded.windows.size()) + " time window(s), publishes " +
            std::to_string(loaded.sourcedPorts.size()) + " port(s), consumes " +
            std::to_string(loaded.consumedPorts.size()) + " port(s), binds " +
            std::to_string(loaded.hmRuleIds.size()) + " partition HM rule(s)");
        outcome.partitions.push_back(std::move(loaded));
    }

    for (const Port& port : config.ports) {
        LoadedPortBinding binding;
        binding.portId = port.id;
        binding.kind = port.kind;
        binding.source = port.source;
        binding.destinations = port.destinations;
        outcome.portBindings.push_back(std::move(binding));
        outcome.trace.push_back("loader: bound " + std::string(portKindCode(port.kind)) +
                                " port '" + port.id + "' " + port.source + " -> " +
                                [&] {
                                    std::string joined;
                                    for (std::size_t i = 0; i < port.destinations.size(); ++i) {
                                        if (i) joined += ", ";
                                        joined += port.destinations[i];
                                    }
                                    return joined;
                                }());
    }

    outcome.trace.push_back("loader: all " + std::to_string(outcome.partitions.size()) +
                            " partition(s) loaded into isolated memory spaces");
    return outcome;
}

LoadOutcome PartitionLoadingService::loadJsonText(const std::string& jsonText) const {
    LoadOutcome outcome;
    ConfigLoadResult loaded;
    try {
        loaded = loadConfigFromText(jsonText);
    } catch (const ConfigParseException& error) {
        outcome.report.addError("CONFIG_PARSE_ERROR", error.what(), "$");
        outcome.accepted = false;
        outcome.trace.push_back("loader: configuration parse failed; load aborted");
        return outcome;
    }

    LoadOutcome result = load(loaded.config);
    for (Finding& finding : loaded.findings) {
        result.report.add(std::move(finding));
    }
    result.accepted = acceptedForDeployment(result.report, options_);
    if (!result.accepted && result.partitions.empty()) {
        result.trace.insert(result.trace.begin(),
                            "loader: schema diagnostics rejected configuration; load aborted");
    }
    return result;
}

LoadOutcome PartitionLoadingService::loadJsonFile(const std::string& path) const {
    std::ifstream stream(path, std::ios::binary);
    if (!stream) {
        LoadOutcome outcome;
        outcome.report.addError("CONFIG_IO_ERROR", "cannot open configuration file: " + path,
                                path);
        outcome.accepted = false;
        return outcome;
    }
    std::ostringstream buffer;
    buffer << stream.rdbuf();
    return loadJsonText(buffer.str());
}

LoadOutcome PartitionLoadingService::loadOrThrow(const SystemConfig& config) const {
    LoadOutcome outcome = load(config);
    if (!outcome.accepted) {
        throw DeploymentRejected(outcome.report);
    }
    return outcome;
}

} // namespace arinc653
