#pragma once

#include "arinc653/report.hpp"
#include "arinc653/types.hpp"
#include "arinc653/validator.hpp"

#include <stdexcept>
#include <string>
#include <vector>

namespace arinc653 {

// A memory mapping established while loading a partition.
struct LoadedMemoryMapping {
    std::string partitionId;
    std::string regionId;
    U64 base = 0;
    U64 size = 0;
    std::size_t platformRegionIndex = 0;
};

// A time window assigned to a loaded partition.
struct LoadedWindow {
    std::string partitionId;
    std::string windowId;
    U64 startUs = 0;
    U64 durationUs = 0;
};

// A port binding established between loaded partitions.
struct LoadedPortBinding {
    std::string portId;
    PortKind kind = PortKind::Sampling;
    std::string source;
    std::vector<std::string> destinations;
};

// The deterministic in-memory image of a partition accepted by the loader.
struct LoadedPartition {
    std::string id;
    std::string name;
    Criticality criticality = Criticality::NonSafety;
    std::vector<LoadedMemoryMapping> memory;
    std::vector<LoadedWindow> windows;
    std::vector<std::string> sourcedPorts;
    std::vector<std::string> consumedPorts;
    std::vector<std::string> hmRuleIds;
};

// Outcome of a partition-loading service call. When `accepted` is false the
// loader must refuse to instantiate any partition.
struct LoadOutcome {
    bool accepted = false;
    ValidationReport report;
    std::vector<LoadedPartition> partitions;
    std::vector<LoadedPortBinding> portBindings;
    std::vector<std::string> trace;
};

// Raised by loadOrThrow when the deployment gate rejects the configuration.
class DeploymentRejected : public std::runtime_error {
public:
    explicit DeploymentRejected(ValidationReport report);
    const ValidationReport& report() const noexcept { return report_; }

private:
    ValidationReport report_;
};

// Partition loading service front door: every load request first passes the
// ARINC 653 configuration verification gate. This is the integration point
// used by the avionics partition loader.
class PartitionLoadingService {
public:
    explicit PartitionLoadingService(ValidationOptions options = {});

    // Validates without building load images.
    ValidationReport inspect(const SystemConfig& config) const;
    ValidationReport inspectJsonText(const std::string& jsonText) const;

    // Runs the gate and, only when accepted, builds the deterministic load
    // image (memory mappings, window assignments, port bindings).
    LoadOutcome load(const SystemConfig& config) const;
    LoadOutcome loadJsonText(const std::string& jsonText) const;
    LoadOutcome loadJsonFile(const std::string& path) const;

    // Convenience gate that throws DeploymentRejected on rejection.
    LoadOutcome loadOrThrow(const SystemConfig& config) const;

    const ValidationOptions& options() const noexcept { return options_; }

private:
    ValidationOptions options_;
};

} // namespace arinc653
