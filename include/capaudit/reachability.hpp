#ifndef CAPAUDIT_REACHABILITY_HPP
#define CAPAUDIT_REACHABILITY_HPP

#include <cstdint>
#include <functional>
#include <string>
#include <vector>

#include "capaudit/capabilities.hpp"
#include "capaudit/credentials.hpp"
#include "capaudit/execve.hpp"

namespace capaudit {

enum class StepKind {
    Start = 0,
    Execve,
    AmbientRaise,
    InheritableRaise,
};

const char* stepKindName(StepKind kind);

struct ChainStep {
    StepKind kind = StepKind::Start;
    std::string target;  // file path or capability name
    ProcCreds state;
    std::string detail;
};

// Classification of the weakness that makes a chain possible.
enum class FindingPattern {
    None = 0,
    SetUidRootFullSet,
    FilePermittedGrant,
    InheritableMatch,       // fI + pI unexpected grant
    AmbientThroughBinary,   // pA carried by an unprivileged binary
    V3RootIdCrossNamespace, // v3 rootid mapped to host root / unmapped
    NoNewPrivsBypass,
};

const char* patternName(FindingPattern pattern);

struct Finding {
    int cap = -1;
    FindingPattern pattern = FindingPattern::None;
    std::vector<ChainStep> chain;  // first element is the starting state
    std::string summary;
};

struct SearchConfig {
    CapSet targetCaps = defaultHighRiskCaps();
    std::size_t maxDepth = 8u;
    std::size_t maxStates = 200000u;
    bool allowInheritableRaise = true;  // model capset pI raises from pP
    bool stopAtFirstFinding = false;
};

struct SearchReport {
    bool reachedBudget = false;
    std::size_t exploredStates = 0u;
    std::size_t deniedTransitions = 0u;
    std::size_t blockedAttempts = 0u;  // privilege gains refused (e.g. NNP)
    std::vector<Finding> findings;

    bool vulnerable() const noexcept { return !findings.empty(); }
};

// Bounded breadth-first reachability over execve and ambient/inheritable
// transitions. Each first reach of a high-risk effective capability is reported
// with the full ordered chain of triggering steps.
SearchReport runReachability(const ProcCreds& start,
                             const std::vector<FileCreds>& files,
                             const SearchConfig& config = {},
                             const UserNamespace* ns = nullptr);

// Render a report as deterministic, human-readable text for policy surfaces.
std::string renderReport(const SearchReport& report);

}  // namespace capaudit

#endif  // CAPAUDIT_REACHABILITY_HPP
