#pragma once

#include "sepolicy_gate/analyzer.h"
#include "sepolicy_gate/parser.h"

#include <string>
#include <vector>

namespace sepgate {

// Top-level gate report. Owns the parsed policy; the resolved model and
// analysis are flattened into serializable fields.
struct GateReport {
    ParseResult parse;
    AnalysisResult analysis;
    std::vector<Finding> findings; // parse + resolution + analysis, in order

    std::size_t typeCount = 0;
    std::size_t attributeCount = 0;
    std::size_t roleCount = 0;
    std::size_t userCount = 0;
    std::size_t ruleCount = 0;
    std::size_t concreteRuleCount = 0;

    bool passed = false; // No Error-severity finding.
};

// Run the full gate on policy text.
GateReport runGateText(const std::string& text,
                       const std::string& sourceName = "<policy>",
                       const GateOptions& options = {});

// Run the full gate on one policy file.
GateReport runGateFile(const std::string& path, const GateOptions& options = {});

// Run the full gate on several policy files merged as one policy set.
GateReport runGateFiles(const std::vector<std::string>& paths,
                        const GateOptions& options = {});

// Stable machine-readable JSON report (no third-party dependency).
std::string renderJson(const GateReport& report);

// Graphviz DOT rendering of the primitive information-flow graph.
std::string renderDot(const GateReport& report);

// Human-readable text report used by the CLI.
std::string renderTextReport(const GateReport& report);

} // namespace sepgate
