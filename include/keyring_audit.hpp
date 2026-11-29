#ifndef KEYRING_AUDIT_KEYRING_AUDIT_HPP
#define KEYRING_AUDIT_KEYRING_AUDIT_HPP

#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <vector>

namespace keyring_audit {

using key_serial_t = std::int32_t;
using key_perm_t = std::uint32_t;

// Linux uses this hard limit for keyring nesting during a search.
inline constexpr std::int32_t kKeyringSearchMaxDepth = 6;

enum class KeyType {
    Keyring,
    User,
    Logon,
    Asymmetric,
    Encrypted,
};

std::string to_string(KeyType type);

// Permission bits use the kernel key_perm_t layout. Each of POS, USR, GRP and
// OTH has six defined bits starting at bit zero within its byte.
namespace key_perm {

inline constexpr std::uint32_t kView = 0x01U;
inline constexpr std::uint32_t kRead = 0x02U;
inline constexpr std::uint32_t kWrite = 0x04U;
inline constexpr std::uint32_t kSearch = 0x08U;
inline constexpr std::uint32_t kLink = 0x10U;
inline constexpr std::uint32_t kSetattr = 0x20U;
inline constexpr std::uint32_t kAll = 0x3fU;

inline constexpr std::uint32_t kPossessorShift = 24U;
inline constexpr std::uint32_t kUserShift = 16U;
inline constexpr std::uint32_t kGroupShift = 8U;
inline constexpr std::uint32_t kOtherShift = 0U;

inline constexpr std::uint32_t kReservedMask = 0xc0c0c0c0U;

inline constexpr std::uint32_t kPossessorView = kView << kPossessorShift;
inline constexpr std::uint32_t kPossessorRead = kRead << kPossessorShift;
inline constexpr std::uint32_t kPossessorWrite = kWrite << kPossessorShift;
inline constexpr std::uint32_t kPossessorSearch = kSearch << kPossessorShift;
inline constexpr std::uint32_t kPossessorLink = kLink << kPossessorShift;
inline constexpr std::uint32_t kPossessorSetattr = kSetattr << kPossessorShift;

inline constexpr std::uint32_t kUserView = kView << kUserShift;
inline constexpr std::uint32_t kUserRead = kRead << kUserShift;
inline constexpr std::uint32_t kUserWrite = kWrite << kUserShift;
inline constexpr std::uint32_t kUserSearch = kSearch << kUserShift;
inline constexpr std::uint32_t kUserLink = kLink << kUserShift;
inline constexpr std::uint32_t kUserSetattr = kSetattr << kUserShift;

inline constexpr std::uint32_t kGroupView = kView << kGroupShift;
inline constexpr std::uint32_t kGroupRead = kRead << kGroupShift;
inline constexpr std::uint32_t kGroupWrite = kWrite << kGroupShift;
inline constexpr std::uint32_t kGroupSearch = kSearch << kGroupShift;
inline constexpr std::uint32_t kGroupLink = kLink << kGroupShift;
inline constexpr std::uint32_t kGroupSetattr = kSetattr << kGroupShift;

inline constexpr std::uint32_t kOtherView = kView << kOtherShift;
inline constexpr std::uint32_t kOtherRead = kRead << kOtherShift;
inline constexpr std::uint32_t kOtherWrite = kWrite << kOtherShift;
inline constexpr std::uint32_t kOtherSearch = kSearch << kOtherShift;
inline constexpr std::uint32_t kOtherLink = kLink << kOtherShift;
inline constexpr std::uint32_t kOtherSetattr = kSetattr << kOtherShift;

}  // namespace key_perm

enum class PermissionClass {
    Possessor,
    User,
    Group,
    Other,
};

std::uint32_t permission_segment(std::uint32_t perm, PermissionClass permission_class);

struct KeyObject {
    std::int32_t serial{};
    KeyType type{KeyType::User};
    std::uint32_t uid{};
    std::uint32_t gid{};
    std::uint32_t perm{};

    // Absolute Unix time in seconds. Unset means the snapshot has no expiry.
    std::optional<std::int64_t> expiry;
    std::vector<std::uint8_t> payload;
    std::uint32_t user_ns_id{};
    std::uint32_t session_id{};
    std::vector<std::int32_t> links;

    // A public key may intentionally expose VIEW/READ/LINK/SETATTR through
    // OTH. Private keys must not do so.
    bool publicly_accessible{false};

    // Policy marker for short-lived credentials. Such keys require a valid
    // expiry and must not remain active after it.
    bool high_risk_temporary{false};
    bool active{true};

    std::string name;
};

struct Credentials {
    std::uint32_t uid{};
    std::uint32_t gid{};
    std::vector<std::uint32_t> supplementary_gids;

    // A key is a possessor key when reachable through any listed keyring.
    std::vector<std::int32_t> possessor_keyring_serials;
};

enum class RootKind {
    Session,
    Process,
    Thread,
    User,
    BuiltinTrustedKeys,
    Platform,
};

std::string to_string(RootKind kind);

struct KeyringRoot {
    std::int32_t serial{};
    RootKind kind{RootKind::Session};
    std::uint32_t user_ns_id{};
    std::uint32_t session_id{};
    Credentials subject;
    std::string name;
};

struct Snapshot {
    std::vector<KeyObject> keys;
    std::vector<KeyringRoot> roots;
};

enum class ViolationCode {
    InvalidKeySerial,
    DuplicateKeySerial,
    InvalidKeyType,
    LinksOnNonKeyring,
    MissingLinkTarget,
    KeyringCycle,
    KeyringDepthExceeded,
    CrossNamespaceKeyLeak,
    ReservedPermissionBits,
    OtherReadPermission,
    OtherWritePermission,
    OtherLinkPermission,
    OtherSetattrPermission,
    LogonReadPermission,
    SensitiveGroupRead,
    SensitiveGroupSetattr,
    MissingExpiry,
    ExpiredKey,
    InvalidAuditRoot,
    RootNotKeyring,
    InvalidCertificateDer,
    UnsupportedCertificateVersion,
    InvalidCertificateSerial,
    WeakOrUnsupportedSignatureAlgorithm,
    SignatureAlgorithmMismatch,
    InvalidCertificateValidity,
    CertificateNotYetValid,
    CertificateExpired,
    InvalidSubjectPublicKey,
    RsaKeyTooSmall,
    UnsupportedEcParameters,
    MissingBasicConstraints,
    CertificateAuthorityRequired,
    MissingKeyUsage,
    KeyCertSignRequired,
    KeyCertSignWithoutCa,
    DuplicateCertificateExtension,
    UnknownCriticalExtension,
    InvalidCertificateExtension,
};

std::string to_string(ViolationCode code);

struct Violation {
    ViolationCode code{ViolationCode::InvalidKeySerial};
    std::int32_t key_serial{};
    std::int32_t root_serial{};
    std::string path;
    std::string message;
};

struct AuditOptions {
    // Zero means "use the current system time" when audit_snapshot is called.
    std::int64_t audit_time{};
    std::int32_t max_keyring_depth{kKeyringSearchMaxDepth};
    bool require_expiry_for_high_risk{true};
    bool reject_unknown_critical_extensions{true};
};

struct AuditResult {
    std::vector<Violation> violations;
    std::vector<std::int32_t> audited_roots;

    [[nodiscard]] bool ok() const noexcept { return violations.empty(); }
    [[nodiscard]] bool has(ViolationCode code) const;
};

// Computes the permission bits selected for a subject. The base identity class
// is selected in kernel order (UID, then primary/auxiliary GID, then OTH).
// Possessor bits are ORed into that result, matching key_task_permission().
// The result uses the low six key_perm bits (0x3f), not a packed byte segment.
std::uint32_t effective_permissions(const KeyObject& key,
                                    const Credentials& credentials,
                                    const std::vector<KeyObject>& graph);

// Performs all topology, permission, namespace-isolation and X.509 audits.
AuditResult audit_snapshot(const Snapshot& snapshot, const AuditOptions& options = {});

}  // namespace keyring_audit

#endif  // KEYRING_AUDIT_KEYRING_AUDIT_HPP
