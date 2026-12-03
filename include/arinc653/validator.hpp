#pragma once

#include "arinc653/report.hpp"
#include "arinc653/types.hpp"

#include <string>

namespace arinc653 {

// Policy for data flows that cross safety-criticality levels.
enum class CriticalityFlowPolicy {
    Off,                 // do not analyse criticality crossing
    Report,              // emit advisory findings (default)
    EnforceHighToLow     // lower-assurance -> higher-assurance flow is an error
};

struct ValidationOptions {
    bool check_memory = true;             // memory map / partition ranges
    bool check_schedule = true;           // static time-window table
    bool check_ports = true;              // sampling / queuing ports
    bool check_health_monitor = true;     // hierarchical HM tables
    bool check_cascade = true;            // cascading-failure propagation
    bool check_alignment = true;          // base/size alignment rules
    U64 default_alignment = 4096;         // used when platform.alignment is 0
    CriticalityFlowPolicy criticality_flow = CriticalityFlowPolicy::Report;
    bool warnings_as_errors = false;      // deployment gate treats warnings as blocking
};

// Runs every enabled verification engine against the configuration and
// returns the aggregated report. Pure function: no I/O, no global state.
ValidationReport validate(const SystemConfig& config,
                          const ValidationOptions& options = {});

// Parses + loads + validates JSON text in one call. Malformed JSON is turned
// into a single CONFIG_PARSE_ERROR finding instead of throwing.
ValidationReport validateJsonText(const std::string& jsonText,
                                  const ValidationOptions& options = {});

// Reads a JSON configuration file and validates it. Throws std::runtime_error
// on I/O failure; malformed JSON becomes a CONFIG_PARSE_ERROR finding.
ValidationReport validateJsonFile(const std::string& path,
                                  const ValidationOptions& options = {});

// Deployment gate: true when the report contains no Error and, when
// warnings_as_errors is set, no Warning either.
bool acceptedForDeployment(const ValidationReport& report,
                           const ValidationOptions& options);

} // namespace arinc653
