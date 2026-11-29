#include "capaudit/execve.hpp"

#include <algorithm>

namespace capaudit {

namespace {

constexpr std::uint32_t kRootUid = 0u;

ExecResult makeError(ExecStatus status, const ProcCreds& proc,
                     std::vector<InvariantViolation> violations = {}) {
    ExecResult result;
    result.status = status;
    result.next = proc;
    result.violations = std::move(violations);
    return result;
}

}  // namespace

ExecResult simulateExecve(const ProcCreds& procIn, const FileCreds& file,
                          const UserNamespace* ns) {
    ProcCreds proc = procIn;

    std::vector<InvariantViolation> preViolations = checkProcInvariants(proc);
    if (!preViolations.empty()) {
        return makeError(ExecStatus::InvariantViolation, proc, preViolations);
    }

    ExecResult result;

    // Resolve any on-disk file capabilities.
    CapXattr xattr;
    bool honoredFileCaps = false;
    if (file.capsMalformed ||
        (file.hasFileCaps && file.capParseError != ParseError::None)) {
        return makeError(ExecStatus::MalformedFileCaps, proc);
    }
    if (file.hasFileCaps) {
        if (file.capParseError != ParseError::None) {
            return makeError(ExecStatus::MalformedFileCaps, proc);
        }
        xattr = file.fileCaps;
        result.fileCapRevision = xattr.revision;
        honoredFileCaps = true;
    }

    // Resolve the v3 rootid through the caller's user namespace.
    std::uint32_t rootId = kRootUid;
    bool rootIdUnmapped = false;
    if (honoredFileCaps && xattr.revision == CapRevision::V3) {
        rootId = xattr.rootid;
        if (ns != nullptr) {
            std::uint32_t hostId = 0u;
            if (!ns->mapToHost(rootId, hostId)) {
                rootIdUnmapped = true;
            } else {
                rootId = hostId;
            }
        }
    }
    result.mappedRootId = rootId;
    result.rootIdUnmapped = rootIdUnmapped;

    const bool runningRoot = (proc.euid == kRootUid);
    const bool wantsLegacyRoot =
        file.setuid && file.ownerUid == kRootUid;

    // Unmapped v3 rootid means the kernel cannot establish a credential owner;
    // the file contributes no capabilities at all.
    if (rootIdUnmapped) {
        honoredFileCaps = false;
    }

    const bool fileIsRootOwned =
        !honoredFileCaps ? (file.ownerUid == kRootUid)
                         : (rootId == kRootUid);

    // SECBIT_NOROOT only affects non-root callers and suppresses capability
    // grants that depend on root (setuid-root and root-owned file caps).
    const bool noroot = !runningRoot &&
                        proc.secureBitSet(SECBIT_NOROOT);
    if (noroot) {
        // setuid-root is neutralized below via the wantsLegacyRoot && !noroot
        // gate; here only root-owned file capabilities need to be dropped.
        if (honoredFileCaps && fileIsRootOwned) {
            honoredFileCaps = false;
        }
    }

    bool privilegedImage = false;
    PrivilegeClass klass = PrivilegeClass::Unprivileged;

    if (runningRoot) {
        // A root process keeps the legacy full permitted/effective set across
        // execve, regardless of NOROOT or the image's own caps.
        privilegedImage = true;
        klass = PrivilegeClass::LegacyRoot;
    } else if (wantsLegacyRoot && !noroot) {
        privilegedImage = true;
        klass = PrivilegeClass::LegacyRoot;
    } else if (honoredFileCaps) {
        privilegedImage = true;
        klass = PrivilegeClass::FileCaps;
    }

    // fI/fP/fE inputs to the capabilities(7) formula.
    CapSet fI = NO_CAPS;
    CapSet fP = NO_CAPS;
    bool fE = false;
    if (klass == PrivilegeClass::FileCaps) {
        fI = xattr.fI;
        fP = xattr.fP;
        fE = xattr.fE;
    } else if (klass == PrivilegeClass::LegacyRoot) {
        // Legacy root programs act as if fP/fI cover the whole bounding set.
        fP = proc.pB;
        fI = proc.pB;
        fE = true;
    }
    result.fI = fI;
    result.fP = fP;
    result.fE = fE;
    result.privilegedImage = privilegedImage;
    result.privilegeClass = klass;

    const CapSet oldPP = proc.pP;

    // P'(ambient) = file_privileged ? 0 : P(ambient)
    const CapSet newPA = privilegedImage ? NO_CAPS : proc.pA;

    // P'(permitted) = (P(inheritable) & F(inheritable)) |
    //                 (F(permitted) & P(bounding))   | P'(ambient)
    CapSet newPP = (proc.pI & fI) | (fP & proc.pB) | newPA;

    // P'(effective) = F(effective) ? P'(permitted) : P'(ambient)
    CapSet newPE = fE ? newPP : newPA;

    // Inheritable and bounding sets are preserved across execve.
    const CapSet newPI = proc.pI;
    const CapSet newPB = proc.pB;

    const CapSet gained = newPP & ~oldPP;
    result.gainedCaps = gained;

    // NO_NEW_PRIVS: a privileged image must never widen the permitted set.
    if (proc.noNewPrivs && privilegedImage && !gained.empty()) {
        result.status = ExecStatus::NoNewPrivsBlocked;
        result.newPrivilegesBlocked = true;
        result.next = proc;
        result.violations.push_back(
            {InvariantCode::NoNewPrivsGainedCaps,
             "no_new_privs forbids new capabilities from setuid or file caps",
             gained});
        return result;
    }

    // A privileged image must always clear the ambient set.
    if (privilegedImage && !newPA.empty()) {
        result.status = ExecStatus::InvariantViolation;
        result.next = proc;
        result.violations.push_back(
            {InvariantCode::PrivilegedFileAmbientNotCleared,
             "ambient set survived execve of a privileged image", newPA});
        return result;
    }

    // Commit the new capability sets.
    proc.pI = newPI;
    proc.pP = newPP;
    proc.pE = newPE;
    proc.pA = newPA;
    proc.pB = newPB;

    // setuid/setgid identity changes (capability-neutral when not honored).
    if (file.setuid) {
        proc.euid = file.ownerUid;
        proc.suid = file.ownerUid;
    }
    if (file.setgid) {
        proc.egid = file.ownerGid;
        proc.sgid = file.ownerGid;
    }

    // The one-shot KEEP_CAPS flag is consumed across execve unless locked.
    if (proc.secureBitSet(SECBIT_KEEP_CAPS) &&
        !proc.secureBitSet(SECBIT_KEEP_CAPS_LOCKED)) {
        proc.secureBits &= ~SECBIT_KEEP_CAPS;
    }

    std::vector<InvariantViolation> postViolations = checkProcInvariants(proc);
    if (!postViolations.empty()) {
        result.status = ExecStatus::InvariantViolation;
        result.next = proc;
        result.violations = std::move(postViolations);
        return result;
    }

    result.status = ExecStatus::Ok;
    result.next = proc;
    return result;
}

RaiseResult simulateAmbientRaise(const ProcCreds& procIn, int cap) {
    RaiseResult result;
    ProcCreds proc = procIn;

    if (cap < 0 || cap > CAP_LAST_CAP) {
        result.status = RaiseStatus::InvalidCapability;
        result.next = proc;
        return result;
    }
    if (proc.secureBitSet(SECBIT_NO_CAP_AMBIENT) ||
        proc.secureBitSet(SECBIT_NO_CAP_AMBIENT_LOCKED)) {
        result.status = RaiseStatus::AmbientBlockedBySecurebit;
        result.next = proc;
        return result;
    }
    if (!proc.pB.contains(cap)) {
        result.status = RaiseStatus::NotInBounding;
        result.next = proc;
        return result;
    }
    if (!proc.pP.contains(cap)) {
        result.status = RaiseStatus::NotInPermitted;
        result.next = proc;
        return result;
    }
    if (!proc.pI.contains(cap)) {
        result.status = RaiseStatus::NotInInheritable;
        result.next = proc;
        return result;
    }

    proc.pA.add(cap);
    proc.pE.add(cap);  // ambient caps are always effective while raised

    result.status = RaiseStatus::Ok;
    result.next = proc;
    return result;
}

SetUidResult simulateSetUid(ProcCreds proc, std::uint32_t newEuid) {
    SetUidResult result;

    const bool wasRoot = (proc.euid == kRootUid);
    const bool becomesRoot = (newEuid == kRootUid);

    // Real uid is unaffected by setuid(2); only effective/saved ids change.
    proc.euid = newEuid;
    proc.suid = newEuid;

    if (wasRoot && !becomesRoot) {
        const bool keepCaps = proc.secureBitSet(SECBIT_KEEP_CAPS) ||
                              proc.secureBitSet(SECBIT_NO_SETUID_FIXUP);
        // Ambient caps can never survive a root -> non-root transition.
        proc.pA = NO_CAPS;
        if (!keepCaps) {
            proc.pP = NO_CAPS;
            proc.pE = NO_CAPS;
        }
        if (!proc.secureBitSet(SECBIT_KEEP_CAPS_LOCKED)) {
            proc.secureBits &= ~SECBIT_KEEP_CAPS;
        }
    }

    result.status = SetUidStatus::Ok;
    result.next = proc;
    return result;
}

const char* execStatusName(ExecStatus status) {
    switch (status) {
        case ExecStatus::Ok:
            return "ok";
        case ExecStatus::InvariantViolation:
            return "invariant_violation";
        case ExecStatus::MalformedFileCaps:
            return "malformed_file_caps";
        case ExecStatus::NoNewPrivsBlocked:
            return "no_new_privs_blocked";
    }
    return "unknown";
}

const char* raiseStatusName(RaiseStatus status) {
    switch (status) {
        case RaiseStatus::Ok:
            return "ok";
        case RaiseStatus::NotInPermitted:
            return "not_in_permitted";
        case RaiseStatus::NotInInheritable:
            return "not_in_inheritable";
        case RaiseStatus::NotInBounding:
            return "not_in_bounding";
        case RaiseStatus::AmbientBlockedBySecurebit:
            return "ambient_blocked_by_securebit";
        case RaiseStatus::InvalidCapability:
            return "invalid_capability";
    }
    return "unknown";
}

}  // namespace capaudit
