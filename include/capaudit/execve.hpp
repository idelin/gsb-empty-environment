#ifndef CAPAUDIT_EXECVE_HPP
#define CAPAUDIT_EXECVE_HPP

#include <string>
#include <vector>

#include "capaudit/capabilities.hpp"
#include "capaudit/credentials.hpp"

namespace capaudit {

enum class ExecStatus {
    Ok = 0,
    InvariantViolation,
    MalformedFileCaps,
    NoNewPrivsBlocked,
};

enum class PrivilegeClass {
    // Image grants no privilege on its own.
    Unprivileged = 0,
    // set-user-ID-root / root-owned file with capabilities (legacy full set).
    LegacyRoot,
    // Non-root file capability set (v2, or v3 mapped to a non-root id).
    FileCaps,
};

struct ExecResult {
    ExecStatus status = ExecStatus::Ok;
    ProcCreds next;                 // resulting credentials (clamped when denied)
    bool privilegedImage = false;   // file_privileged in the man-page formula
    PrivilegeClass privilegeClass = PrivilegeClass::Unprivileged;
    bool newPrivilegesBlocked = false;
    CapSet gainedCaps;              // caps present in pP' that were not in old pP
    CapSet fI;
    CapSet fP;
    bool fE = false;
    std::uint32_t mappedRootId = 0u;
    bool rootIdUnmapped = false;    // v3 rootid has no mapping in the namespace
    CapRevision fileCapRevision = CapRevision::None;
    std::vector<InvariantViolation> violations;

    explicit operator bool() const noexcept { return status == ExecStatus::Ok; }
};

// Model one execve(2) of `file` by `proc`, applying the capabilities(7)
// transformation together with the securebit / no_new_privs / root branches.
// `ns` may be nullptr; then v3 rootids are interpreted in the initial namespace.
ExecResult simulateExecve(const ProcCreds& proc, const FileCreds& file,
                          const UserNamespace* ns = nullptr);

enum class RaiseStatus {
    Ok = 0,
    NotInPermitted,
    NotInInheritable,
    NotInBounding,
    AmbientBlockedBySecurebit,
    InvalidCapability,
};

struct RaiseResult {
    RaiseStatus status = RaiseStatus::Ok;
    ProcCreds next;

    explicit operator bool() const noexcept { return status == RaiseStatus::Ok; }
};

// Model prctl(PR_CAP_AMBIENT, PR_CAP_AMBIENT_RAISE, cap, 0, 0).
RaiseResult simulateAmbientRaise(const ProcCreds& proc, int cap);

enum class SetUidStatus {
    Ok = 0,
    InvalidCapability,
};

struct SetUidResult {
    SetUidStatus status = SetUidStatus::Ok;
    ProcCreds next;
    explicit operator bool() const noexcept { return status == SetUidStatus::Ok; }
};

// Model a setuid(2) transition to `newEuid`, exercising SECBIT_KEEP_CAPS and
// SECBIT_NO_SETUID_FIXUP for a root process dropping to an unprivileged uid.
SetUidResult simulateSetUid(ProcCreds proc, std::uint32_t newEuid);

const char* execStatusName(ExecStatus status);
const char* raiseStatusName(RaiseStatus status);

}  // namespace capaudit

#endif  // CAPAUDIT_EXECVE_HPP
