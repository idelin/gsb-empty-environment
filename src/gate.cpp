#include "sepolicy_gate/gate.h"

#include <algorithm>
#include <iomanip>
#include <sstream>

namespace sepgate {
namespace {

std::string jsonEscape(const std::string& value) {
    std::string out;
    out.reserve(value.size() + 8);
    for (char ch : value) {
        switch (ch) {
            case '"':  out += "\\\""; break;
            case '\\': out += "\\\\"; break;
            case '\b': out += "\\b"; break;
            case '\f': out += "\\f"; break;
            case '\n': out += "\\n"; break;
            case '\r': out += "\\r"; break;
            case '\t': out += "\\t"; break;
            default:
                if (static_cast<unsigned char>(ch) < 0x20) {
                    std::ostringstream hex;
                    hex << "\\u" << std::hex << std::setw(4) << std::setfill('0')
                        << static_cast<int>(static_cast<unsigned char>(ch));
                    out += hex.str();
                } else {
                    out.push_back(ch);
                }
                break;
        }
    }
    return out;
}

std::string jsonString(const std::string& value) {
    return "\"" + jsonEscape(value) + "\"";
}

std::string locationJson(const SourceLocation& loc) {
    std::ostringstream out;
    out << "{\"file\":" << jsonString(loc.file) << ",\"line\":" << loc.line
        << ",\"column\":" << loc.column << "}";
    return out.str();
}

GateReport buildReport(ParseResult parsed, const GateOptions& options) {
    GateReport report;
    report.parse = std::move(parsed);

    ResolvedPolicy resolved = resolvePolicy(report.parse.policy);
    report.analysis = analyzePolicy(resolved, options);

    report.findings.insert(report.findings.end(), report.parse.diagnostics.begin(),
                           report.parse.diagnostics.end());
    report.findings.insert(report.findings.end(), resolved.diagnostics.begin(),
                           resolved.diagnostics.end());
    report.findings.insert(report.findings.end(), report.analysis.findings.begin(),
                           report.analysis.findings.end());

    const Policy& policy = report.parse.policy;
    report.typeCount = resolved.allTypes.size();
    report.attributeCount = resolved.allAttributes.size();
    report.roleCount = [&] {
        std::set<std::string> names;
        for (const RoleDecl& role : policy.roles) {
            names.insert(role.name);
        }
        return names.size();
    }();
    report.userCount = [&] {
        std::set<std::string> names;
        for (const UserDecl& user : policy.users) {
            names.insert(user.name);
        }
        return names.size();
    }();
    report.ruleCount = policy.rules.size();
    report.concreteRuleCount = resolved.rules.size();

    report.passed = true;
    for (const Finding& finding : report.findings) {
        if (finding.severity == Severity::Error) {
            report.passed = false;
            break;
        }
    }
    return report;
}

int countSeverity(const std::vector<Finding>& findings, Severity severity) {
    int count = 0;
    for (const Finding& finding : findings) {
        if (finding.severity == severity) {
            ++count;
        }
    }
    return count;
}

} // namespace

GateReport runGateText(const std::string& text, const std::string& sourceName,
                       const GateOptions& options) {
    return buildReport(parsePolicyText(text, sourceName), options);
}

GateReport runGateFile(const std::string& path, const GateOptions& options) {
    return buildReport(parsePolicyFile(path), options);
}

GateReport runGateFiles(const std::vector<std::string>& paths,
                        const GateOptions& options) {
    return buildReport(parsePolicyFiles(paths), options);
}

std::string renderJson(const GateReport& report) {
    const AnalysisResult& analysis = report.analysis;
    std::ostringstream out;
    out << "{\n";
    out << "  \"passed\": " << (report.passed ? "true" : "false") << ",\n";

    out << "  \"summary\": {\n";
    out << "    \"types\": " << report.typeCount << ",\n";
    out << "    \"attributes\": " << report.attributeCount << ",\n";
    out << "    \"roles\": " << report.roleCount << ",\n";
    out << "    \"users\": " << report.userCount << ",\n";
    out << "    \"rules\": " << report.ruleCount << ",\n";
    out << "    \"concrete_rules\": " << report.concreteRuleCount << ",\n";
    out << "    \"findings\": " << report.findings.size() << ",\n";
    out << "    \"errors\": " << countSeverity(report.findings, Severity::Error) << ",\n";
    out << "    \"warnings\": " << countSeverity(report.findings, Severity::Warning)
        << ",\n";
    out << "    \"infos\": " << countSeverity(report.findings, Severity::Info) << ",\n";
    out << "    \"escape_paths\": " << analysis.escapePaths.size() << ",\n";
    out << "    \"escalation_steps\": " << analysis.escalationSteps.size() << ",\n";
    out << "    \"neverallow_rules\": " << analysis.neverallowRules << ",\n";
    out << "    \"neverallow_violations\": " << analysis.neverallowViolations << ",\n";
    out << "    \"permissive_domains\": " << analysis.permissiveCount << ",\n";
    out << "    \"mcs_labeled_types\": " << analysis.mcsLabeledTypes << ",\n";
    out << "    \"graph_edges\": " << analysis.graph.edges.size() << "\n";
    out << "  },\n";

    out << "  \"findings\": [";
    for (std::size_t i = 0; i < report.findings.size(); ++i) {
        const Finding& finding = report.findings[i];
        if (i != 0) {
            out << ",";
        }
        out << "\n    {\n";
        out << "      \"code\": " << jsonString(finding.code) << ",\n";
        out << "      \"severity\": " << jsonString(severityName(finding.severity))
            << ",\n";
        out << "      \"message\": " << jsonString(finding.message) << ",\n";
        out << "      \"location\": " << locationJson(finding.location) << ",\n";
        out << "      \"detail\": " << jsonString(finding.detail) << ",\n";
        out << "      \"evidence\": [";
        for (std::size_t e = 0; e < finding.evidence.size(); ++e) {
            if (e != 0) {
                out << ",";
            }
            out << "\n        " << locationJson(finding.evidence[e]);
        }
        if (!finding.evidence.empty()) {
            out << "\n      ";
        }
        out << "]\n    }";
    }
    if (!report.findings.empty()) {
        out << "\n  ";
    }
    out << "],\n";

    out << "  \"escape_paths\": [";
    for (std::size_t i = 0; i < analysis.escapePaths.size(); ++i) {
        const EscapePath& path = analysis.escapePaths[i];
        if (i != 0) {
            out << ",";
        }
        out << "\n    {\n";
        out << "      \"hops\": " << path.hops << ",\n";
        out << "      \"target\": " << jsonString(path.target) << ",\n";
        out << "      \"nodes\": [";
        for (std::size_t n = 0; n < path.nodes.size(); ++n) {
            if (n != 0) {
                out << ", ";
            }
            out << jsonString(path.nodes[n]);
        }
        out << "],\n      \"steps\": [";
        for (std::size_t s = 0; s < path.steps.size(); ++s) {
            const EscapeStep& step = path.steps[s];
            if (s != 0) {
                out << ",";
            }
            out << "\n        {\n";
            out << "          \"from\": " << jsonString(step.from) << ",\n";
            out << "          \"to\": " << jsonString(step.to) << ",\n";
            out << "          \"mechanism\": " << jsonString(step.mechanism) << ",\n";
            out << "          \"file_type\": " << jsonString(step.fileType) << ",\n";
            out << "          \"permissions\": [";
            for (std::size_t p = 0; p < step.permissions.size(); ++p) {
                if (p != 0) {
                    out << ", ";
                }
                out << jsonString(step.permissions[p]);
            }
            out << "],\n";
            out << "          \"evidence\": " << jsonString(step.evidence) << "\n";
            out << "        }";
        }
        if (!path.steps.empty()) {
            out << "\n      ";
        }
        out << "]\n    }";
    }
    if (!analysis.escapePaths.empty()) {
        out << "\n  ";
    }
    out << "],\n";

    out << "  \"graph\": {\n";
    out << "    \"nodes\": [";
    std::vector<std::string> nodes(analysis.graph.nodes.begin(),
                                   analysis.graph.nodes.end());
    for (std::size_t i = 0; i < nodes.size(); ++i) {
        if (i != 0) {
            out << ", ";
        }
        out << jsonString(nodes[i]);
    }
    out << "],\n    \"edges\": [";
    for (std::size_t i = 0; i < analysis.graph.edges.size(); ++i) {
        const GraphEdge& edge = analysis.graph.edges[i];
        if (i != 0) {
            out << ",";
        }
        out << "\n      {\"from\":" << jsonString(edge.from)
            << ",\"to\":" << jsonString(edge.to)
            << ",\"kind\":" << jsonString(edge.kind)
            << ",\"clazz\":" << jsonString(edge.clazz)
            << ",\"perms\":[";
        for (std::size_t p = 0; p < edge.perms.size(); ++p) {
            if (p != 0) {
                out << ",";
            }
            out << jsonString(edge.perms[p]);
        }
        out << "]}";
    }
    if (!analysis.graph.edges.empty()) {
        out << "\n    ";
    }
    out << "]\n  }\n";
    out << "}\n";
    return out.str();
}

std::string renderDot(const GateReport& report) {
    std::ostringstream out;
    out << "digraph sepolicy_gate {\n";
    out << "  rankdir=LR;\n";
    out << "  node [shape=box, fontname=\"Helvetica\"];\n";
    out << "  edge [fontname=\"Helvetica\", fontsize=9];\n";
    std::vector<std::string> nodes(report.analysis.graph.nodes.begin(),
                                   report.analysis.graph.nodes.end());
    std::sort(nodes.begin(), nodes.end());
    for (const std::string& node : nodes) {
        out << "  " << jsonString(node) << ";\n";
    }
    for (const GraphEdge& edge : report.analysis.graph.edges) {
        out << "  " << jsonString(edge.from) << " -> " << jsonString(edge.to)
            << " [label=" << jsonString(edge.kind + ":" +
                                          [&] {
                                              std::string joined;
                                              for (std::size_t i = 0;
                                                   i < edge.perms.size(); ++i) {
                                                  if (i != 0) joined += ",";
                                                  joined += edge.perms[i];
                                              }
                                              return joined;
                                          }())
            << "];\n";
    }
    out << "}\n";
    return out.str();
}

std::string renderTextReport(const GateReport& report) {
    std::ostringstream out;
    out << "=== SEPolicy Gate Report ===\n";
    out << "policy documents : " << report.parse.policy.sourceName << "\n";
    out << "types=" << report.typeCount << " attributes=" << report.attributeCount
        << " roles=" << report.roleCount << " users=" << report.userCount
        << " rules=" << report.ruleCount << " expanded_pairs="
        << report.concreteRuleCount << "\n";
    out << "neverallow rules=" << report.analysis.neverallowRules
        << " violations=" << report.analysis.neverallowViolations
        << " permissive domains=" << report.analysis.permissiveCount
        << " MCS labeled types=" << report.analysis.mcsLabeledTypes
        << " graph edges=" << report.analysis.graph.edges.size() << "\n\n";

    if (report.findings.empty()) {
        out << "[OK] No findings: TE matrix satisfies all gate baselines.\n";
    } else {
        for (const Finding& finding : report.findings) {
            out << "[" << severityName(finding.severity) << "] " << finding.code;
            if (finding.location.line > 0) {
                out << " @ " << finding.location.file << ":" << finding.location.line;
            }
            out << "\n    " << finding.message << "\n";
            if (!finding.detail.empty()) {
                out << "    detail: " << finding.detail << "\n";
            }
        }
    }

    if (!report.analysis.escapePaths.empty()) {
        out << "\n-- Escape paths --\n";
        for (const EscapePath& path : report.analysis.escapePaths) {
            out << "(" << path.hops << " hops) ";
            for (std::size_t i = 0; i < path.nodes.size(); ++i) {
                if (i != 0) {
                    out << " -> ";
                }
                out << path.nodes[i];
            }
            out << "\n";
            for (const EscapeStep& step : path.steps) {
                out << "    * [" << step.mechanism << "] " << step.from << " -> "
                    << step.to;
                if (!step.fileType.empty()) {
                    out << " via " << step.fileType;
                }
                out << " {" ;
                for (std::size_t i = 0; i < step.permissions.size(); ++i) {
                    if (i != 0) {
                        out << ",";
                    }
                    out << step.permissions[i];
                }
                out << "}\n";
            }
        }
    }

    out << "\n" << (report.passed ? "GATE PASSED" : "GATE FAILED") << " ("
        << countSeverity(report.findings, Severity::Error) << " error(s), "
        << countSeverity(report.findings, Severity::Warning) << " warning(s), "
        << countSeverity(report.findings, Severity::Info) << " info(s))\n";
    return out.str();
}

} // namespace sepgate
