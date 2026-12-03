#pragma once

#include <cstdint>
#include <map>
#include <string>
#include <vector>

namespace arinc653 {

using U64 = std::uint64_t;

// Safety assurance level of a partition (DO-178C style DAL ordering;
// larger value means higher assurance / criticality).
enum class Criticality {
    NonSafety = 0,
    DalE = 1,
    DalD = 2,
    DalC = 3,
    DalB = 4,
    DalA = 5
};

bool parseCriticality(const std::string& text, Criticality& out);
const char* criticalityCode(Criticality criticality);
const char* criticalityLabel(Criticality criticality);

// A half-open physical/partition memory range [base, base + size).
struct MemoryRegion {
    std::string id;
    U64 base = 0;
    U64 size = 0;
    std::string kind = "ram";

    U64 exclusiveEnd() const { return base + size; }
    bool contains(U64 address) const { return address >= base && address < exclusiveEnd(); }
};

// The shared computing platform: its physical memory map and default
// partitioning alignment.
struct Platform {
    std::string name = "platform";
    std::vector<MemoryRegion> memory;
    U64 alignment = 4096;
};

// An ARINC 653 partition: an isolated execution environment with its own
// memory ranges and safety criticality.
struct Partition {
    std::string id;
    std::string name;
    Criticality criticality = Criticality::NonSafety;
    std::vector<MemoryRegion> memory;
};

// One static time window inside the repeating major time frame.
struct TimeWindow {
    std::string id;
    std::string partition;
    U64 startUs = 0;
    U64 durationUs = 0;
};

// Static cyclic scheduling table (major time frame + windows).
struct Schedule {
    U64 majorFrameUs = 0;
    std::vector<TimeWindow> windows;
};

enum class PortKind {
    Sampling,
    Queuing
};

bool parsePortKind(const std::string& text, PortKind& out);
const char* portKindCode(PortKind kind);
const char* portKindLabel(PortKind kind);

// A unidirectional ARINC 653 communication port. Sampling ports carry the
// latest value (no queue depth); queuing ports buffer up to queueCapacity
// messages of at most maxMessageSize bytes.
struct Port {
    std::string id;
    std::string name;
    PortKind kind = PortKind::Sampling;
    std::string source;
    std::vector<std::string> destinations;
    U64 maxMessageSize = 0;
    U64 queueCapacity = 0;
    U64 refreshPeriodUs = 0;
    U64 validityTimeoutUs = 0;
    U64 receiveTimeoutUs = 0;
};

// Fault classes covered by the hierarchical health monitor.
enum class HmEvent {
    MemoryViolation,   // out-of-bounds / partition memory violation (越界)
    DeadlineMiss,      // scheduling deadline / time window overrun (超时)
    PortTimeout,       // sampling validity / queuing receive timeout
    PartitionFault,
    ProcessFault,
    ModuleFault
};

bool parseHmEvent(const std::string& text, HmEvent& out);
const char* hmEventCode(HmEvent event);

// Deterministic recovery actions defined by an HM table entry.
enum class HmAction {
    Ignore,
    Log,
    RestartProcess,
    RestartPartition,
    StopPartition,
    RestartModule,
    Escalate
};

bool parseHmAction(const std::string& text, HmAction& out);
const char* hmActionCode(HmAction action);
bool isTerminalHmAction(HmAction action);

// One health-monitor rule. `target` is a partition id, a port id, or "*"
// for a wildcard. `escalatesTo` names another rule in the hierarchy.
struct HmRule {
    std::string id;
    HmEvent event = HmEvent::PartitionFault;
    std::string target;
    HmAction action = HmAction::Log;
    std::string escalatesTo;
};

// A table at one hierarchy level. `owner` is the partition id for a
// partition-level table or "MODULE" for the module-level table.
struct HmTable {
    std::string owner = "MODULE";
    std::vector<HmRule> rules;
};

struct HealthMonitor {
    HmTable module;
    std::map<std::string, HmTable> partitions;
};

// Complete ARINC 653 deployment configuration under verification.
struct SystemConfig {
    std::string schema = "arinc653-config/1";
    Platform platform;
    std::vector<Partition> partitions;
    Schedule schedule;
    std::vector<Port> ports;
    HealthMonitor hm;
};

const Partition* findPartition(const SystemConfig& config, const std::string& id);
Partition* findPartitionMutable(SystemConfig& config, const std::string& id);
const Port* findPort(const SystemConfig& config, const std::string& id);
const HmRule* findHmRule(const SystemConfig& config, const std::string& ruleId);

} // namespace arinc653
