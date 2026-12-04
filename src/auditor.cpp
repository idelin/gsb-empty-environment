#include "gsb/java_serialization.hpp"

#include "detectors.hpp"
#include "stream_parser.hpp"

#include <algorithm>

namespace gsb::jser {

bool AuditReport::has_code(FindingCode code) const {
    return std::any_of(findings.begin(), findings.end(),
                       [code](const Finding& finding) { return finding.code == code; });
}

bool AuditReport::has_severity(FindingSeverity severity) const {
    return std::any_of(findings.begin(), findings.end(),
                       [severity](const Finding& finding) {
                           return finding.severity == severity;
                       });
}

bool AuditReport::blocked() const {
    return verdict == Verdict::Block;
}

std::string AuditReport::summary() const {
    std::size_t critical = 0;
    std::size_t warning = 0;
    std::size_t info = 0;
    for (const Finding& finding : findings) {
        if (finding.severity == FindingSeverity::Critical) ++critical;
        else if (finding.severity == FindingSeverity::Warning) ++warning;
        else ++info;
    }
    return std::string(verdict_name(verdict)) + ": " + std::to_string(critical) +
           " critical, " + std::to_string(warning) + " warning, " +
           std::to_string(info) + " info finding(s)";
}

const char* finding_code_name(FindingCode code) {
    switch (code) {
        case FindingCode::None: return "NONE";
        case FindingCode::InvalidMagic: return "INVALID_MAGIC";
        case FindingCode::InvalidVersion: return "INVALID_VERSION";
        case FindingCode::TruncatedStream: return "TRUNCATED_STREAM";
        case FindingCode::InvalidTypeCode: return "INVALID_TYPE_CODE";
        case FindingCode::InvalidFieldDescriptor: return "INVALID_FIELD_DESCRIPTOR";
        case FindingCode::UnclosedBlock: return "UNCLOSED_BLOCK";
        case FindingCode::UnexpectedEndBlock: return "UNEXPECTED_END_BLOCK";
        case FindingCode::TrailingBytes: return "TRAILING_BYTES";
        case FindingCode::GadgetClassName: return "GADGET_CLASS_NAME";
        case FindingCode::GadgetSerialUid: return "GADGET_SERIAL_UID";
        case FindingCode::GadgetProxyInterface: return "GADGET_PROXY_INTERFACE";
        case FindingCode::ClassNotWhitelisted: return "CLASS_NOT_WHITELISTED";
        case FindingCode::FlagsConflict: return "FLAGS_CONFLICT";
        case FindingCode::EnumFieldsPresent: return "ENUM_FIELDS_PRESENT";
        case FindingCode::DuplicateFieldName: return "DUPLICATE_FIELD_NAME";
        case FindingCode::UnknownClassFlags: return "UNKNOWN_CLASS_FLAGS";
        case FindingCode::ReferenceOutOfRange: return "REFERENCE_OUT_OF_RANGE";
        case FindingCode::ForwardReference: return "FORWARD_REFERENCE";
        case FindingCode::HandleTypeMismatch: return "HANDLE_TYPE_MISMATCH";
        case FindingCode::ClassCycle: return "CLASS_CYCLE";
        case FindingCode::ObjectCycle: return "OBJECT_CYCLE";
        case FindingCode::DagAmplification: return "DAG_AMPLIFICATION";
        case FindingCode::ArrayLengthRedline: return "ARRAY_LENGTH_REDLINE";
        case FindingCode::NodeBudgetExceeded: return "NODE_BUDGET_EXCEEDED";
        case FindingCode::DepthLimitExceeded: return "DEPTH_LIMIT_EXCEEDED";
        case FindingCode::ResetDetected: return "RESET_DETECTED";
        case FindingCode::ResetPolicyBlocked: return "RESET_POLICY_BLOCKED";
        case FindingCode::ResetHandleReuse: return "RESET_HANDLE_REUSE";
    }
    return "UNKNOWN";
}

const char* finding_severity_name(FindingSeverity severity) {
    switch (severity) {
        case FindingSeverity::Info: return "INFO";
        case FindingSeverity::Warning: return "WARNING";
        case FindingSeverity::Critical: return "CRITICAL";
    }
    return "UNKNOWN";
}

const char* verdict_name(Verdict verdict) {
    switch (verdict) {
        case Verdict::Allow: return "ALLOW";
        case Verdict::Review: return "REVIEW";
        case Verdict::Block: return "BLOCK";
    }
    return "UNKNOWN";
}

AuditReport audit_stream(const std::vector<std::uint8_t>& stream,
                         const AuditConfig& config) {
    return audit_stream(stream.empty() ? nullptr : stream.data(), stream.size(), config);
}

AuditReport audit_stream(const std::uint8_t* data, std::size_t size,
                         const AuditConfig& config) {
    AuditReport report;
    report.stats.input_bytes = size;

    detail::StreamParser parser(data, size, config);
    detail::StreamModel model = parser.parse();

    report.parsed = model.parse_completed;
    report.findings = std::move(model.issues);

    std::vector<Finding> detector_findings = detail::run_detectors_parallel(model, config);
    report.findings.insert(report.findings.end(), detector_findings.begin(),
                           detector_findings.end());

    std::sort(report.findings.begin(), report.findings.end(),
              [](const Finding& left, const Finding& right) {
                  if (left.offset != right.offset) return left.offset < right.offset;
                  return static_cast<int>(left.code) < static_cast<int>(right.code);
              });

    report.stats.handles_assigned = model.handles.size();
    report.stats.reset_count = model.resets.size();
    report.stats.graph_nodes = model.nodes.size();
    report.stats.graph_edges = model.edges.size();
    report.stats.max_parser_depth = model.max_depth;

    for (const detail::GraphNode& node : model.nodes) {
        switch (node.kind) {
            case detail::NodeKind::ClassDescriptor:
                ++report.stats.class_descriptors;
                break;
            case detail::NodeKind::ProxyDescriptor:
                ++report.stats.proxy_descriptors;
                break;
            case detail::NodeKind::Object:
                ++report.stats.objects;
                break;
            case detail::NodeKind::Array:
                ++report.stats.arrays;
                report.stats.max_array_length_seen =
                    std::max(report.stats.max_array_length_seen, node.array_length);
                break;
            case detail::NodeKind::String:
                ++report.stats.strings;
                break;
            case detail::NodeKind::ClassValue:
                ++report.stats.class_values;
                break;
            case detail::NodeKind::Enum:
                ++report.stats.enums;
                break;
        }
    }

    const detail::DagMetrics dag = detail::analyze_dag(model, config);
    report.stats.dag_distinct_nodes = dag.distinct_reachable_nodes;
    report.stats.dag_unfolded_occurrences = dag.unfolded_occurrences;
    report.stats.dag_amplification_ratio = dag.amplification_ratio;
    report.stats.max_dag_path_depth = dag.max_path_depth;

    bool has_critical = false;
    bool has_warning = false;
    for (const Finding& finding : report.findings) {
        if (finding.severity == FindingSeverity::Critical) has_critical = true;
        if (finding.severity == FindingSeverity::Warning) has_warning = true;
    }

    if (!report.parsed || has_critical) {
        report.verdict = Verdict::Block;
    } else if (has_warning) {
        report.verdict = Verdict::Review;
    } else {
        report.verdict = Verdict::Allow;
    }

    return report;
}

} // namespace gsb::jser
