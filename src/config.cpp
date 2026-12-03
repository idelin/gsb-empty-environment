#include "arinc653/config.hpp"

#include <cctype>
#include <fstream>
#include <limits>
#include <sstream>
#include <stdexcept>
#include <string>

namespace arinc653 {

namespace {

std::string trimCopy(const std::string& text) {
    std::size_t begin = 0;
    while (begin < text.size() &&
           std::isspace(static_cast<unsigned char>(text[begin]))) {
        ++begin;
    }
    std::size_t end = text.size();
    while (end > begin && std::isspace(static_cast<unsigned char>(text[end - 1]))) {
        --end;
    }
    return text.substr(begin, end - begin);
}

bool readU64Field(const json::Value& object, const char* key, U64 fallback,
                  const std::string& path, std::vector<Finding>& findings, U64& out) {
    const json::Value* value = object.find(key);
    if (value == nullptr) {
        out = fallback;
        return true;
    }
    if (value->isNumber()) {
        out = value->asUInt(fallback);
        return true;
    }
    if (value->isString()) {
        try {
            out = parseSizeLiteral(value->asString());
            return true;
        } catch (const std::exception&) {
            findings.emplace_back(Severity::Error, "CONFIG_INVALID_VALUE",
                                  std::string("Field '") + key + "' is not a valid size/integer literal: '" +
                                      value->asString() + "'",
                                  path + "." + key);
            out = fallback;
            return false;
        }
    }
    findings.emplace_back(Severity::Error, "CONFIG_INVALID_VALUE",
                          std::string("Field '") + key + "' must be a number or a string literal",
                          path + "." + key);
    out = fallback;
    return false;
}

std::string readStringField(const json::Value& object, const char* key,
                            const std::string& fallback = {}) {
    const json::Value* value = object.find(key);
    if (value != nullptr && value->isString()) return value->asString();
    if (value != nullptr && value->isNumber()) {
        return std::to_string(value->asInt());
    }
    return fallback;
}

void loadMemoryRegions(const json::Value& arrayValue, const std::string& path,
                       std::vector<MemoryRegion>& regions, std::vector<Finding>& findings) {
    if (!arrayValue.isArray()) {
        findings.emplace_back(Severity::Error, "CONFIG_INVALID_VALUE",
                              "Memory configuration must be an array", path);
        return;
    }
    const auto& array = arrayValue.asArray();
    for (std::size_t i = 0; i < array.size(); ++i) {
        const json::Value& item = array[i];
        const std::string itemPath = path + "[" + std::to_string(i) + "]";
        if (!item.isObject()) {
            findings.emplace_back(Severity::Error, "CONFIG_INVALID_VALUE",
                                  "Memory region must be a JSON object", itemPath);
            continue;
        }
        MemoryRegion region;
        region.id = readStringField(item, "id");
        region.kind = readStringField(item, "kind", "ram");
        readU64Field(item, "base", 0, itemPath, findings, region.base);
        readU64Field(item, "size", 0, itemPath, findings, region.size);
        regions.push_back(std::move(region));
    }
}

void loadRules(const json::Value& arrayValue, const std::string& path,
               const std::string& tableOwner, std::vector<HmRule>& rules,
               std::vector<Finding>& findings) {
    if (!arrayValue.isArray()) {
        findings.emplace_back(Severity::Error, "CONFIG_INVALID_VALUE",
                              "HM rule table must be an array", path);
        return;
    }
    const auto& array = arrayValue.asArray();
    for (std::size_t i = 0; i < array.size(); ++i) {
        const json::Value& item = array[i];
        const std::string itemPath = path + "[" + std::to_string(i) + "]";
        if (!item.isObject()) {
            findings.emplace_back(Severity::Error, "CONFIG_INVALID_VALUE",
                                  "HM rule must be a JSON object", itemPath);
            continue;
        }
        HmRule rule;
        rule.id = readStringField(item, "id");
        if (rule.id.empty()) {
            rule.id = "__auto_" + tableOwner + "_rule_" + std::to_string(i);
        }
        rule.target = readStringField(item, "target", "*");
        rule.escalatesTo = readStringField(item, "escalates_to", readStringField(item, "escalate", ""));

        std::string eventText = readStringField(item, "event", "partition_fault");
        HmEvent event;
        if (!parseHmEvent(eventText, event)) {
            findings.emplace_back(Severity::Error, "CONFIG_INVALID_ENUM",
                                  "Unknown HM event '" + eventText + "'", itemPath + ".event");
            event = HmEvent::PartitionFault;
        }
        rule.event = event;

        std::string actionText = readStringField(item, "action", "log");
        HmAction action;
        if (!parseHmAction(actionText, action)) {
            findings.emplace_back(Severity::Error, "CONFIG_INVALID_ENUM",
                                  "Unknown HM action '" + actionText + "'", itemPath + ".action");
            action = HmAction::Log;
        }
        rule.action = action;
        rules.push_back(std::move(rule));
    }
}

} // namespace

U64 parseSizeLiteral(const std::string& text) {
    std::string value = trimCopy(text);
    if (value.empty()) throw std::invalid_argument("empty size literal");

    U64 multiplier = 1;
    char suffix = static_cast<char>(std::tolower(static_cast<unsigned char>(value.back())));
    if (suffix == 'k' || suffix == 'm' || suffix == 'g' || suffix == 't') {
        value.pop_back();
        switch (suffix) {
        case 'k': multiplier = 1ULL << 10; break;
        case 'm': multiplier = 1ULL << 20; break;
        case 'g': multiplier = 1ULL << 30; break;
        case 't': multiplier = 1ULL << 40; break;
        }
    }
    // Also tolerate explicit "KiB"/"MB" style suffixes by trimming letters.
    while (!value.empty() &&
           std::isalpha(static_cast<unsigned char>(value.back()))) {
        value.pop_back();
    }
    value = trimCopy(value);

    U64 base = 0;
    std::size_t consumed = 0;
    if (value.size() > 2 && value[0] == '0' && (value[1] == 'x' || value[1] == 'X')) {
        base = std::stoull(value.substr(2), &consumed, 16);
        if (consumed != value.size() - 2) throw std::invalid_argument("bad hex literal");
    } else {
        base = std::stoull(value, &consumed, 10);
        if (consumed != value.size()) throw std::invalid_argument("bad integer literal");
    }
    if (base > std::numeric_limits<U64>::max() / multiplier) {
        throw std::overflow_error("size literal overflow");
    }
    return base * multiplier;
}

ConfigParseException::ConfigParseException(std::string message, std::size_t offset,
                                           int line, int column)
    : std::runtime_error(message), offset_(offset), line_(line), column_(column) {
    std::ostringstream out;
    out << message << " (line " << line << ", column " << column << ", offset " << offset << ')';
    formatted_ = out.str();
}

const char* ConfigParseException::what() const noexcept {
    return formatted_.c_str();
}

ConfigLoadResult loadConfigFromText(const std::string& text) {
    try {
        json::Value root = json::parse(text);
        return loadConfigFromJson(root);
    } catch (const json::ParseError& error) {
        throw ConfigParseException(error.what(), error.offset(), error.line(), error.column());
    }
}

ConfigLoadResult loadConfigFromFile(const std::string& path) {
    std::ifstream stream(path, std::ios::binary);
    if (!stream) {
        throw std::runtime_error("cannot open configuration file: " + path);
    }
    std::ostringstream buffer;
    buffer << stream.rdbuf();
    return loadConfigFromText(buffer.str());
}

ConfigLoadResult loadConfigFromJson(const json::Value& root) {
    ConfigLoadResult result;
    std::vector<Finding>& findings = result.findings;
    SystemConfig& config = result.config;

    if (!root.isObject()) {
        findings.emplace_back(Severity::Error, "CONFIG_ROOT_INVALID",
                              "Configuration root must be a JSON object", "$");
        return result;
    }

    config.schema = readStringField(root, "schema", config.schema);

    if (const json::Value* platform = root.find("platform")) {
        if (!platform->isObject()) {
            findings.emplace_back(Severity::Error, "CONFIG_INVALID_VALUE",
                                  "'platform' must be a JSON object", "platform");
        } else {
            config.platform.name = readStringField(*platform, "name", config.platform.name);
            readU64Field(*platform, "alignment", config.platform.alignment, "platform",
                         findings, config.platform.alignment);
            const json::Value* memory = platform->find("memory");
            if (memory != nullptr) {
                loadMemoryRegions(*memory, "platform.memory", config.platform.memory, findings);
            }
        }
    }

    if (const json::Value* partitions = root.find("partitions")) {
        if (!partitions->isArray()) {
            findings.emplace_back(Severity::Error, "CONFIG_INVALID_VALUE",
                                  "'partitions' must be an array", "partitions");
        } else {
            const auto& array = partitions->asArray();
            for (std::size_t i = 0; i < array.size(); ++i) {
                const json::Value& item = array[i];
                const std::string path = "partitions[" + std::to_string(i) + "]";
                if (!item.isObject()) {
                    findings.emplace_back(Severity::Error, "CONFIG_INVALID_VALUE",
                                          "Partition must be a JSON object", path);
                    continue;
                }
                Partition partition;
                partition.id = readStringField(item, "id");
                partition.name = readStringField(item, "name", partition.id);
                std::string criticalityText = readStringField(item, "criticality", "non_safety");
                if (!parseCriticality(criticalityText, partition.criticality)) {
                    findings.emplace_back(Severity::Error, "CONFIG_INVALID_ENUM",
                                          "Unknown criticality level '" + criticalityText + "'",
                                          path + ".criticality");
                    partition.criticality = Criticality::NonSafety;
                }
                if (const json::Value* memory = item.find("memory")) {
                    loadMemoryRegions(*memory, path + ".memory", partition.memory, findings);
                }
                config.partitions.push_back(std::move(partition));
            }
        }
    }

    if (const json::Value* schedule = root.find("schedule")) {
        if (!schedule->isObject()) {
            findings.emplace_back(Severity::Error, "CONFIG_INVALID_VALUE",
                                  "'schedule' must be a JSON object", "schedule");
        } else {
            readU64Field(*schedule, "major_frame_us", 0, "schedule", findings,
                         config.schedule.majorFrameUs);
            const json::Value* windows = schedule->find("windows");
            if (windows != nullptr) {
                if (!windows->isArray()) {
                    findings.emplace_back(Severity::Error, "CONFIG_INVALID_VALUE",
                                          "'schedule.windows' must be an array", "schedule.windows");
                } else {
                    const auto& array = windows->asArray();
                    for (std::size_t i = 0; i < array.size(); ++i) {
                        const json::Value& item = array[i];
                        const std::string path = "schedule.windows[" + std::to_string(i) + "]";
                        if (!item.isObject()) {
                            findings.emplace_back(Severity::Error, "CONFIG_INVALID_VALUE",
                                                  "Time window must be a JSON object", path);
                            continue;
                        }
                        TimeWindow window;
                        window.id = readStringField(item, "id");
                        window.partition = readStringField(item, "partition");
                        readU64Field(item, "start_us", 0, path, findings, window.startUs);
                        readU64Field(item, "duration_us", 0, path, findings, window.durationUs);
                        config.schedule.windows.push_back(std::move(window));
                    }
                }
            }
        }
    }

    if (const json::Value* ports = root.find("ports")) {
        if (!ports->isArray()) {
            findings.emplace_back(Severity::Error, "CONFIG_INVALID_VALUE",
                                  "'ports' must be an array", "ports");
        } else {
            const auto& array = ports->asArray();
            for (std::size_t i = 0; i < array.size(); ++i) {
                const json::Value& item = array[i];
                const std::string path = "ports[" + std::to_string(i) + "]";
                if (!item.isObject()) {
                    findings.emplace_back(Severity::Error, "CONFIG_INVALID_VALUE",
                                          "Port must be a JSON object", path);
                    continue;
                }
                Port port;
                port.id = readStringField(item, "id");
                port.name = readStringField(item, "name", port.id);
                std::string kindText = readStringField(item, "kind", "sampling");
                if (!parsePortKind(kindText, port.kind)) {
                    findings.emplace_back(Severity::Error, "CONFIG_INVALID_ENUM",
                                          "Unknown port kind '" + kindText + "'", path + ".kind");
                    port.kind = PortKind::Sampling;
                }
                port.source = readStringField(item, "source");
                if (const json::Value* destinations = item.find("destinations")) {
                    if (destinations->isArray()) {
                        for (const json::Value& destination : destinations->asArray()) {
                            if (destination.isString()) {
                                port.destinations.push_back(destination.asString());
                            } else if (destination.isNumber()) {
                                port.destinations.push_back(std::to_string(destination.asInt()));
                            }
                        }
                    } else {
                        findings.emplace_back(Severity::Error, "CONFIG_INVALID_VALUE",
                                              "'destinations' must be an array of partition ids",
                                              path + ".destinations");
                    }
                }
                readU64Field(item, "max_message_size", 0, path, findings, port.maxMessageSize);
                readU64Field(item, "queue_capacity", 0, path, findings, port.queueCapacity);
                readU64Field(item, "refresh_period_us", 0, path, findings, port.refreshPeriodUs);
                readU64Field(item, "validity_timeout_us", 0, path, findings,
                             port.validityTimeoutUs);
                readU64Field(item, "receive_timeout_us", 0, path, findings,
                             port.receiveTimeoutUs);
                config.ports.push_back(std::move(port));
            }
        }
    }

    if (const json::Value* hm = root.find("health_monitor")) {
        if (!hm->isObject()) {
            findings.emplace_back(Severity::Error, "CONFIG_INVALID_VALUE",
                                  "'health_monitor' must be a JSON object", "health_monitor");
        } else {
            if (const json::Value* moduleRules = hm->find("module")) {
                config.hm.module.owner = "MODULE";
                loadRules(*moduleRules, "health_monitor.module", "MODULE",
                          config.hm.module.rules, findings);
            }
            if (const json::Value* partitionTables = hm->find("partitions")) {
                if (!partitionTables->isObject()) {
                    findings.emplace_back(Severity::Error, "CONFIG_INVALID_VALUE",
                                          "'health_monitor.partitions' must be an object",
                                          "health_monitor.partitions");
                } else {
                    for (const auto& entry : partitionTables->asObject()) {
                        HmTable table;
                        table.owner = entry.first;
                        loadRules(entry.second, "health_monitor.partitions." + entry.first,
                                   entry.first, table.rules, findings);
                        config.hm.partitions.emplace(entry.first, std::move(table));
                    }
                }
            }
        }
    }

    return result;
}

} // namespace arinc653
