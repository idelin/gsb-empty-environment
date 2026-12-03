#include "arinc653/arinc653.hpp"

#include <fstream>
#include <iostream>
#include <sstream>
#include <string>
#include <vector>

#ifndef ARINC653_TEST_CONFIG_DIR
#define ARINC653_TEST_CONFIG_DIR "."
#endif

namespace {

int g_checks = 0;
int g_failures = 0;

void check(bool condition, const char* expression, const char* file, int line) {
    ++g_checks;
    if (!condition) {
        ++g_failures;
        std::cerr << "CHECK FAILED: " << expression << " (" << file << ':' << line << ")\n";
    }
}

#define CHECK(condition) ::check(static_cast<bool>(condition), #condition, __FILE__, __LINE__)
#define CHECK_EQ(actual, expected)                                                                 \
    do {                                                                                           \
        auto&& actualValue = (actual);                                                             \
        auto&& expectedValue = (expected);                                                         \
        ::check(actualValue == expectedValue,                                                      \
                (std::string("EQ ") + #actual + " == " + #expected + " [" +                        \
                 std::to_string(static_cast<long long>(actualValue)) + " vs " +                    \
                 std::to_string(static_cast<long long>(expectedValue)) + "]")                      \
                    .c_str(),                                                                      \
                __FILE__, __LINE__);                                                               \
    } while (false)

bool hasCode(const arinc653::ValidationReport& report, const std::string& code) {
    return report.hasCode(code);
}

arinc653::SystemConfig minimalValidConfig() {
    using namespace arinc653;
    SystemConfig config;
    config.platform.name = "test-platform";
    config.platform.alignment = 4096;
    config.platform.memory.push_back({"RAM", 0x0, 0x10000000ULL, "ram"});

    Partition up;
    up.id = "P_UP";
    up.name = "Up";
    up.criticality = Criticality::DalB;
    up.memory.push_back({"UP_MEM", 0x01000000ULL, 0x100000ULL, "ram"});

    Partition down;
    down.id = "P_DOWN";
    down.name = "Down";
    down.criticality = Criticality::DalC;
    down.memory.push_back({"DOWN_MEM", 0x02000000ULL, 0x100000ULL, "ram"});
    config.partitions = {up, down};

    config.schedule.majorFrameUs = 10000;
    config.schedule.windows = {
        {"W_UP", "P_UP", 0, 4000},
        {"W_DOWN", "P_DOWN", 4000, 4000},
    };

    Port port;
    port.id = "PORT_UD";
    port.kind = PortKind::Sampling;
    port.source = "P_UP";
    port.destinations = {"P_DOWN"};
    port.maxMessageSize = 128;
    port.validityTimeoutUs = 30000;
    config.ports.push_back(port);

    config.hm.module.rules = {
        {"MOD_MEM", HmEvent::MemoryViolation, "*", HmAction::RestartModule, ""},
        {"MOD_DEAD", HmEvent::DeadlineMiss, "*", HmAction::RestartModule, ""},
        {"MOD_PORT", HmEvent::PortTimeout, "*", HmAction::RestartPartition, ""},
    };
    config.hm.partitions["P_UP"].owner = "P_UP";
    config.hm.partitions["P_UP"].rules = {
        {"UP_MEM", HmEvent::MemoryViolation, "P_UP", HmAction::RestartPartition, ""},
        {"UP_DEAD", HmEvent::DeadlineMiss, "P_UP", HmAction::RestartPartition, ""},
    };
    config.hm.partitions["P_DOWN"].owner = "P_DOWN";
    config.hm.partitions["P_DOWN"].rules = {
        {"DOWN_MEM", HmEvent::MemoryViolation, "P_DOWN", HmAction::RestartPartition, ""},
        {"DOWN_DEAD", HmEvent::DeadlineMiss, "P_DOWN", HmAction::RestartPartition, ""},
    };
    return config;
}

void testJsonParser() {
    using namespace arinc653::json;
    Value value = parse(R"({"a": 1, "b": "x\u00e9", "c": [true, false, null, 3.5], "d": {"k": "v"}})");
    CHECK(value.isObject());
    CHECK_EQ(value.find("a")->asInt(), 1);
    CHECK(value.find("b")->asString() == "x\u00e9");
    CHECK(value.find("c")->asArray().size() == 4);
    CHECK(value.find("c")->asArray()[0].asBool());
    CHECK(value.find("c")->asArray()[1].asBool(true) == false);
    CHECK(value.find("c")->asArray()[2].isNull());
    CHECK(value.find("c")->asArray()[3].asNumber() == 3.5);
    CHECK(value.find("d")->find("k")->asString() == "v");

    bool threw = false;
    try {
        parse("{ bad }");
    } catch (const ParseError&) {
        threw = true;
    }
    CHECK(threw);

    CHECK(arinc653::parseSizeLiteral("0x1000") == 0x1000ULL);
    CHECK(arinc653::parseSizeLiteral("4M") == 4ULL * 1024 * 1024);
    CHECK(arinc653::parseSizeLiteral("2K") == 2048ULL);
}

void testValidSampleAccepts() {
    const std::string path = std::string(ARINC653_TEST_CONFIG_DIR) + "/valid_system.json";
    arinc653::ValidationReport report = arinc653::validateJsonFile(path);
    if (report.hasErrors()) {
        std::cerr << report.toText();
    }
    CHECK(!report.hasErrors());
    CHECK(report.count(arinc653::Severity::Error) == 0);
    CHECK(report.toJson().find("\"ok\" : true") != std::string::npos ||
          report.toJson().find("\"ok\": true") != std::string::npos);
}

void testMemoryOverlap() {
    arinc653::SystemConfig config = minimalValidConfig();
    config.partitions[1].memory[0].base = 0x01050000ULL; // inside P_UP [0x01000000,0x01100000)
    arinc653::ValidationReport report = arinc653::validate(config);
    CHECK(hasCode(report, "PARTITION_MEMORY_OVERLAP"));
    CHECK(!report.ok());
}

void testMemoryOutOfPlatformAndAlignment() {
    arinc653::SystemConfig config = minimalValidConfig();
    config.partitions[0].memory[0].base = 0x90000000ULL; // beyond 256 MiB platform
    arinc653::ValidationReport report = arinc653::validate(config);
    CHECK(hasCode(report, "PARTITION_MEMORY_OUT_OF_PLATFORM"));

    arinc653::SystemConfig aligned = minimalValidConfig();
    aligned.partitions[0].memory[0].base = 0x10001000ULL; // 4096-aligned? 0x10001000 % 4096 = 0 yes
    arinc653::SystemConfig misaligned = minimalValidConfig();
    misaligned.partitions[0].memory[0].base = 0x01000100ULL;
    arinc653::ValidationReport misReport = arinc653::validate(misaligned);
    CHECK(hasCode(misReport, "MEMORY_BASE_ALIGNMENT"));
    arinc653::ValidationReport okReport = arinc653::validate(aligned);
    CHECK(!hasCode(okReport, "MEMORY_BASE_ALIGNMENT"));
}

void testScheduleOverlapAndBounds() {
    arinc653::SystemConfig config = minimalValidConfig();
    config.schedule.windows[1].startUs = 3000; // overlaps W_UP [0,4000)
    arinc653::ValidationReport report = arinc653::validate(config);
    CHECK(hasCode(report, "WINDOW_OVERLAP"));

    arinc653::SystemConfig beyond = minimalValidConfig();
    beyond.schedule.windows[0].startUs = 9000;
    beyond.schedule.windows[0].durationUs = 2000; // ends 11000 > 10000
    arinc653::ValidationReport beyondReport = arinc653::validate(beyond);
    CHECK(hasCode(beyondReport, "WINDOW_OUTSIDE_FRAME"));

    arinc653::SystemConfig unscheduled = minimalValidConfig();
    unscheduled.partitions.push_back({"P_EXTRA", "Extra", arinc653::Criticality::NonSafety,
                                      {{"EX_MEM", 0x03000000ULL, 0x100000ULL, "ram"}}});
    arinc653::ValidationReport unschedReport = arinc653::validate(unscheduled);
    CHECK(hasCode(unschedReport, "PARTITION_UNSCHEDULED"));
}

void testPortValidation() {
    arinc653::SystemConfig config = minimalValidConfig();
    config.ports[0].destinations.push_back("P_GHOST");
    arinc653::ValidationReport report = arinc653::validate(config);
    CHECK(hasCode(report, "PORT_UNKNOWN_DESTINATION"));

    arinc653::SystemConfig selfLoop = minimalValidConfig();
    selfLoop.ports[0].destinations = {"P_UP"};
    arinc653::ValidationReport selfReport = arinc653::validate(selfLoop);
    CHECK(hasCode(selfReport, "PORT_SELF_LOOP"));

    arinc653::SystemConfig queue = minimalValidConfig();
    queue.ports[0].kind = arinc653::PortKind::Queuing;
    queue.ports[0].queueCapacity = 0;
    arinc653::ValidationReport queueReport = arinc653::validate(queue);
    CHECK(hasCode(queueReport, "QUEUE_INVALID_CAPACITY"));

    arinc653::ValidationOptions strict;
    strict.criticality_flow = arinc653::CriticalityFlowPolicy::EnforceHighToLow;
    arinc653::SystemConfig flow = minimalValidConfig();
    flow.ports[0].source = "P_DOWN"; // DAL_C -> P_UP DAL_B is low->high
    flow.ports[0].destinations = {"P_UP"};
    arinc653::ValidationReport flowReport = arinc653::validate(flow, strict);
    CHECK(hasCode(flowReport, "CRITICALITY_FLOW_VIOLATION"));
}

void testHmCoverageAndCycles() {
    arinc653::SystemConfig config = minimalValidConfig();
    config.hm.module.rules.clear(); // removes wildcard coverage; partition tables cover
                                    // memory/deadline for P_UP/P_DOWN but not PORT_UD timeout
    arinc653::ValidationReport report = arinc653::validate(config);
    CHECK(hasCode(report, "HM_COVERAGE_MISSING"));

    arinc653::SystemConfig ignored = minimalValidConfig();
    auto& upRules = ignored.hm.partitions["P_UP"].rules;
    for (auto& rule : upRules) {
        if (rule.event == arinc653::HmEvent::MemoryViolation) rule.action = arinc653::HmAction::Ignore;
    }
    arinc653::ValidationReport ignoredReport = arinc653::validate(ignored);
    CHECK(hasCode(ignoredReport, "HM_ACTION_IGNORES_FAULT"));

    arinc653::SystemConfig cycle = minimalValidConfig();
    cycle.hm.module.rules.push_back({"CYC_A", arinc653::HmEvent::ModuleFault, "*",
                                     arinc653::HmAction::Escalate, "CYC_B"});
    cycle.hm.module.rules.push_back({"CYC_B", arinc653::HmEvent::ModuleFault, "*",
                                     arinc653::HmAction::Escalate, "CYC_A"});
    arinc653::ValidationReport cycleReport = arinc653::validate(cycle);
    CHECK(hasCode(cycleReport, "HM_ESCALATION_CYCLE"));

    arinc653::SystemConfig dangling = minimalValidConfig();
    dangling.hm.module.rules[0].escalatesTo = "NO_SUCH_RULE";
    dangling.hm.module.rules[0].action = arinc653::HmAction::Escalate;
    arinc653::ValidationReport danglingReport = arinc653::validate(dangling);
    CHECK(hasCode(danglingReport, "HM_ESCALATION_UNKNOWN_TARGET"));
}

void testCascadeDetection() {
    const std::string path = std::string(ARINC653_TEST_CONFIG_DIR) + "/bad_cascade.json";
    arinc653::ValidationReport report = arinc653::validateJsonFile(path);
    CHECK(hasCode(report, "CASCADE_UNPROTECTED_FLOW"));
    CHECK(hasCode(report, "HM_COVERAGE_MISSING"));

    // Adding a deterministic port-timeout recovery contains the cascade.
    arinc653::SystemConfig config = minimalValidConfig();
    config.hm.partitions["P_UP"].rules[0].action = arinc653::HmAction::StopPartition;
    // Module wildcard port rule already exists in minimalValidConfig with restart_partition,
    // so the edge is protected: no cascade finding.
    arinc653::ValidationReport contained = arinc653::validate(config);
    CHECK(!hasCode(contained, "CASCADE_UNPROTECTED_FLOW"));

    // If the timeout recovery itself ignores the fault, cascade is not contained.
    arinc653::SystemConfig ignoredTimeout = minimalValidConfig();
    ignoredTimeout.hm.partitions["P_UP"].rules[0].action = arinc653::HmAction::StopPartition;
    for (auto& rule : ignoredTimeout.hm.module.rules) {
        if (rule.event == arinc653::HmEvent::PortTimeout) rule.action = arinc653::HmAction::Ignore;
    }
    arinc653::ValidationReport ignoredReport = arinc653::validate(ignoredTimeout);
    CHECK(hasCode(ignoredReport, "CASCADE_TIMEOUT_IGNORED"));
}

void testLoaderServiceGate() {
    using namespace arinc653;
    PartitionLoadingService service;

    SystemConfig valid = minimalValidConfig();
    LoadOutcome accepted = service.load(valid);
    CHECK(accepted.accepted);
    CHECK(accepted.partitions.size() == 2);
    CHECK(accepted.portBindings.size() == 1);
    CHECK(!accepted.trace.empty());

    SystemConfig bad = minimalValidConfig();
    bad.partitions[1].memory[0].base = 0x01050000ULL;
    LoadOutcome rejected = service.load(bad);
    CHECK(!rejected.accepted);
    CHECK(rejected.partitions.empty());
    CHECK(rejected.report.hasErrors());

    bool threw = false;
    try {
        service.loadOrThrow(bad);
    } catch (const DeploymentRejected& error) {
        threw = error.report().hasErrors();
    }
    CHECK(threw);

    LoadOutcome jsonOutcome = service.loadJsonText("{not json");
    CHECK(!jsonOutcome.accepted);
    CHECK(jsonOutcome.report.hasCode("CONFIG_PARSE_ERROR"));

    const std::string validPath = std::string(ARINC653_TEST_CONFIG_DIR) + "/valid_system.json";
    LoadOutcome fileOutcome = service.loadJsonFile(validPath);
    CHECK(fileOutcome.accepted);
    CHECK(fileOutcome.partitions.size() == 3);
}

void testSampleFilesProduceExpectedCodes() {
    const std::string dir = ARINC653_TEST_CONFIG_DIR;
    CHECK(arinc653::validateJsonFile(dir + "/bad_memory_overlap.json")
              .hasCode("PARTITION_MEMORY_OVERLAP"));
    const auto scheduleReport = arinc653::validateJsonFile(dir + "/bad_schedule.json");
    CHECK(scheduleReport.hasCode("WINDOW_OVERLAP"));
    CHECK(scheduleReport.hasCode("WINDOW_OUTSIDE_FRAME"));
    const auto portsReport = arinc653::validateJsonFile(dir + "/bad_ports.json");
    CHECK(portsReport.hasCode("PORT_UNKNOWN_DESTINATION"));
    CHECK(portsReport.hasCode("PORT_SELF_LOOP"));
    CHECK(portsReport.hasCode("QUEUE_INVALID_CAPACITY"));
    const auto hmReport = arinc653::validateJsonFile(dir + "/bad_hm.json");
    CHECK(hmReport.hasCode("HM_ESCALATION_CYCLE"));
    CHECK(hmReport.hasCode("HM_ESCALATION_UNKNOWN_TARGET"));
    CHECK(hmReport.hasCode("HM_ACTION_IGNORES_FAULT"));
    const auto syntaxReport = arinc653::validateJsonFile(dir + "/bad_syntax.json");
    CHECK(syntaxReport.hasCode("CONFIG_PARSE_ERROR"));
}

using TestFn = void (*)();
struct NamedTest {
    const char* name;
    TestFn fn;
};

} // namespace

int main() {
    const NamedTest tests[] = {
        {"json_parser", testJsonParser},
        {"valid_sample_accepts", testValidSampleAccepts},
        {"memory_overlap", testMemoryOverlap},
        {"memory_bounds_alignment", testMemoryOutOfPlatformAndAlignment},
        {"schedule_overlap_bounds", testScheduleOverlapAndBounds},
        {"port_validation", testPortValidation},
        {"hm_coverage_cycles", testHmCoverageAndCycles},
        {"cascade_detection", testCascadeDetection},
        {"loader_service_gate", testLoaderServiceGate},
        {"sample_files", testSampleFilesProduceExpectedCodes},
    };

    for (const NamedTest& test : tests) {
        const int before = g_failures;
        std::cout << "[ RUN      ] " << test.name << '\n';
        test.fn();
        if (g_failures == before) {
            std::cout << "[       OK ] " << test.name << '\n';
        } else {
            std::cout << "[  FAILED  ] " << test.name << '\n';
        }
    }

    std::cout << "\n" << g_checks << " checks, " << g_failures << " failure(s)\n";
    return g_failures == 0 ? 0 : 1;
}
