#pragma once

#include "sepolicy_gate/diagnostic.h"
#include "sepolicy_gate/model.h"

#include <cstddef>
#include <string>
#include <vector>

namespace sepgate {

// Virtual sink representing a domain that can rewrite/disable the loaded
// policy via security:load_policy / security:setenforce.
inline constexpr const char* kPolicyControlNode = "__sepgate_policy_control__";

struct GateOptions {
    // Low-trust starting domains for escape search. Names absent from the
    // policy are ignored.
    std::vector<std::string> startDomains = {"httpd_t", "container_t"};

    // High-privilege sinks the search must not reach. The policy-control
    // virtual sink is always treated as a privileged target.
    std::vector<std::string> privilegedDomains = {"init_t", "kernel_t", "unconfined_t"};

    // Explicit restricted network-service domains (must never be permissive
    // in a production policy).
    std::vector<std::string> restrictedDomains = {
        "httpd_t", "container_t", "nginx_t", "apache_t",
        "mysqld_t", "named_t", "sshd_t"};

    // Name prefixes that classify a type as a restricted network service.
    std::vector<std::string> restrictedPrefixes = {
        "httpd_", "nginx_", "apache_", "container_",
        "mysqld_", "named_", "sshd_"};

    // Explicit allow-list of domains permitted to run permissive (e.g. a
    // migration whitelist). Empty disables whitelist-membership auditing.
    std::vector<std::string> permissiveWhitelist;

    int maxPathDepth = 8;
    std::size_t maxPathsPerStart = 64;

    bool checkNeverallow = true;
    bool checkEscapeGraph = true;
    bool checkPermissive = true;
    bool checkMcs = true;
};

// A single primitive directed edge in the typed information-flow graph.
struct GraphEdge {
    std::string from;
    std::string to;
    std::string kind;   // file-write|file-relabelto|file-execute|file-entrypoint|
                        // process-transition|process-inject|policy-modify
    std::string clazz;
    std::vector<std::string> perms;
    std::vector<SourceLocation> locations;
};

struct GraphModel {
    std::vector<GraphEdge> edges;
    std::set<std::string> nodes;
    // adjacency: node name -> indices into edges
    std::map<std::string, std::vector<std::size_t>> outgoing;
};

// One derived escalation primitive between two domains.
struct EscapeStep {
    std::string from;
    std::string to;
    std::string mechanism; // write-transition | process-injection | policy-control
    std::string fileType;  // write-transition only: entrypoint/executable type
    std::vector<std::string> permissions;
    std::vector<SourceLocation> locations;
    std::string evidence;
};

struct EscapePath {
    std::vector<std::string> nodes; // domain chain, including start and sink
    std::vector<EscapeStep> steps;
    std::string target;
    int hops = 0;
};

struct AnalysisResult {
    std::vector<Finding> findings;
    std::vector<EscapePath> escapePaths;
    std::vector<EscapeStep> escalationSteps;
    GraphModel graph;
    std::size_t neverallowRules = 0;
    std::size_t neverallowViolations = 0;
    std::size_t permissiveCount = 0;
    std::size_t mcsLabeledTypes = 0;
};

// Run every enabled audit over a resolved policy.
AnalysisResult analyzePolicy(const ResolvedPolicy& resolved, const GateOptions& options);

// Classify a concrete type as a restricted network-service domain.
bool isRestrictedNetworkDomain(const std::string& typeName,
                               const ResolvedPolicy& resolved,
                               const GateOptions& options);

// Build the primitive typed graph from expanded granting rules.
GraphModel buildGraph(const ResolvedPolicy& resolved);

// Derive domain escalation steps (write/relabel + transition + entrypoint,
// injection, policy self-modification).
std::vector<EscapeStep> deriveEscalationSteps(const ResolvedPolicy& resolved,
                                              const GraphModel& graph);

// Search multi-hop paths from configured starts to privileged sinks.
std::vector<EscapePath> findEscapePaths(const ResolvedPolicy& resolved,
                                        const std::vector<EscapeStep>& steps,
                                        const GateOptions& options);

} // namespace sepgate
