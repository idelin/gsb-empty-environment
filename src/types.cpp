#include "arinc653/types.hpp"

#include <algorithm>
#include <cctype>

namespace arinc653 {

namespace {

std::string normalizeToken(std::string text) {
    std::string out;
    out.reserve(text.size());
    for (char ch : text) {
        if (ch == '_' || ch == '-' || ch == ' ') continue;
        out.push_back(static_cast<char>(std::tolower(static_cast<unsigned char>(ch))));
    }
    return out;
}

} // namespace

bool parseCriticality(const std::string& text, Criticality& out) {
    const std::string token = normalizeToken(text);
    if (token.empty() || token == "nonsafety" || token == "none" || token == "low" ||
        token == "0" || token == "level0") {
        out = Criticality::NonSafety;
        return true;
    }
    if (token == "dala" || token == "a" || token == "5" || token == "level5" || token == "critical5") {
        out = Criticality::DalA;
        return true;
    }
    if (token == "dalb" || token == "b" || token == "4" || token == "level4") {
        out = Criticality::DalB;
        return true;
    }
    if (token == "dalc" || token == "c" || token == "3" || token == "level3") {
        out = Criticality::DalC;
        return true;
    }
    if (token == "dald" || token == "d" || token == "2" || token == "level2") {
        out = Criticality::DalD;
        return true;
    }
    if (token == "dale" || token == "e" || token == "1" || token == "level1") {
        out = Criticality::DalE;
        return true;
    }
    return false;
}

const char* criticalityCode(Criticality criticality) {
    switch (criticality) {
    case Criticality::NonSafety: return "NON_SAFETY";
    case Criticality::DalE: return "DAL_E";
    case Criticality::DalD: return "DAL_D";
    case Criticality::DalC: return "DAL_C";
    case Criticality::DalB: return "DAL_B";
    case Criticality::DalA: return "DAL_A";
    }
    return "UNKNOWN";
}

const char* criticalityLabel(Criticality criticality) {
    switch (criticality) {
    case Criticality::NonSafety: return "non-safety";
    case Criticality::DalE: return "DO-178C DAL E";
    case Criticality::DalD: return "DO-178C DAL D";
    case Criticality::DalC: return "DO-178C DAL C";
    case Criticality::DalB: return "DO-178C DAL B";
    case Criticality::DalA: return "DO-178C DAL A";
    }
    return "unknown";
}

bool parsePortKind(const std::string& text, PortKind& out) {
    const std::string token = normalizeToken(text);
    if (token == "sampling" || token == "sample" || token == "sampleport") {
        out = PortKind::Sampling;
        return true;
    }
    if (token == "queuing" || token == "queue" || token == "queueing" || token == "queued") {
        out = PortKind::Queuing;
        return true;
    }
    return false;
}

const char* portKindCode(PortKind kind) {
    return kind == PortKind::Sampling ? "sampling" : "queuing";
}

const char* portKindLabel(PortKind kind) {
    return kind == PortKind::Sampling ? "sampling port" : "queuing port";
}

bool parseHmEvent(const std::string& text, HmEvent& out) {
    const std::string token = normalizeToken(text);
    if (token == "memoryviolation" || token == "memory" || token == "outofbounds" ||
        token == "boundary" || token == "memoryfault") {
        out = HmEvent::MemoryViolation;
        return true;
    }
    if (token == "deadlinemiss" || token == "deadline" || token == "timeout" ||
        token == "timetexceeded" || token == "scheduleoverrun" || token == "deadlineexceeded") {
        out = HmEvent::DeadlineMiss;
        return true;
    }
    if (token == "porttimeout" || token == "port" || token == "communicationtimeout" ||
        token == "messagetimeout") {
        out = HmEvent::PortTimeout;
        return true;
    }
    if (token == "partitionfault" || token == "partitionerror" || token == "partition") {
        out = HmEvent::PartitionFault;
        return true;
    }
    if (token == "processfault" || token == "processerror" || token == "process") {
        out = HmEvent::ProcessFault;
        return true;
    }
    if (token == "modulefault" || token == "moduleerror" || token == "module" ||
        token == "systemfault") {
        out = HmEvent::ModuleFault;
        return true;
    }
    return false;
}

const char* hmEventCode(HmEvent event) {
    switch (event) {
    case HmEvent::MemoryViolation: return "memory_violation";
    case HmEvent::DeadlineMiss: return "deadline_miss";
    case HmEvent::PortTimeout: return "port_timeout";
    case HmEvent::PartitionFault: return "partition_fault";
    case HmEvent::ProcessFault: return "process_fault";
    case HmEvent::ModuleFault: return "module_fault";
    }
    return "unknown";
}

bool parseHmAction(const std::string& text, HmAction& out) {
    const std::string token = normalizeToken(text);
    if (token == "ignore" || token == "none" || token == "noop") {
        out = HmAction::Ignore;
        return true;
    }
    if (token == "log" || token == "record" || token == "trace") {
        out = HmAction::Log;
        return true;
    }
    if (token == "restartprocess" || token == "restartprocesses" || token == "processrestart") {
        out = HmAction::RestartProcess;
        return true;
    }
    if (token == "restartpartition" || token == "partitionrestart") {
        out = HmAction::RestartPartition;
        return true;
    }
    if (token == "stoppartition" || token == "stoppartitions" || token == "partitionstop") {
        out = HmAction::StopPartition;
        return true;
    }
    if (token == "restartmodule" || token == "modulerestart" || token == "resetmodule" ||
        token == "modulereset" || token == "systemreset") {
        out = HmAction::RestartModule;
        return true;
    }
    if (token == "escalate" || token == "escalateto" || token == "escalation") {
        out = HmAction::Escalate;
        return true;
    }
    return false;
}

const char* hmActionCode(HmAction action) {
    switch (action) {
    case HmAction::Ignore: return "ignore";
    case HmAction::Log: return "log";
    case HmAction::RestartProcess: return "restart_process";
    case HmAction::RestartPartition: return "restart_partition";
    case HmAction::StopPartition: return "stop_partition";
    case HmAction::RestartModule: return "restart_module";
    case HmAction::Escalate: return "escalate";
    }
    return "unknown";
}

bool isTerminalHmAction(HmAction action) {
    return action != HmAction::Escalate;
}

const Partition* findPartition(const SystemConfig& config, const std::string& id) {
    for (const Partition& partition : config.partitions) {
        if (partition.id == id) return &partition;
    }
    return nullptr;
}

Partition* findPartitionMutable(SystemConfig& config, const std::string& id) {
    for (Partition& partition : config.partitions) {
        if (partition.id == id) return &partition;
    }
    return nullptr;
}

const Port* findPort(const SystemConfig& config, const std::string& id) {
    for (const Port& port : config.ports) {
        if (port.id == id) return &port;
    }
    return nullptr;
}

const HmRule* findHmRule(const SystemConfig& config, const std::string& ruleId) {
    for (const HmRule& rule : config.hm.module.rules) {
        if (rule.id == ruleId) return &rule;
    }
    for (const auto& entry : config.hm.partitions) {
        for (const HmRule& rule : entry.second.rules) {
            if (rule.id == ruleId) return &rule;
        }
    }
    return nullptr;
}

} // namespace arinc653
