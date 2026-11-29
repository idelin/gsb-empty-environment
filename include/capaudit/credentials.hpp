#ifndef CAPAUDIT_CREDENTIALS_HPP
#define CAPAUDIT_CREDENTIALS_HPP

#include <cstdint>
#include <string>
#include <vector>

#include "capaudit/capabilities.hpp"
#include "capaudit/vfs_caps.hpp"

namespace capaudit {

// Securebits (linux/securebits.h). The *_LOCKED bits make the corresponding
// flag immutable until execve of a non-privileged program clears them.
using SecureBits = std::uint32_t;

constexpr SecureBits SECBIT_NOROOT = 0x01u;
constexpr SecureBits SECBIT_NOROOT_LOCKED = 0x02u;
constexpr SecureBits SECBIT_NO_SETUID_FIXUP = 0x04u;
constexpr SecureBits SECBIT_NO_SETUID_FIXUP_LOCKED = 0x08u;
constexpr SecureBits SECBIT_KEEP_CAPS = 0x10u;
constexpr SecureBits SECBIT_KEEP_CAPS_LOCKED = 0x20u;
constexpr SecureBits SECBIT_NO_CAP_AMBIENT = 0x40u;
constexpr SecureBits SECBIT_NO_CAP_AMBIENT_LOCKED = 0x80u;

// Process credentials: the five capability sets plus the bookkeeping needed to
// model securebits, no_new_privs and uid transitions.
struct ProcCreds {
    CapSet pI;  // inheritable
    CapSet pP;  // permitted
    CapSet pE;  // effective
    CapSet pA;  // ambient
    CapSet pB;  // bounding

    std::uint32_t ruid = 0u;
    std::uint32_t euid = 0u;
    std::uint32_t suid = 0u;
    std::uint32_t rgid = 0u;
    std::uint32_t egid = 0u;
    std::uint32_t sgid = 0u;

    bool noNewPrivs = false;
    SecureBits secureBits = 0u;

    static ProcCreds unprivileged(std::uint32_t uid = 1000u,
                                  std::uint32_t gid = 1000u);
    static ProcCreds root();

    bool secureBitSet(SecureBits bit) const noexcept {
        return (secureBits & bit) != 0u;
    }
};

// A single id-map entry (see user_namespaces(7), /proc/self/uid_map).
struct IdMapEntry {
    std::uint32_t insideFirst = 0u;   // first id inside the namespace
    std::uint32_t outsideFirst = 0u;  // first id on the host
    std::uint32_t count = 0u;         // number of mapped ids
};

struct UserNamespace {
    std::vector<IdMapEntry> uidMap;

    // Translate an id as seen inside the namespace to the host (outside) id.
    // Returns false when the id is not mapped (kernel treats it as overflow).
    bool mapToHost(std::uint32_t inside, std::uint32_t& host) const;
};

// File-system credentials of an executable image.
struct FileCreds {
    std::string path;

    bool setuid = false;
    bool setgid = false;
    std::uint32_t ownerUid = 0u;
    std::uint32_t ownerGid = 0u;

    bool hasFileCaps = false;
    bool capsMalformed = false;  // a security.capability payload failed to parse
    CapXattr fileCaps;
    ParseError capParseError = ParseError::None;

    static FileCreds plain(const std::string& path, std::uint32_t owner = 0u);
    static FileCreds setUidRoot(const std::string& path);

    // Attach a raw security.capability payload (parsed immediately).
    void setFileCapsBytes(const std::vector<std::uint8_t>& bytes, bool strict = true);
    // Attach an already-decoded file capability set.
    void setFileCaps(const CapXattr& cap);
};

enum class InvariantCode {
    None = 0,
    EffectiveNotSubsetPermitted,
    AmbientNotSubsetPermitted,
    AmbientNotSubsetInheritable,
    PermittedNotSubsetBounding,
    AmbientRaiseBlocked,
    PrivilegedFileAmbientNotCleared,
    NoNewPrivsGainedCaps,
};

struct InvariantViolation {
    InvariantCode code = InvariantCode::None;
    std::string detail;
    CapSet offending;
};

const char* invariantName(InvariantCode code);

// Validate the standalone process-credential invariants:
//   pE <= pP, pA <= pP, pA <= pI (and, when checkBounding is true, pP <= pB).
std::vector<InvariantViolation> checkProcInvariants(const ProcCreds& proc,
                                                    bool checkBounding = true);

}  // namespace capaudit

#endif  // CAPAUDIT_CREDENTIALS_HPP
