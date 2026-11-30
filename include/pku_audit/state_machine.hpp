#pragma once

#include "common.hpp"
#include "pkru.hpp"

#include <cstddef>
#include <vector>

namespace pku_audit {

enum class Domain {
    kTrusted,
    kUntrusted,
};

struct DomainTransition {
    std::size_t sequenceIndex = 0;
    Domain from = Domain::kTrusted;
    Domain to = Domain::kTrusted;
    PkruRegister pkruBefore;
    PkruRegister pkruAfter;
};

struct ThreadStartInfo {
    std::size_t threadIndex = 0;
    PkruRegister parentPkru;
    PkruRegister childInitialPkru;
};

struct SignalAltStackInfo {
    std::size_t handlerIndex = 0;
    PkruRegister signalPkru;
    std::uint64_t altStackStart = 0;
    std::uint64_t altStackEnd = 0;
};

struct StateMachinePolicy {
    const int* protectedPkeys = nullptr;
    std::size_t protectedPkeyCount = 0;
    bool enforceSignalStack = true;
    bool enforceThreadStart = true;
};

// Audits one PKRU transition. Entering the untrusted domain must set
// AD=1 and WD=1 on every protected key (no read and no write).
AuditReport auditTransition(const DomainTransition& transition,
                            const StateMachinePolicy& policy);

// Audits the initial PKRU of a freshly created thread. The child must not
// inherit write permission to any protected key from the parent domain.
AuditReport auditThreadStart(const ThreadStartInfo& info,
                             const StateMachinePolicy& policy);

// Audits the PKRU value installed while running on a sigaltstack.
AuditReport auditSignalAltStack(const SignalAltStackInfo& info,
                                const StateMachinePolicy& policy);

struct StateMachineInput {
    std::vector<DomainTransition> transitions;
    std::vector<ThreadStartInfo> threads;
    std::vector<SignalAltStackInfo> signalHandlers;
};

AuditReport auditStateMachine(const StateMachineInput& input,
                              const StateMachinePolicy& policy);

}  // namespace pku_audit
