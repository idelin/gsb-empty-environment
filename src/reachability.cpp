#include "capaudit/reachability.hpp"

#include <algorithm>
#include <sstream>
#include <unordered_set>

namespace capaudit {

namespace {

struct StateKey {
    CapSet::mask_t pI = 0u;
    CapSet::mask_t pP = 0u;
    CapSet::mask_t pE = 0u;
    CapSet::mask_t pA = 0u;
    CapSet::mask_t pB = 0u;
    std::uint32_t euid = 0u;
    std::uint32_t secureBits = 0u;
    std::uint8_t noNewPrivs = 0u;

    bool operator==(const StateKey& other) const {
        return pI == other.pI && pP == other.pP && pE == other.pE &&
               pA == other.pA && pB == other.pB && euid == other.euid &&
               secureBits == other.secureBits &&
               noNewPrivs == other.noNewPrivs;
    }
};

struct StateKeyHash {
    std::size_t operator()(const StateKey& k) const noexcept {
        std::size_t h = std::hash<CapSet::mask_t>{}(k.pI);
        auto mix = [&h](CapSet::mask_t v) {
            h ^= std::hash<CapSet::mask_t>{}(v) +
                 static_cast<std::size_t>(0x9e3779b97f4a7c15ULL) +
                 (h << 6u) + (h >> 2u);
        };
        mix(k.pP);
        mix(k.pE);
        mix(k.pA);
        mix(k.pB);
        h ^= std::hash<std::uint32_t>{}(k.euid) +
             static_cast<std::size_t>(0x9e3779b9u) + (h << 6u) + (h >> 2u);
        h ^= std::hash<std::uint32_t>{}(k.secureBits) +
             static_cast<std::size_t>(0x85ebca6bu) + (h << 6u) + (h >> 2u);
        h ^= std::hash<std::uint8_t>{}(k.noNewPrivs) +
             static_cast<std::size_t>(0xc2b2ae35u) + (h << 6u) + (h >> 2u);
        return h;
    }
};

StateKey makeKey(const ProcCreds& c) {
    StateKey k;
    k.pI = c.pI.mask();
    k.pP = c.pP.mask();
    k.pE = c.pE.mask();
    k.pA = c.pA.mask();
    k.pB = c.pB.mask();
    k.euid = c.euid;
    k.secureBits = c.secureBits;
    k.noNewPrivs = static_cast<std::uint8_t>(c.noNewPrivs ? 1u : 0u);
    return k;
}

struct Node {
    ProcCreds creds;
    std::size_t depth = 0u;
    std::vector<ChainStep> chain;
};

FindingPattern classifyExec(const ExecResult& exec, const FileCreds& file,
                            bool carriedAmbient, CapSet currentInheritable) {
    if (exec.rootIdUnmapped ||
        (exec.fileCapRevision == CapRevision::V3 && exec.mappedRootId == 0u)) {
        return FindingPattern::V3RootIdCrossNamespace;
    }
    if (carriedAmbient) {
        return FindingPattern::AmbientThroughBinary;
    }
    if (exec.privilegeClass == PrivilegeClass::LegacyRoot) {
        return FindingPattern::SetUidRootFullSet;
    }
    if (exec.privilegeClass == PrivilegeClass::FileCaps) {
        // fI intersecting the process inheritable set is the signature of an
        // unexpected inheritable grant; otherwise the fP term did the work.
        if (!(file.fileCaps.fI & currentInheritable).empty()) {
            return FindingPattern::InheritableMatch;
        }
        return FindingPattern::FilePermittedGrant;
    }
    return FindingPattern::None;
}

std::string capListText(CapSet set) {
    std::string out;
    for (int cap : set.list()) {
        if (!out.empty()) {
            out += ",";
        }
        out += capName(cap);
    }
    return out;
}

}  // namespace

const char* stepKindName(StepKind kind) {
    switch (kind) {
        case StepKind::Start:
            return "start";
        case StepKind::Execve:
            return "execve";
        case StepKind::AmbientRaise:
            return "prctl(PR_CAP_AMBIENT_RAISE)";
        case StepKind::InheritableRaise:
            return "capset(pI raise)";
    }
    return "unknown";
}

const char* patternName(FindingPattern pattern) {
    switch (pattern) {
        case FindingPattern::None:
            return "none";
        case FindingPattern::SetUidRootFullSet:
            return "setuid_root_full_set";
        case FindingPattern::FilePermittedGrant:
            return "file_permitted_grant";
        case FindingPattern::InheritableMatch:
            return "inheritable_fI_pI_grant";
        case FindingPattern::AmbientThroughBinary:
            return "ambient_through_unprivileged_binary";
        case FindingPattern::V3RootIdCrossNamespace:
            return "v3_rootid_cross_namespace";
        case FindingPattern::NoNewPrivsBypass:
            return "no_new_privs_bypass";
    }
    return "unknown";
}

SearchReport runReachability(const ProcCreds& start,
                             const std::vector<FileCreds>& files,
                             const SearchConfig& config,
                             const UserNamespace* ns) {
    SearchReport report;

    std::unordered_set<StateKey, StateKeyHash> visited;
    std::vector<Node> queue;

    Node startNode;
    startNode.creds = start;
    startNode.depth = 0u;
    startNode.chain.push_back(
        {StepKind::Start, "", start, "initial process credentials"});
    queue.push_back(std::move(startNode));
    visited.insert(makeKey(start));

    CapSet remainingTargets = config.targetCaps;

    auto recordFinding = [&](const Node& node, const ChainStep& step, int cap,
                             FindingPattern pattern,
                             const std::string& summary) {
        Finding finding;
        finding.cap = cap;
        finding.pattern = pattern;
        finding.chain = node.chain;
        finding.chain.push_back(step);
        finding.summary = summary;
        report.findings.push_back(std::move(finding));
        remainingTargets.remove(cap);
    };

    std::size_t head = 0u;
    while (head < queue.size()) {
        if (queue.size() >= config.maxStates) {
            report.reachedBudget = true;
            break;
        }
        if (config.stopAtFirstFinding && !report.findings.empty()) {
            break;
        }

        Node current = queue[head++];
        report.exploredStates++;

        if (current.depth >= config.maxDepth) {
            continue;
        }

        auto enqueue = [&](const ProcCreds& next, const ChainStep& step) {
            StateKey key = makeKey(next);
            if (visited.find(key) != visited.end()) {
                return;
            }
            visited.insert(key);
            Node child;
            child.creds = next;
            child.depth = current.depth + 1u;
            child.chain = current.chain;
            child.chain.push_back(step);

            // Findings are attributed at execve boundaries where a privilege
            // is actually acquired; ambient/inh transitions only expand state.
            if (!config.stopAtFirstFinding || report.findings.empty()) {
                queue.push_back(std::move(child));
            }
        };

        // Transition 1: execve every image in the file set.
        for (const FileCreds& file : files) {
            ExecResult exec = simulateExecve(current.creds, file, ns);
            if (!exec) {
                report.deniedTransitions++;
                if (exec.status == ExecStatus::NoNewPrivsBlocked) {
                    // A refused escalation is a control success, not a finding.
                    report.blockedAttempts++;
                }
                continue;
            }

            const bool carriedAmbient =
                !exec.privilegedImage && !current.creds.pA.empty();
            FindingPattern pattern =
                classifyExec(exec, file, carriedAmbient, current.creds.pI);

            std::ostringstream detail;
            detail << "execve " << file.path << " ["
                   << "priv=" << (exec.privilegedImage ? "yes" : "no")
                   << ", gained={" << capListText(exec.gainedCaps) << "}]";
            ChainStep step{StepKind::Execve, file.path, exec.next,
                           detail.str()};

            CapSet hit = exec.next.pE & remainingTargets;
            if (!hit.empty()) {
                for (int cap : hit.list()) {
                    std::string summary =
                        std::string(capName(cap)) + " acquired from " +
                        file.path + " (" + patternName(pattern) + ")";
                    recordFinding(current, step, cap, pattern, summary);
                    if (config.stopAtFirstFinding) {
                        break;
                    }
                }
            }
            enqueue(exec.next, step);
        }

        // Transition 2: raise ambient capabilities through prctl.
        for (int cap = 0; cap <= CAP_LAST_CAP; ++cap) {
            RaiseResult raised = simulateAmbientRaise(current.creds, cap);
            if (!raised) {
                continue;
            }
            ChainStep step{StepKind::AmbientRaise, capName(cap), raised.next,
                           "raise ambient " + std::string(capName(cap))};
            enqueue(raised.next, step);
        }

        // Transition 3: raise inheritable caps from the permitted set.
        if (config.allowInheritableRaise) {
            CapSet canRaise = current.creds.pP & ~current.creds.pI;
            for (int cap : canRaise.list()) {
                ProcCreds next = current.creds;
                next.pI.add(cap);
                ChainStep step{StepKind::InheritableRaise, capName(cap), next,
                               "add inheritable " + std::string(capName(cap))};
                enqueue(next, step);
            }
        }

        if (remainingTargets.empty()) {
            break;
        }
    }

    return report;
}

std::string renderReport(const SearchReport& report) {
    std::ostringstream out;
    out << "capability reachability report\n";
    out << "  explored_states=" << report.exploredStates
        << " denied_transitions=" << report.deniedTransitions
        << " blocked_attempts=" << report.blockedAttempts
        << " budget_exhausted=" << (report.reachedBudget ? "yes" : "no")
        << "\n";
    if (report.findings.empty()) {
        out << "  no high-risk capability reachable\n";
        return out.str();
    }
    for (std::size_t i = 0u; i < report.findings.size(); ++i) {
        const Finding& finding = report.findings[i];
        out << "  finding[" << i << "] cap=" << capName(finding.cap)
            << " pattern=" << patternName(finding.pattern) << "\n";
        for (const ChainStep& step : finding.chain) {
            out << "    - " << stepKindName(step.kind);
            if (!step.target.empty()) {
                out << " " << step.target;
            }
            if (!step.detail.empty()) {
                out << " :: " << step.detail;
            }
            out << "\n";
        }
    }
    return out.str();
}

}  // namespace capaudit
