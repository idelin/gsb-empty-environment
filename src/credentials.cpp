#include "capaudit/credentials.hpp"

namespace capaudit {

ProcCreds ProcCreds::unprivileged(std::uint32_t uid, std::uint32_t gid) {
    ProcCreds proc;
    proc.pI = NO_CAPS;
    proc.pP = NO_CAPS;
    proc.pE = NO_CAPS;
    proc.pA = NO_CAPS;
    proc.pB = ALL_CAPS;
    proc.ruid = proc.euid = proc.suid = uid;
    proc.rgid = proc.egid = proc.sgid = gid;
    proc.noNewPrivs = false;
    proc.secureBits = 0u;
    return proc;
}

ProcCreds ProcCreds::root() {
    ProcCreds proc;
    proc.pI = NO_CAPS;
    proc.pP = ALL_CAPS;
    proc.pE = ALL_CAPS;
    proc.pA = NO_CAPS;
    proc.pB = ALL_CAPS;
    proc.ruid = proc.euid = proc.suid = 0u;
    proc.rgid = proc.egid = proc.sgid = 0u;
    proc.noNewPrivs = false;
    proc.secureBits = 0u;
    return proc;
}

bool UserNamespace::mapToHost(std::uint32_t inside, std::uint32_t& host) const {
    for (const IdMapEntry& entry : uidMap) {
        if (entry.count != 0u && inside >= entry.insideFirst &&
            inside - entry.insideFirst < entry.count) {
            host = entry.outsideFirst + (inside - entry.insideFirst);
            return true;
        }
    }
    return false;
}

FileCreds FileCreds::plain(const std::string& path, std::uint32_t owner) {
    FileCreds file;
    file.path = path;
    file.ownerUid = owner;
    return file;
}

FileCreds FileCreds::setUidRoot(const std::string& path) {
    FileCreds file;
    file.path = path;
    file.setuid = true;
    file.ownerUid = 0u;
    return file;
}

void FileCreds::setFileCapsBytes(const std::vector<std::uint8_t>& bytes,
                                 bool strict) {
    ParseResult parsed = parseVfsCap(bytes, strict);
    hasFileCaps = parsed.ok;
    capsMalformed = !parsed.ok;
    capParseError = parsed.error;
    if (parsed.ok) {
        fileCaps = parsed.cap;
    }
}

void FileCreds::setFileCaps(const CapXattr& cap) {
    hasFileCaps = true;
    capsMalformed = false;
    capParseError = ParseError::None;
    fileCaps = cap;
}

const char* invariantName(InvariantCode code) {
    switch (code) {
        case InvariantCode::None:
            return "ok";
        case InvariantCode::EffectiveNotSubsetPermitted:
            return "pE_not_subset_pP";
        case InvariantCode::AmbientNotSubsetPermitted:
            return "pA_not_subset_pP";
        case InvariantCode::AmbientNotSubsetInheritable:
            return "pA_not_subset_pI";
        case InvariantCode::PermittedNotSubsetBounding:
            return "pP_not_subset_pB";
        case InvariantCode::AmbientRaiseBlocked:
            return "ambient_raise_blocked";
        case InvariantCode::PrivilegedFileAmbientNotCleared:
            return "privileged_file_pA_not_cleared";
        case InvariantCode::NoNewPrivsGainedCaps:
            return "no_new_privs_gained_caps";
    }
    return "unknown_invariant";
}

std::vector<InvariantViolation> checkProcInvariants(const ProcCreds& proc,
                                                    bool checkBounding) {
    std::vector<InvariantViolation> out;

    if (!proc.pE.isSubsetOf(proc.pP)) {
        out.push_back({InvariantCode::EffectiveNotSubsetPermitted,
                       "effective set contains capabilities absent from permitted",
                       proc.pE & ~proc.pP});
    }
    if (!proc.pA.isSubsetOf(proc.pP)) {
        out.push_back({InvariantCode::AmbientNotSubsetPermitted,
                       "ambient set contains capabilities absent from permitted",
                       proc.pA & ~proc.pP});
    }
    if (!proc.pA.isSubsetOf(proc.pI)) {
        out.push_back({InvariantCode::AmbientNotSubsetInheritable,
                       "ambient set contains capabilities absent from inheritable",
                       proc.pA & ~proc.pI});
    }
    if (checkBounding && !proc.pP.isSubsetOf(proc.pB)) {
        out.push_back({InvariantCode::PermittedNotSubsetBounding,
                       "permitted set contains capabilities absent from bounding",
                       proc.pP & ~proc.pB});
    }
    return out;
}

}  // namespace capaudit
