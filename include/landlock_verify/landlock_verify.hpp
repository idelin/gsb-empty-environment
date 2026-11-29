#ifndef LANDLOCK_VERIFY_LANDLOCK_VERIFY_HPP
#define LANDLOCK_VERIFY_LANDLOCK_VERIFY_HPP

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <deque>
#include <initializer_list>
#include <limits>
#include <map>
#include <optional>
#include <set>
#include <stdexcept>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace landlock_verify {

using NodeId = std::uint32_t;

inline constexpr NodeId kInvalidNode = std::numeric_limits<NodeId>::max();
inline constexpr std::size_t kNoIndex = std::numeric_limits<std::size_t>::max();

enum class FsAccess : std::uint16_t {
    Execute = static_cast<std::uint16_t>(1U << 0U),
    WriteFile = static_cast<std::uint16_t>(1U << 1U),
    ReadFile = static_cast<std::uint16_t>(1U << 2U),
    ReadDir = static_cast<std::uint16_t>(1U << 3U),
    RemoveDir = static_cast<std::uint16_t>(1U << 4U),
    RemoveFile = static_cast<std::uint16_t>(1U << 5U),
    MakeChar = static_cast<std::uint16_t>(1U << 6U),
    MakeDir = static_cast<std::uint16_t>(1U << 7U),
    MakeReg = static_cast<std::uint16_t>(1U << 8U),
    MakeSock = static_cast<std::uint16_t>(1U << 9U),
    MakeFifo = static_cast<std::uint16_t>(1U << 10U),
    MakeBlock = static_cast<std::uint16_t>(1U << 11U),
    MakeSym = static_cast<std::uint16_t>(1U << 12U),
    Refer = static_cast<std::uint16_t>(1U << 13U),
    Truncate = static_cast<std::uint16_t>(1U << 14U),
    IoctlDev = static_cast<std::uint16_t>(1U << 15U),
};

using FsMask = std::uint16_t;

inline constexpr FsMask kAllFsAccess = static_cast<FsMask>(0xFFFFU);

constexpr FsMask bit(FsAccess access) noexcept
{
    return static_cast<FsMask>(access);
}

constexpr FsMask operator|(FsAccess lhs, FsAccess rhs) noexcept
{
    return static_cast<FsMask>(bit(lhs) | bit(rhs));
}

constexpr FsMask operator|(FsMask lhs, FsAccess rhs) noexcept
{
    return static_cast<FsMask>(lhs | bit(rhs));
}

constexpr FsMask operator|(FsAccess lhs, FsMask rhs) noexcept
{
    return static_cast<FsMask>(bit(lhs) | rhs);
}

constexpr FsMask operator&(FsMask lhs, FsAccess rhs) noexcept
{
    return static_cast<FsMask>(lhs & bit(rhs));
}

constexpr FsMask operator&(FsAccess lhs, FsMask rhs) noexcept
{
    return static_cast<FsMask>(bit(lhs) & rhs);
}

constexpr bool has(FsMask mask, FsAccess access) noexcept
{
    return (mask & bit(access)) != 0U;
}

inline FsMask mask_of(std::initializer_list<FsAccess> accesses) noexcept
{
    FsMask result = 0U;
    for (const FsAccess access : accesses) {
        result = static_cast<FsMask>(result | bit(access));
    }
    return result;
}

enum class NetAccess : std::uint8_t {
    BindTcp = static_cast<std::uint8_t>(1U << 0U),
    ConnectTcp = static_cast<std::uint8_t>(1U << 1U),
};

using NetMask = std::uint8_t;

inline constexpr NetMask kAllNetAccess = static_cast<NetMask>(0x03U);

constexpr NetMask bit(NetAccess access) noexcept
{
    return static_cast<NetMask>(access);
}

constexpr NetMask operator|(NetAccess lhs, NetAccess rhs) noexcept
{
    return static_cast<NetMask>(bit(lhs) | bit(rhs));
}

constexpr NetMask operator|(NetMask lhs, NetAccess rhs) noexcept
{
    return static_cast<NetMask>(lhs | bit(rhs));
}

constexpr bool has(NetMask mask, NetAccess access) noexcept
{
    return (mask & bit(access)) != 0U;
}

namespace detail {

inline std::string hex16(std::uint16_t value)
{
    static constexpr char digits[] = "0123456789abcdef";
    std::string result("0x");
    for (int shift = 12; shift >= 0; shift -= 4) {
        const unsigned nibble = static_cast<unsigned>((value >> static_cast<unsigned>(shift)) & 0x0FU);
        result.push_back(digits[nibble]);
    }
    return result;
}

inline bool starts_with(std::string_view value, std::string_view prefix) noexcept
{
    return value.size() >= prefix.size() && value.substr(0U, prefix.size()) == prefix;
}

inline bool ends_with(std::string_view value, std::string_view suffix) noexcept
{
    return value.size() >= suffix.size()
        && value.substr(value.size() - suffix.size(), suffix.size()) == suffix;
}

inline std::vector<std::string> split_components(std::string_view path)
{
    std::vector<std::string> result;
    std::size_t index = 0U;
    while (index < path.size()) {
        while (index < path.size() && path[index] == '/') {
            ++index;
        }
        const std::size_t begin = index;
        while (index < path.size() && path[index] != '/') {
            ++index;
        }
        if (begin == index) {
            continue;
        }
        std::string component(path.substr(begin, index - begin));
        if (component != ".") {
            result.push_back(std::move(component));
        }
    }
    return result;
}

inline std::string join_path(const std::vector<std::string>& components)
{
    if (components.empty()) {
        return "/";
    }
    std::string result;
    for (const std::string& component : components) {
        result.push_back('/');
        result.append(component);
    }
    return result;
}

inline std::string parent_path(std::string_view path)
{
    while (path.size() > 1U && path.back() == '/') {
        path.remove_suffix(1U);
    }
    const std::size_t slash = path.find_last_of('/');
    if (slash == std::string_view::npos || slash == 0U) {
        return "/";
    }
    return std::string(path.substr(0U, slash));
}

inline std::string lexical_target_path(std::string_view link_path, std::string_view target)
{
    std::vector<std::string> components;
    if (target.empty() || target.front() != '/') {
        components = split_components(parent_path(link_path));
    }
    const std::vector<std::string> target_components = split_components(target);
    for (const std::string& component : target_components) {
        if (component == "..") {
            if (!components.empty()) {
                components.pop_back();
            }
        } else {
            components.push_back(component);
        }
    }
    return join_path(components);
}

inline bool is_sensitive_path(std::string_view path) noexcept
{
    if (path == "/etc/shadow" || path == "/etc/gshadow" || path == "/etc/sudoers"
        || path == "/etc/passwd" || path == "/proc/self/mem" || path == "/proc/self/environ"
        || path == "/proc/self/maps" || path == "/dev/mem" || path == "/dev/kmem"
        || path == "/dev/port") {
        return true;
    }
    if (starts_with(path, "/root/.ssh")) {
        return true;
    }
    if (starts_with(path, "/proc/sys/") || path == "/proc/sysrq-trigger") {
        return true;
    }
    if (starts_with(path, "/sys/kernel/") || starts_with(path, "/sys/firmware/")) {
        return true;
    }
    if (starts_with(path, "/proc/") && ends_with(path, "/mem")) {
        return true;
    }
    return false;
}

inline bool path_matches(std::string_view path, std::string_view pattern) noexcept
{
    if (path == pattern) {
        return true;
    }
    return path.size() > pattern.size() && starts_with(path, pattern)
        && path[pattern.size()] == '/';
}

inline bool any_sensitive_path(std::string_view path, const std::vector<std::string>& extra)
{
    if (is_sensitive_path(path)) {
        return true;
    }
    for (const std::string& pattern : extra) {
        if (path_matches(path, pattern)) {
            return true;
        }
    }
    return false;
}

inline bool contains_node(const std::vector<NodeId>& chain, NodeId node) noexcept
{
    return std::find(chain.begin(), chain.end(), node) != chain.end();
}

inline bool is_high_risk(FsAccess access) noexcept
{
    switch (access) {
    case FsAccess::WriteFile:
    case FsAccess::RemoveDir:
    case FsAccess::RemoveFile:
    case FsAccess::MakeChar:
    case FsAccess::MakeDir:
    case FsAccess::MakeReg:
    case FsAccess::MakeSock:
    case FsAccess::MakeFifo:
    case FsAccess::MakeBlock:
    case FsAccess::MakeSym:
    case FsAccess::Refer:
    case FsAccess::Truncate:
    case FsAccess::IoctlDev:
        return true;
    case FsAccess::Execute:
    case FsAccess::ReadFile:
    case FsAccess::ReadDir:
        return false;
    }
    return false;
}

}

inline const char* to_string(FsAccess access) noexcept
{
    switch (access) {
    case FsAccess::Execute:
        return "EXECUTE";
    case FsAccess::WriteFile:
        return "WRITE_FILE";
    case FsAccess::ReadFile:
        return "READ_FILE";
    case FsAccess::ReadDir:
        return "READ_DIR";
    case FsAccess::RemoveDir:
        return "REMOVE_DIR";
    case FsAccess::RemoveFile:
        return "REMOVE_FILE";
    case FsAccess::MakeChar:
        return "MAKE_CHAR";
    case FsAccess::MakeDir:
        return "MAKE_DIR";
    case FsAccess::MakeReg:
        return "MAKE_REG";
    case FsAccess::MakeSock:
        return "MAKE_SOCK";
    case FsAccess::MakeFifo:
        return "MAKE_FIFO";
    case FsAccess::MakeBlock:
        return "MAKE_BLOCK";
    case FsAccess::MakeSym:
        return "MAKE_SYM";
    case FsAccess::Refer:
        return "REFER";
    case FsAccess::Truncate:
        return "TRUNCATE";
    case FsAccess::IoctlDev:
        return "IOCTL_DEV";
    }
    return "UNKNOWN_FS_ACCESS";
}

inline const char* to_string(NetAccess access) noexcept
{
    switch (access) {
    case NetAccess::BindTcp:
        return "BIND_TCP";
    case NetAccess::ConnectTcp:
        return "CONNECT_TCP";
    }
    return "UNKNOWN_NET_ACCESS";
}

inline std::string format_fs_mask(FsMask mask)
{
    if (mask == 0U) {
        return "none";
    }
    std::string result;
    for (unsigned index = 0U; index < 16U; ++index) {
        const FsMask one = static_cast<FsMask>(1U << index);
        if ((mask & one) == 0U) {
            continue;
        }
        if (!result.empty()) {
            result.append("|");
        }
        result.append(to_string(static_cast<FsAccess>(one)));
    }
    return result;
}

inline std::string format_net_mask(NetMask mask)
{
    if (mask == 0U) {
        return "none";
    }
    std::string result;
    for (unsigned index = 0U; index < 2U; ++index) {
        const NetMask one = static_cast<NetMask>(1U << index);
        if ((mask & one) == 0U) {
            continue;
        }
        if (!result.empty()) {
            result.append("|");
        }
        result.append(to_string(static_cast<NetAccess>(one)));
    }
    return result;
}

struct AbiTraits {
    static constexpr std::uint32_t oldest = 1U;
    static constexpr std::uint32_t newest = 5U;

    static constexpr bool supported(std::uint32_t version) noexcept
    {
        return version >= oldest && version <= newest;
    }

    static constexpr FsMask fs_access_mask(std::uint32_t version) noexcept
    {
        if (version < 1U) {
            return 0U;
        }
        if (version == 1U) {
            return static_cast<FsMask>(0x1FFFU);
        }
        if (version == 2U) {
            return static_cast<FsMask>(0x3FFFU);
        }
        if (version == 3U) {
            return static_cast<FsMask>(0x7FFFU);
        }
        return static_cast<FsMask>(0xFFFFU);
    }

    static constexpr NetMask net_access_mask(std::uint32_t version) noexcept
    {
        return version >= 5U ? static_cast<NetMask>(0x03U) : static_cast<NetMask>(0U);
    }

    static constexpr bool supports(FsAccess access, std::uint32_t version) noexcept
    {
        return (fs_access_mask(version) & static_cast<FsMask>(access)) != 0U;
    }
};

enum class NodeType : std::uint8_t {
    Directory = 0U,
    File = 1U,
    Symlink = 2U,
};

struct VfsNode {
    NodeId id = kInvalidNode;
    NodeType type = NodeType::Directory;
    NodeId parent = kInvalidNode;
    std::string name;
    std::string symlink_target;
};

enum class MountKind : std::uint8_t {
    Bind = 0U,
    Overlay = 1U,
};

inline const char* to_string(MountKind kind) noexcept
{
    switch (kind) {
    case MountKind::Bind:
        return "bind";
    case MountKind::Overlay:
        return "overlay";
    }
    return "unknown";
}

struct Mount {
    NodeId mountpoint = kInvalidNode;
    MountKind kind = MountKind::Bind;
    NodeId source = kInvalidNode;
    NodeId lower = kInvalidNode;
};

struct MountCrossing {
    NodeId mountpoint = kInvalidNode;
    MountKind kind = MountKind::Bind;
    NodeId source = kInvalidNode;
    NodeId lower = kInvalidNode;
};

struct ResolvedPath {
    bool resolved = false;
    NodeId node = kInvalidNode;
    std::vector<NodeId> visible_chain;
    std::vector<std::vector<NodeId>> backing_chains;
    std::vector<MountCrossing> crossings;
    std::vector<std::string> logical_components;
    std::string error;

    bool ok() const noexcept
    {
        return resolved;
    }

    std::string logical_path() const
    {
        return detail::join_path(logical_components);
    }
};

class VirtualFileSystem {
public:
    VirtualFileSystem();

    NodeId root() const noexcept
    {
        return 0U;
    }

    NodeId add_directory(NodeId parent, std::string name);
    NodeId add_file(NodeId parent, std::string name);
    NodeId add_symlink(NodeId parent, std::string name, std::string target);

    NodeId add_directory_path(std::string_view path);
    NodeId add_file_path(std::string_view path);
    NodeId add_symlink_path(std::string_view path, std::string target);

    void add_bind_mount(NodeId mountpoint, NodeId source_root);
    void add_overlay_mount(NodeId mountpoint, NodeId upper_root, NodeId lower_root);
    void add_bind_mount_path(std::string_view mountpoint, std::string_view source_root);
    void add_overlay_mount_path(std::string_view mountpoint,
                                std::string_view upper_root,
                                std::string_view lower_root);

    const VfsNode& node(NodeId id) const;
    const std::vector<VfsNode>& nodes() const noexcept
    {
        return nodes_;
    }

    std::vector<NodeId> children(NodeId directory) const;
    std::optional<NodeId> base_child(NodeId directory, std::string_view name) const;
    std::string base_path(NodeId id) const;
    std::vector<NodeId> base_ancestors(NodeId id) const;

    const std::vector<Mount>& mounts() const noexcept
    {
        return mounts_;
    }

    const Mount* mount_at(NodeId node_id) const noexcept;

    ResolvedPath resolve(std::string_view absolute_path,
                         bool follow_final_symlink = true) const;

private:
    NodeId append_node(NodeType type,
                       NodeId parent,
                       std::string name,
                       std::string symlink_target);

    std::vector<VfsNode> nodes_;
    std::vector<std::map<std::string, NodeId>> child_maps_;
    std::vector<Mount> mounts_;
};

struct PathBeneathRule {
    NodeId anchor = kInvalidNode;
    FsMask allowed_access = 0U;
};

struct PolicyLayer {
    std::uint32_t abi_version = AbiTraits::newest;
    FsMask handled_access_fs = 0U;
    NetMask handled_access_net = 0U;
    std::vector<PathBeneathRule> rules;
};

struct Policy {
    std::vector<PolicyLayer> layers;
};

inline PathBeneathRule beneath(NodeId anchor, FsMask allowed_access)
{
    return PathBeneathRule{anchor, allowed_access};
}

inline PolicyLayer make_layer(std::uint32_t abi_version,
                              FsMask handled_access_fs,
                              std::vector<PathBeneathRule> rules = {},
                              NetMask handled_access_net = 0U)
{
    PolicyLayer layer;
    layer.abi_version = abi_version;
    layer.handled_access_fs = handled_access_fs;
    layer.handled_access_net = handled_access_net;
    layer.rules = std::move(rules);
    return layer;
}

enum class Severity : std::uint8_t {
    Info = 0U,
    Warning = 1U,
    Error = 2U,
    Critical = 3U,
};

inline const char* to_string(Severity severity) noexcept
{
    switch (severity) {
    case Severity::Info:
        return "info";
    case Severity::Warning:
        return "warning";
    case Severity::Error:
        return "error";
    case Severity::Critical:
        return "critical";
    }
    return "unknown";
}

enum class DiagnosticCode : std::uint8_t {
    EmptyPolicy,
    TooManyLayers,
    UnsupportedAbi,
    UnsupportedFsAccess,
    UnsupportedNetAccess,
    RuleOutsideHandledAccess,
    UnknownAnchor,
    AnchorNotDirectory,
};

inline const char* to_string(DiagnosticCode code) noexcept
{
    switch (code) {
    case DiagnosticCode::EmptyPolicy:
        return "EmptyPolicy";
    case DiagnosticCode::TooManyLayers:
        return "TooManyLayers";
    case DiagnosticCode::UnsupportedAbi:
        return "UnsupportedAbi";
    case DiagnosticCode::UnsupportedFsAccess:
        return "UnsupportedFsAccess";
    case DiagnosticCode::UnsupportedNetAccess:
        return "UnsupportedNetAccess";
    case DiagnosticCode::RuleOutsideHandledAccess:
        return "RuleOutsideHandledAccess";
    case DiagnosticCode::UnknownAnchor:
        return "UnknownAnchor";
    case DiagnosticCode::AnchorNotDirectory:
        return "AnchorNotDirectory";
    }
    return "UnknownDiagnostic";
}

struct Diagnostic {
    DiagnosticCode code = DiagnosticCode::EmptyPolicy;
    Severity severity = Severity::Error;
    std::size_t layer_index = kNoIndex;
    std::size_t rule_index = kNoIndex;
    std::string message;
};

struct ValidationReport {
    std::vector<Diagnostic> diagnostics;

    bool ok() const noexcept
    {
        for (const Diagnostic& diagnostic : diagnostics) {
            if (diagnostic.severity == Severity::Error
                || diagnostic.severity == Severity::Critical) {
                return false;
            }
        }
        return true;
    }

    bool has_code(DiagnosticCode code) const noexcept
    {
        for (const Diagnostic& diagnostic : diagnostics) {
            if (diagnostic.code == code) {
                return true;
            }
        }
        return false;
    }
};

inline ValidationReport validate_policy(const Policy& policy, const VirtualFileSystem& vfs);

enum class DenialReason : std::uint8_t {
    InvalidPolicy,
    PathResolution,
    InvalidRequest,
    LayerDenied,
    NetworkDenied,
    SourceReferDenied,
    DestinationReferDenied,
    SourceRemoveDenied,
    DestinationCreateDenied,
    PermissionEscalation,
};

inline const char* to_string(DenialReason reason) noexcept
{
    switch (reason) {
    case DenialReason::InvalidPolicy:
        return "InvalidPolicy";
    case DenialReason::PathResolution:
        return "PathResolution";
    case DenialReason::InvalidRequest:
        return "InvalidRequest";
    case DenialReason::LayerDenied:
        return "LayerDenied";
    case DenialReason::NetworkDenied:
        return "NetworkDenied";
    case DenialReason::SourceReferDenied:
        return "SourceReferDenied";
    case DenialReason::DestinationReferDenied:
        return "DestinationReferDenied";
    case DenialReason::SourceRemoveDenied:
        return "SourceRemoveDenied";
    case DenialReason::DestinationCreateDenied:
        return "DestinationCreateDenied";
    case DenialReason::PermissionEscalation:
        return "PermissionEscalation";
    }
    return "UnknownDenial";
}

struct Denial {
    DenialReason reason = DenialReason::InvalidPolicy;
    std::size_t layer_index = kNoIndex;
    FsMask rights = 0U;
    std::string message;
};

struct AccessDecision {
    bool allowed = false;
    FsMask requested_access = 0U;
    FsMask allowed_access = 0U;
    std::vector<Denial> denials;
};

struct ConvergenceStep {
    std::size_t layer_index = kNoIndex;
    FsMask allowed_access = 0U;
};

enum class FindingCode : std::uint8_t {
    InvalidPolicy,
    RenameEscalation,
    SymlinkEscape,
    BindMountEscape,
    OverlayEscape,
    SensitivePathReachable,
    AbiMissingRefer,
    AbiMissingTruncate,
    AbiMissingIoctlDev,
    HandledBitOmission,
};

inline const char* to_string(FindingCode code) noexcept
{
    switch (code) {
    case FindingCode::InvalidPolicy:
        return "InvalidPolicy";
    case FindingCode::RenameEscalation:
        return "RenameEscalation";
    case FindingCode::SymlinkEscape:
        return "SymlinkEscape";
    case FindingCode::BindMountEscape:
        return "BindMountEscape";
    case FindingCode::OverlayEscape:
        return "OverlayEscape";
    case FindingCode::SensitivePathReachable:
        return "SensitivePathReachable";
    case FindingCode::AbiMissingRefer:
        return "AbiMissingRefer";
    case FindingCode::AbiMissingTruncate:
        return "AbiMissingTruncate";
    case FindingCode::AbiMissingIoctlDev:
        return "AbiMissingIoctlDev";
    case FindingCode::HandledBitOmission:
        return "HandledBitOmission";
    }
    return "UnknownFinding";
}

struct Finding {
    FindingCode code = FindingCode::InvalidPolicy;
    Severity severity = Severity::Warning;
    std::size_t layer_index = kNoIndex;
    std::string path;
    std::string message;
};

struct AuditOptions {
    bool check_rename_escalation = true;
    bool check_mount_escapes = true;
    bool check_symlink_escapes = true;
    bool check_sensitive_reachability = true;
    bool check_abi_downgrade = true;
    bool check_handled_omissions = true;
    std::size_t max_rename_checks = 65536U;
    std::vector<std::string> extra_sensitive_paths;
};

struct AuditReport {
    std::vector<Finding> findings;

    bool safe() const noexcept
    {
        for (const Finding& finding : findings) {
            if (finding.severity == Severity::Error || finding.severity == Severity::Critical) {
                return false;
            }
        }
        return true;
    }

    bool has_code(FindingCode code) const noexcept
    {
        for (const Finding& finding : findings) {
            if (finding.code == code) {
                return true;
            }
        }
        return false;
    }
};

class PolicyVerifier {
public:
    PolicyVerifier(Policy policy, VirtualFileSystem vfs);

    const Policy& policy() const noexcept
    {
        return policy_;
    }

    const VirtualFileSystem& vfs() const noexcept
    {
        return vfs_;
    }

    const ValidationReport& validation() const noexcept
    {
        return validation_;
    }

    AccessDecision check_path(std::string_view path,
                              FsMask requested,
                              bool follow_final_symlink = true) const;
    AccessDecision check_resolved(const ResolvedPath& path, FsMask requested) const;

    AccessDecision check_rename(std::string_view source_path,
                                std::string_view destination_directory,
                                bool source_is_directory) const;
    AccessDecision check_link(std::string_view source_path,
                              std::string_view destination_directory) const;
    AccessDecision check_network(NetMask requested) const;

    FsMask effective_access(const ResolvedPath& path,
                            FsMask candidates = kAllFsAccess) const;

    std::vector<ConvergenceStep> convergence_trace(
        const ResolvedPath& path,
        FsMask candidates = kAllFsAccess) const;

    AuditReport audit(const AuditOptions& options = AuditOptions{}) const;

private:
    FsMask layer_allowed_mask(std::size_t layer_index,
                              const ResolvedPath& path,
                              FsMask candidates) const;
    bool rule_matches(const ResolvedPath& path, NodeId anchor) const;
    std::set<NodeId> matching_anchors(const ResolvedPath& path) const;

    AccessDecision check_reparent(std::string_view source_path,
                                  std::string_view destination_directory,
                                  bool source_is_directory,
                                  bool hard_link) const;

    Policy policy_;
    VirtualFileSystem vfs_;
    ValidationReport validation_;
};

inline bool valid_name(std::string_view name)
{
    return !name.empty() && name != "." && name != ".."
        && name.find('/') == std::string_view::npos;
}

inline VirtualFileSystem::VirtualFileSystem()
{
    VfsNode root_node;
    root_node.id = 0U;
    root_node.type = NodeType::Directory;
    root_node.parent = 0U;
    root_node.name = "/";
    nodes_.push_back(std::move(root_node));
    child_maps_.emplace_back();
}

inline const VfsNode& VirtualFileSystem::node(NodeId id) const
{
    if (id >= nodes_.size()) {
        throw std::out_of_range("landlock_verify: invalid node id");
    }
    return nodes_[id];
}

inline NodeId VirtualFileSystem::append_node(NodeType type,
                                             NodeId parent,
                                             std::string name,
                                             std::string symlink_target)
{
    const VfsNode& parent_node = node(parent);
    if (parent_node.type != NodeType::Directory) {
        throw std::invalid_argument("landlock_verify: parent is not a directory");
    }
    if (!valid_name(name)) {
        throw std::invalid_argument("landlock_verify: invalid node name");
    }
    if (child_maps_[parent].find(name) != child_maps_[parent].end()) {
        throw std::invalid_argument("landlock_verify: duplicate child name");
    }

    VfsNode created;
    created.id = static_cast<NodeId>(nodes_.size());
    created.type = type;
    created.parent = parent;
    created.name = std::move(name);
    created.symlink_target = std::move(symlink_target);
    const NodeId id = created.id;
    child_maps_[parent].emplace(created.name, id);
    nodes_.push_back(std::move(created));
    child_maps_.emplace_back();
    return id;
}

inline NodeId VirtualFileSystem::add_directory(NodeId parent, std::string name)
{
    return append_node(NodeType::Directory, parent, std::move(name), {});
}

inline NodeId VirtualFileSystem::add_file(NodeId parent, std::string name)
{
    return append_node(NodeType::File, parent, std::move(name), {});
}

inline NodeId VirtualFileSystem::add_symlink(NodeId parent,
                                             std::string name,
                                             std::string target)
{
    if (target.empty()) {
        throw std::invalid_argument("landlock_verify: empty symlink target");
    }
    return append_node(NodeType::Symlink, parent, std::move(name), std::move(target));
}

inline NodeId VirtualFileSystem::add_directory_path(std::string_view path)
{
    if (path.empty() || path.front() != '/') {
        throw std::invalid_argument("landlock_verify: path must be absolute");
    }
    const std::vector<std::string> components = detail::split_components(path);
    NodeId current = root();
    for (const std::string& component : components) {
        if (component == "..") {
            throw std::invalid_argument("landlock_verify: '..' is not allowed in modeled paths");
        }
        const std::optional<NodeId> existing = base_child(current, component);
        if (existing.has_value()) {
            if (node(*existing).type != NodeType::Directory) {
                throw std::invalid_argument("landlock_verify: path component is not a directory");
            }
            current = *existing;
        } else {
            current = add_directory(current, component);
        }
    }
    return current;
}

inline NodeId VirtualFileSystem::add_file_path(std::string_view path)
{
    if (path.empty() || path.front() != '/') {
        throw std::invalid_argument("landlock_verify: path must be absolute");
    }
    const std::vector<std::string> components = detail::split_components(path);
    if (components.empty()) {
        throw std::invalid_argument("landlock_verify: root is already a directory");
    }
    NodeId parent = root();
    for (std::size_t index = 0U; index + 1U < components.size(); ++index) {
        const std::string& component = components[index];
        if (component == "..") {
            throw std::invalid_argument("landlock_verify: '..' is not allowed in modeled paths");
        }
        const std::optional<NodeId> existing = base_child(parent, component);
        if (existing.has_value()) {
            if (node(*existing).type != NodeType::Directory) {
                throw std::invalid_argument("landlock_verify: path component is not a directory");
            }
            parent = *existing;
        } else {
            parent = add_directory(parent, component);
        }
    }
    if (components.back() == "..") {
        throw std::invalid_argument("landlock_verify: '..' is not allowed in modeled paths");
    }
    return add_file(parent, components.back());
}

inline NodeId VirtualFileSystem::add_symlink_path(std::string_view path, std::string target)
{
    if (path.empty() || path.front() != '/') {
        throw std::invalid_argument("landlock_verify: path must be absolute");
    }
    const std::vector<std::string> components = detail::split_components(path);
    if (components.empty() || components.back() == "..") {
        throw std::invalid_argument("landlock_verify: invalid symlink path");
    }
    NodeId parent = root();
    for (std::size_t index = 0U; index + 1U < components.size(); ++index) {
        const std::string& component = components[index];
        if (component == "..") {
            throw std::invalid_argument("landlock_verify: '..' is not allowed in modeled paths");
        }
        const std::optional<NodeId> existing = base_child(parent, component);
        if (existing.has_value()) {
            if (node(*existing).type != NodeType::Directory) {
                throw std::invalid_argument("landlock_verify: path component is not a directory");
            }
            parent = *existing;
        } else {
            parent = add_directory(parent, component);
        }
    }
    return add_symlink(parent, components.back(), std::move(target));
}

inline void VirtualFileSystem::add_bind_mount(NodeId mountpoint, NodeId source_root)
{
    if (node(mountpoint).type != NodeType::Directory) {
        throw std::invalid_argument("landlock_verify: bind mountpoint must be a directory");
    }
    if (node(source_root).type != NodeType::Directory) {
        throw std::invalid_argument("landlock_verify: bind source must be a directory");
    }
    if (mount_at(mountpoint) != nullptr) {
        throw std::invalid_argument("landlock_verify: mountpoint already has a mount");
    }
    Mount mount;
    mount.mountpoint = mountpoint;
    mount.kind = MountKind::Bind;
    mount.source = source_root;
    mount.lower = kInvalidNode;
    mounts_.push_back(mount);
}

inline void VirtualFileSystem::add_overlay_mount(NodeId mountpoint,
                                                 NodeId upper_root,
                                                 NodeId lower_root)
{
    if (node(mountpoint).type != NodeType::Directory) {
        throw std::invalid_argument("landlock_verify: overlay mountpoint must be a directory");
    }
    if (node(upper_root).type != NodeType::Directory
        || node(lower_root).type != NodeType::Directory) {
        throw std::invalid_argument("landlock_verify: overlay roots must be directories");
    }
    if (upper_root == lower_root) {
        throw std::invalid_argument("landlock_verify: overlay roots must differ");
    }
    if (mount_at(mountpoint) != nullptr) {
        throw std::invalid_argument("landlock_verify: mountpoint already has a mount");
    }
    Mount mount;
    mount.mountpoint = mountpoint;
    mount.kind = MountKind::Overlay;
    mount.source = upper_root;
    mount.lower = lower_root;
    mounts_.push_back(mount);
}

inline void VirtualFileSystem::add_bind_mount_path(std::string_view mountpoint,
                                                   std::string_view source_root)
{
    const NodeId mount_node = add_directory_path(mountpoint);
    const ResolvedPath source = resolve(source_root);
    if (!source.ok() || node(source.node).type != NodeType::Directory) {
        throw std::invalid_argument("landlock_verify: bind source path is not a directory");
    }
    add_bind_mount(mount_node, source.node);
}

inline void VirtualFileSystem::add_overlay_mount_path(std::string_view mountpoint,
                                                      std::string_view upper_root,
                                                      std::string_view lower_root)
{
    const NodeId mount_node = add_directory_path(mountpoint);
    const ResolvedPath upper = resolve(upper_root);
    const ResolvedPath lower = resolve(lower_root);
    if (!upper.ok() || !lower.ok()
        || node(upper.node).type != NodeType::Directory
        || node(lower.node).type != NodeType::Directory) {
        throw std::invalid_argument("landlock_verify: overlay roots must be directories");
    }
    add_overlay_mount(mount_node, upper.node, lower.node);
}

inline std::vector<NodeId> VirtualFileSystem::children(NodeId directory) const
{
    if (node(directory).type != NodeType::Directory) {
        throw std::invalid_argument("landlock_verify: node is not a directory");
    }
    std::vector<NodeId> result;
    result.reserve(child_maps_[directory].size());
    for (const auto& entry : child_maps_[directory]) {
        result.push_back(entry.second);
    }
    return result;
}

inline std::optional<NodeId> VirtualFileSystem::base_child(NodeId directory,
                                                           std::string_view name) const
{
    if (directory >= nodes_.size() || nodes_[directory].type != NodeType::Directory) {
        return std::nullopt;
    }
    const auto found = child_maps_[directory].find(std::string(name));
    if (found == child_maps_[directory].end()) {
        return std::nullopt;
    }
    return found->second;
}

inline std::string VirtualFileSystem::base_path(NodeId id) const
{
    std::vector<std::string> components;
    NodeId current = id;
    while (current != root()) {
        const VfsNode& current_node = node(current);
        components.push_back(current_node.name);
        if (current_node.parent == current) {
            throw std::runtime_error("landlock_verify: corrupt node parent chain");
        }
        current = current_node.parent;
    }
    std::reverse(components.begin(), components.end());
    return detail::join_path(components);
}

inline std::vector<NodeId> VirtualFileSystem::base_ancestors(NodeId id) const
{
    std::vector<NodeId> result;
    NodeId current = id;
    while (true) {
        result.push_back(current);
        if (current == root()) {
            break;
        }
        const VfsNode& current_node = node(current);
        if (current_node.parent == current) {
            throw std::runtime_error("landlock_verify: corrupt node parent chain");
        }
        current = current_node.parent;
    }
    std::reverse(result.begin(), result.end());
    return result;
}

inline const Mount* VirtualFileSystem::mount_at(NodeId node_id) const noexcept
{
    for (const Mount& mount : mounts_) {
        if (mount.mountpoint == node_id) {
            return &mount;
        }
    }
    return nullptr;
}

inline ResolvedPath VirtualFileSystem::resolve(std::string_view absolute_path,
                                               bool follow_final_symlink) const
{
    struct ViewDir {
        std::vector<NodeId> layers;
    };

    struct WalkState {
        NodeId current = kInvalidNode;
        ViewDir view;
        std::vector<NodeId> visible_chain;
        std::vector<std::vector<NodeId>> backing_chains;
        std::vector<MountCrossing> crossings;
        std::vector<std::string> logical_components;
    };

    struct LookupMatch {
        bool found = false;
        NodeId node = kInvalidNode;
        std::vector<NodeId> directory_layers;
    };

    auto make_error = [](std::string message) {
        ResolvedPath result;
        result.resolved = false;
        result.error = std::move(message);
        return result;
    };

    if (absolute_path.empty() || absolute_path.front() != '/') {
        return make_error("path must be absolute");
    }

    const auto apply_mount = [this](WalkState& state, const Mount& mount) {
        state.view.layers.clear();
        MountCrossing crossing;
        crossing.mountpoint = mount.mountpoint;
        crossing.kind = mount.kind;
        crossing.source = mount.source;
        crossing.lower = mount.lower;
        state.crossings.push_back(crossing);

        if (mount.kind == MountKind::Bind) {
            state.view.layers.push_back(mount.source);
            state.backing_chains.push_back(base_ancestors(mount.source));
            return;
        }

        state.view.layers.push_back(mount.source);
        state.view.layers.push_back(mount.lower);
        state.backing_chains.push_back(base_ancestors(mount.source));
        state.backing_chains.push_back(base_ancestors(mount.lower));
    };

    const auto make_root_state = [this, &apply_mount]() {
        WalkState state;
        state.current = root();
        state.visible_chain.push_back(root());
        state.view.layers.push_back(root());
        const Mount* root_mount = mount_at(root());
        if (root_mount != nullptr) {
            apply_mount(state, *root_mount);
        }
        return state;
    };

    const auto lookup = [this](const ViewDir& view, const std::string& name) {
        LookupMatch match;
        for (const NodeId layer : view.layers) {
            const std::optional<NodeId> child = base_child(layer, name);
            if (!child.has_value()) {
                continue;
            }
            if (!match.found) {
                match.found = true;
                match.node = *child;
                if (nodes_[*child].type == NodeType::Directory) {
                    match.directory_layers.push_back(*child);
                    continue;
                }
                break;
            }
            if (nodes_[match.node].type != NodeType::Directory) {
                break;
            }
            if (nodes_[*child].type != NodeType::Directory) {
                break;
            }
            match.directory_layers.push_back(*child);
        }
        return match;
    };

    std::deque<std::string> pending;
    for (std::string& component : detail::split_components(absolute_path)) {
        pending.push_back(std::move(component));
    }

    WalkState state = make_root_state();
    std::vector<WalkState> history;
    std::size_t symlink_count = 0U;
    constexpr std::size_t max_symlinks = 40U;

    while (!pending.empty()) {
        std::string component = std::move(pending.front());
        pending.pop_front();

        if (component.empty() || component == ".") {
            continue;
        }
        if (component == "..") {
            if (!history.empty()) {
                state = std::move(history.back());
                history.pop_back();
            }
            continue;
        }
        if (state.view.layers.empty()) {
            return make_error("path component follows a non-directory");
        }

        const LookupMatch match = lookup(state.view, component);
        if (!match.found) {
            return make_error("path component not found: " + component);
        }

        const VfsNode& child = nodes_[match.node];
        if (child.type == NodeType::Symlink) {
            if (pending.empty() && !follow_final_symlink) {
                WalkState next = state;
                next.current = child.id;
                next.visible_chain.push_back(child.id);
                next.logical_components.push_back(component);
                next.view.layers.clear();
                state = std::move(next);
                continue;
            }

            ++symlink_count;
            if (symlink_count > max_symlinks) {
                return make_error("too many levels of symbolic links");
            }
            std::vector<std::string> target_components =
                detail::split_components(child.symlink_target);
            if (child.symlink_target.front() == '/') {
                state = make_root_state();
                history.clear();
            }
            std::deque<std::string> expanded;
            for (std::string& target_component : target_components) {
                expanded.push_back(std::move(target_component));
            }
            for (std::string& remaining : pending) {
                expanded.push_back(std::move(remaining));
            }
            pending.swap(expanded);
            continue;
        }

        WalkState next = state;
        next.current = child.id;
        next.visible_chain.push_back(child.id);
        next.logical_components.push_back(component);
        next.view.layers.clear();

        if (child.type == NodeType::Directory) {
            const Mount* mount = mount_at(child.id);
            if (mount != nullptr) {
                apply_mount(next, *mount);
            } else {
                next.view.layers = match.directory_layers;
            }
        }

        history.push_back(std::move(state));
        state = std::move(next);

        if (child.type != NodeType::Directory && !pending.empty()) {
            return make_error("path component follows a non-directory");
        }
    }

    if (absolute_path.size() > 1U && absolute_path.back() == '/'
        && nodes_[state.current].type != NodeType::Directory) {
        return make_error("trailing slash requires a directory target");
    }

    ResolvedPath result;
    result.resolved = true;
    result.node = state.current;
    result.visible_chain = std::move(state.visible_chain);
    result.backing_chains = std::move(state.backing_chains);
    result.crossings = std::move(state.crossings);
    result.logical_components = std::move(state.logical_components);
    return result;
}

inline ValidationReport validate_policy(const Policy& policy, const VirtualFileSystem& vfs)
{
    ValidationReport report;

    if (policy.layers.empty()) {
        report.diagnostics.push_back(
            Diagnostic{DiagnosticCode::EmptyPolicy, Severity::Error, kNoIndex, kNoIndex,
                       "policy must contain at least one Landlock layer"});
    }
    if (policy.layers.size() > 16U) {
        report.diagnostics.push_back(
            Diagnostic{DiagnosticCode::TooManyLayers, Severity::Error, kNoIndex, kNoIndex,
                       "Landlock stack supports at most 16 nested layers"});
    }

    for (std::size_t layer_index = 0U; layer_index < policy.layers.size(); ++layer_index) {
        const PolicyLayer& layer = policy.layers[layer_index];
        if (!AbiTraits::supported(layer.abi_version)) {
            report.diagnostics.push_back(
                Diagnostic{DiagnosticCode::UnsupportedAbi, Severity::Error, layer_index, kNoIndex,
                           "ABI version " + std::to_string(layer.abi_version)
                               + " is outside the supported v1-v5 range"});
            continue;
        }

        const FsMask supported_fs = AbiTraits::fs_access_mask(layer.abi_version);
        const FsMask unsupported_fs =
            static_cast<FsMask>(layer.handled_access_fs & static_cast<FsMask>(~supported_fs));
        if (unsupported_fs != 0U) {
            report.diagnostics.push_back(
                Diagnostic{DiagnosticCode::UnsupportedFsAccess, Severity::Error, layer_index,
                           kNoIndex,
                           "handled_access_fs contains rights unavailable in ABI v"
                               + std::to_string(layer.abi_version) + ": "
                               + format_fs_mask(unsupported_fs)});
        }

        const NetMask supported_net = AbiTraits::net_access_mask(layer.abi_version);
        const NetMask unsupported_net =
            static_cast<NetMask>(layer.handled_access_net & static_cast<NetMask>(~supported_net));
        if (unsupported_net != 0U) {
            report.diagnostics.push_back(
                Diagnostic{DiagnosticCode::UnsupportedNetAccess, Severity::Error, layer_index,
                           kNoIndex,
                           "handled_access_net contains rights unavailable in ABI v"
                               + std::to_string(layer.abi_version) + ": "
                               + format_net_mask(unsupported_net)});
        }

        for (std::size_t rule_index = 0U; rule_index < layer.rules.size(); ++rule_index) {
            const PathBeneathRule& rule = layer.rules[rule_index];
            if (rule.anchor >= vfs.nodes().size()) {
                report.diagnostics.push_back(
                    Diagnostic{DiagnosticCode::UnknownAnchor, Severity::Error, layer_index,
                               rule_index, "path_beneath anchor node does not exist"});
            } else if (vfs.node(rule.anchor).type != NodeType::Directory) {
                report.diagnostics.push_back(
                    Diagnostic{DiagnosticCode::AnchorNotDirectory, Severity::Error, layer_index,
                               rule_index, "path_beneath anchor must be a directory"});
            }

            const FsMask outside =
                static_cast<FsMask>(rule.allowed_access
                                    & static_cast<FsMask>(~layer.handled_access_fs));
            if (outside != 0U) {
                report.diagnostics.push_back(
                    Diagnostic{DiagnosticCode::RuleOutsideHandledAccess, Severity::Error,
                               layer_index, rule_index,
                               "allowed_access " + detail::hex16(rule.allowed_access)
                                   + " is not a subset of handled_access_fs "
                                   + detail::hex16(layer.handled_access_fs) + " (outside: "
                                   + format_fs_mask(outside) + ")"});
            }
        }
    }

    return report;
}

inline PolicyVerifier::PolicyVerifier(Policy policy, VirtualFileSystem vfs)
    : policy_(std::move(policy))
    , vfs_(std::move(vfs))
    , validation_(validate_policy(policy_, vfs_))
{
}

inline bool PolicyVerifier::rule_matches(const ResolvedPath& path, NodeId anchor) const
{
    if (!detail::contains_node(path.visible_chain, anchor)) {
        return false;
    }
    for (const std::vector<NodeId>& backing : path.backing_chains) {
        if (!detail::contains_node(backing, anchor)) {
            return false;
        }
    }
    return true;
}

inline FsMask PolicyVerifier::layer_allowed_mask(std::size_t layer_index,
                                                 const ResolvedPath& path,
                                                 FsMask candidates) const
{
    const PolicyLayer& layer = policy_.layers[layer_index];
    FsMask result = candidates;
    for (unsigned index = 0U; index < 16U; ++index) {
        const FsMask one = static_cast<FsMask>(1U << index);
        if ((candidates & one) == 0U || (layer.handled_access_fs & one) == 0U) {
            continue;
        }
        FsMask granted = 0U;
        for (const PathBeneathRule& rule : layer.rules) {
            if ((rule.allowed_access & one) != 0U && rule_matches(path, rule.anchor)) {
                granted = static_cast<FsMask>(granted | one);
                break;
            }
        }
        if (granted == 0U) {
            result = static_cast<FsMask>(result & static_cast<FsMask>(~one));
        }
    }
    return result;
}

inline FsMask PolicyVerifier::effective_access(const ResolvedPath& path,
                                               FsMask candidates) const
{
    FsMask result = candidates;
    for (std::size_t layer_index = 0U; layer_index < policy_.layers.size(); ++layer_index) {
        result = static_cast<FsMask>(
            result & layer_allowed_mask(layer_index, path, candidates));
    }
    return result;
}

inline std::vector<ConvergenceStep> PolicyVerifier::convergence_trace(
    const ResolvedPath& path,
    FsMask candidates) const
{
    std::vector<ConvergenceStep> trace;
    FsMask current = candidates;
    for (std::size_t layer_index = 0U; layer_index < policy_.layers.size(); ++layer_index) {
        current = static_cast<FsMask>(
            current & layer_allowed_mask(layer_index, path, candidates));
        trace.push_back(ConvergenceStep{layer_index, current});
    }
    return trace;
}

inline AccessDecision PolicyVerifier::check_resolved(const ResolvedPath& path,
                                                     FsMask requested) const
{
    AccessDecision decision;
    decision.requested_access = requested;

    if (!validation_.ok()) {
        decision.denials.push_back(
            Denial{DenialReason::InvalidPolicy, kNoIndex, requested,
                   "policy validation failed; refusing to produce a permissive verdict"});
        return decision;
    }
    if (!path.ok()) {
        decision.denials.push_back(
            Denial{DenialReason::PathResolution, kNoIndex, requested, path.error});
        return decision;
    }

    decision.allowed_access = effective_access(path, requested);
    const FsMask missing =
        static_cast<FsMask>(requested & static_cast<FsMask>(~decision.allowed_access));
    for (unsigned index = 0U; index < 16U; ++index) {
        const FsMask one = static_cast<FsMask>(1U << index);
        if ((missing & one) == 0U) {
            continue;
        }
        for (std::size_t layer_index = 0U; layer_index < policy_.layers.size(); ++layer_index) {
            const FsMask layer_granted =
                layer_allowed_mask(layer_index, path, requested);
            if ((layer_granted & one) == 0U) {
                decision.denials.push_back(
                    Denial{DenialReason::LayerDenied, layer_index, one,
                           "layer " + std::to_string(layer_index) + " denies "
                               + std::string(to_string(static_cast<FsAccess>(one)))});
                break;
            }
        }
    }
    decision.allowed = (missing == 0U);
    return decision;
}

inline AccessDecision PolicyVerifier::check_path(std::string_view path,
                                                 FsMask requested,
                                                 bool follow_final_symlink) const
{
    return check_resolved(vfs_.resolve(path, follow_final_symlink), requested);
}

inline AccessDecision PolicyVerifier::check_network(NetMask requested) const
{
    AccessDecision decision;
    decision.requested_access = static_cast<FsMask>(requested);

    if (!validation_.ok()) {
        decision.denials.push_back(
            Denial{DenialReason::InvalidPolicy, kNoIndex, 0U,
                   "policy validation failed; refusing to produce a permissive verdict"});
        return decision;
    }

    for (unsigned index = 0U; index < 8U; ++index) {
        const NetMask one = static_cast<NetMask>(1U << index);
        if ((requested & one) == 0U) {
            continue;
        }
        if ((kAllNetAccess & one) == 0U) {
            decision.denials.push_back(
                Denial{DenialReason::InvalidRequest, kNoIndex, 0U,
                       "unknown network access bit"});
            continue;
        }
        for (std::size_t layer_index = 0U; layer_index < policy_.layers.size(); ++layer_index) {
            if ((policy_.layers[layer_index].handled_access_net & one) != 0U) {
                decision.denials.push_back(
                    Denial{DenialReason::NetworkDenied, layer_index, 0U,
                           "layer " + std::to_string(layer_index) + " handles "
                               + std::string(to_string(static_cast<NetAccess>(one)))
                               + " without a matching network allow rule"});
                break;
            }
        }
    }
    decision.allowed = decision.denials.empty();
    decision.allowed_access = decision.allowed ? static_cast<FsMask>(requested) : 0U;
    return decision;
}

inline AccessDecision PolicyVerifier::check_reparent(std::string_view source_path,
                                                     std::string_view destination_directory,
                                                     bool source_is_directory,
                                                     bool hard_link) const
{
    AccessDecision decision;

    if (!validation_.ok()) {
        decision.denials.push_back(
            Denial{DenialReason::InvalidPolicy, kNoIndex, 0U,
                   "policy validation failed; refusing to produce a permissive verdict"});
        return decision;
    }

    const ResolvedPath source = vfs_.resolve(source_path, false);
    const std::string source_parent_path = detail::parent_path(source_path);
    const ResolvedPath source_parent = vfs_.resolve(source_parent_path, true);
    const ResolvedPath destination_parent = vfs_.resolve(destination_directory, true);

    if (!source.ok() || !source_parent.ok() || !destination_parent.ok()) {
        const std::string error = !source.ok() ? source.error
            : (!source_parent.ok() ? source_parent.error : destination_parent.error);
        decision.denials.push_back(
            Denial{DenialReason::PathResolution, kNoIndex, 0U, error});
        return decision;
    }
    if (vfs_.node(destination_parent.node).type != NodeType::Directory) {
        decision.denials.push_back(
            Denial{DenialReason::InvalidRequest, kNoIndex, 0U,
                   "destination path is not a directory"});
        return decision;
    }
    const bool actual_source_is_directory =
        vfs_.node(source.node).type == NodeType::Directory;
    if (source_is_directory != actual_source_is_directory) {
        decision.denials.push_back(
            Denial{DenialReason::InvalidRequest, kNoIndex, 0U,
                   "source_is_directory does not match the resolved source node"});
        return decision;
    }
    if (hard_link && actual_source_is_directory) {
        decision.denials.push_back(
            Denial{DenialReason::InvalidRequest, kNoIndex, 0U,
                   "hard links to directories are not permitted"});
        return decision;
    }

    FsMask checked = 0U;
    FsMask granted = 0U;

    const auto check_right = [this, &decision, &checked, &granted](
                                 const ResolvedPath& path,
                                 FsAccess right,
                                 DenialReason reason,
                                 const std::string& description) {
        const FsMask wanted = bit(right);
        checked = static_cast<FsMask>(checked | wanted);
        const FsMask available = effective_access(path, wanted);
        if ((available & wanted) == wanted) {
            granted = static_cast<FsMask>(granted | wanted);
        } else {
            decision.denials.push_back(
                Denial{reason, kNoIndex, wanted, description});
        }
    };

    if (!hard_link) {
        check_right(source_parent,
                    source_is_directory ? FsAccess::RemoveDir : FsAccess::RemoveFile,
                    DenialReason::SourceRemoveDenied,
                    "source parent does not grant the removal right for rename");
    }

    check_right(destination_parent,
                source_is_directory ? FsAccess::MakeDir : FsAccess::MakeReg,
                DenialReason::DestinationCreateDenied,
                "destination parent does not grant the creation right");

    const bool cross_directory =
        source_parent.node != destination_parent.node
        || source_parent.visible_chain != destination_parent.visible_chain
        || source_parent.backing_chains != destination_parent.backing_chains;
    if (cross_directory) {
        check_right(source_parent, FsAccess::Refer,
                    DenialReason::SourceReferDenied,
                    "source parent does not grant LANDLOCK_ACCESS_FS_REFER");
        check_right(destination_parent, FsAccess::Refer,
                    DenialReason::DestinationReferDenied,
                    "destination parent does not grant LANDLOCK_ACCESS_FS_REFER");

        const FsMask source_mask = effective_access(source, kAllFsAccess);
        const FsMask destination_mask = effective_access(destination_parent, kAllFsAccess);
        const FsMask escalated =
            static_cast<FsMask>(destination_mask & static_cast<FsMask>(~source_mask));
        if (escalated != 0U) {
            decision.denials.push_back(
                Denial{DenialReason::PermissionEscalation, kNoIndex, escalated,
                       "destination grants rights not granted at the source: "
                           + format_fs_mask(escalated)});
        }
    }

    decision.requested_access = checked;
    decision.allowed_access = granted;
    decision.allowed = decision.denials.empty();
    return decision;
}

inline AccessDecision PolicyVerifier::check_rename(std::string_view source_path,
                                                   std::string_view destination_directory,
                                                   bool source_is_directory) const
{
    return check_reparent(source_path, destination_directory, source_is_directory, false);
}

inline AccessDecision PolicyVerifier::check_link(std::string_view source_path,
                                                 std::string_view destination_directory) const
{
    return check_reparent(source_path, destination_directory, false, true);
}

inline std::set<NodeId> PolicyVerifier::matching_anchors(const ResolvedPath& path) const
{
    std::set<NodeId> result;
    for (const PolicyLayer& layer : policy_.layers) {
        for (const PathBeneathRule& rule : layer.rules) {
            if (rule_matches(path, rule.anchor)) {
                result.insert(rule.anchor);
            }
        }
    }
    return result;
}

inline AuditReport PolicyVerifier::audit(const AuditOptions& options) const
{
    AuditReport report;

    if (!validation_.ok()) {
        std::string detail;
        for (const Diagnostic& diagnostic : validation_.diagnostics) {
            if (diagnostic.severity == Severity::Error
                || diagnostic.severity == Severity::Critical) {
                if (!detail.empty()) {
                    detail.append("; ");
                }
                detail.append(to_string(diagnostic.code));
                detail.append(": ");
                detail.append(diagnostic.message);
            }
        }
        report.findings.push_back(
            Finding{FindingCode::InvalidPolicy, Severity::Critical, kNoIndex, {},
                    "policy validation failed: " + detail});
        return report;
    }

    if (options.check_abi_downgrade) {
        for (std::size_t layer_index = 0U; layer_index < policy_.layers.size(); ++layer_index) {
            const PolicyLayer& layer = policy_.layers[layer_index];
            if (layer.abi_version < 2U && !has(layer.handled_access_fs, FsAccess::Refer)) {
                report.findings.push_back(
                    Finding{FindingCode::AbiMissingRefer, Severity::Critical, layer_index, {},
                            "ABI v" + std::to_string(layer.abi_version)
                                + " cannot handle REFER; cross-directory moves may be unchecked"});
            }
            if (layer.abi_version < 3U && !has(layer.handled_access_fs, FsAccess::Truncate)) {
                report.findings.push_back(
                    Finding{FindingCode::AbiMissingTruncate, Severity::Critical, layer_index, {},
                            "ABI v" + std::to_string(layer.abi_version)
                                + " cannot handle TRUNCATE; truncation is left unrestricted"});
            }
            if (layer.abi_version < 4U && !has(layer.handled_access_fs, FsAccess::IoctlDev)) {
                report.findings.push_back(
                    Finding{FindingCode::AbiMissingIoctlDev, Severity::Critical, layer_index, {},
                            "ABI v" + std::to_string(layer.abi_version)
                                + " cannot handle IOCTL_DEV; device ioctls are left unrestricted"});
            }
        }
    }

    if (options.check_handled_omissions) {
        for (unsigned access_index = 0U; access_index < 16U; ++access_index) {
            const FsAccess access = static_cast<FsAccess>(
                static_cast<FsMask>(1U << access_index));
            if (!detail::is_high_risk(access)) {
                continue;
            }

            std::size_t abi_capable_layers = 0U;
            std::size_t handling_layers = 0U;
            std::size_t first_missing = kNoIndex;
            for (std::size_t layer_index = 0U; layer_index < policy_.layers.size();
                 ++layer_index) {
                const PolicyLayer& layer = policy_.layers[layer_index];
                if (!AbiTraits::supports(access, layer.abi_version)) {
                    continue;
                }
                ++abi_capable_layers;
                if (has(layer.handled_access_fs, access)) {
                    ++handling_layers;
                } else if (first_missing == kNoIndex) {
                    first_missing = layer_index;
                }
            }

            if (abi_capable_layers == 0U) {
                continue;
            }
            if (handling_layers == 0U) {
                report.findings.push_back(
                    Finding{FindingCode::HandledBitOmission, Severity::Critical, kNoIndex, {},
                            std::string(to_string(access))
                                + " is left unhandled by every ABI-capable layer and therefore "
                                  "defaults to unrestricted"});
            } else if (handling_layers < abi_capable_layers) {
                report.findings.push_back(
                    Finding{FindingCode::HandledBitOmission, Severity::Critical, first_missing, {},
                            std::string(to_string(access))
                                + " is handled by another layer but omitted by layer "
                                + std::to_string(first_missing)
                                + ", which makes that layer permissive for the right"});
            }
        }
    }

    if (options.check_mount_escapes) {
        for (const Mount& mount : vfs_.mounts()) {
            const ResolvedPath mountpoint = vfs_.resolve(vfs_.base_path(mount.mountpoint), true);
            if (!mountpoint.ok()) {
                continue;
            }
            const std::set<NodeId> mount_anchors = matching_anchors(mountpoint);
            const auto source_is_contained = [this, &mount_anchors](NodeId source) {
                const std::vector<NodeId> ancestors = vfs_.base_ancestors(source);
                for (const NodeId anchor : mount_anchors) {
                    if (detail::contains_node(ancestors, anchor)) {
                        return true;
                    }
                }
                return false;
            };

            const std::string source_path = vfs_.base_path(mount.source);
            const bool source_sensitive = detail::any_sensitive_path(
                source_path, options.extra_sensitive_paths);
            const bool source_contained = source_is_contained(mount.source);
            if (source_sensitive || !source_contained) {
                const FindingCode code = mount.kind == MountKind::Bind
                    ? FindingCode::BindMountEscape
                    : FindingCode::OverlayEscape;
                report.findings.push_back(
                    Finding{code, Severity::Critical, kNoIndex,
                            vfs_.base_path(mount.mountpoint),
                            std::string(to_string(mount.kind)) + " mount exposes backing path "
                                + source_path + " outside the authorized mount subtree"});
            }

            if (mount.kind == MountKind::Overlay) {
                const std::string lower_path = vfs_.base_path(mount.lower);
                const bool lower_sensitive = detail::any_sensitive_path(
                    lower_path, options.extra_sensitive_paths);
                if (lower_sensitive || !source_is_contained(mount.lower)) {
                    report.findings.push_back(
                        Finding{FindingCode::OverlayEscape, Severity::Critical, kNoIndex,
                                vfs_.base_path(mount.mountpoint),
                                "overlay lower layer exposes backing path " + lower_path
                                    + " outside the authorized mount subtree"});
                }
            }
        }
    }

    if (options.check_symlink_escapes) {
        for (const VfsNode& node : vfs_.nodes()) {
            if (node.type != NodeType::Symlink) {
                continue;
            }
            const std::string link_path = vfs_.base_path(node.id);
            const std::string lexical_target = detail::lexical_target_path(
                link_path, node.symlink_target);
            const ResolvedPath target = vfs_.resolve(link_path, true);
            if (!target.ok()) {
                if (detail::any_sensitive_path(
                        lexical_target, options.extra_sensitive_paths)) {
                    report.findings.push_back(
                        Finding{FindingCode::SymlinkEscape, Severity::Critical, kNoIndex,
                                link_path,
                                "symlink lexically targets sensitive path "
                                    + lexical_target});
                }
                continue;
            }

            const std::string logical_target = target.logical_path();
            const std::string backing_target = vfs_.base_path(target.node);
            const bool sensitive =
                detail::any_sensitive_path(logical_target, options.extra_sensitive_paths)
                || detail::any_sensitive_path(backing_target, options.extra_sensitive_paths)
                || detail::any_sensitive_path(
                    lexical_target, options.extra_sensitive_paths);

            const ResolvedPath parent =
                vfs_.resolve(detail::parent_path(link_path), true);
            const std::set<NodeId> parent_anchors =
                parent.ok() ? matching_anchors(parent) : std::set<NodeId>{};
            const std::set<NodeId> target_anchors = matching_anchors(target);
            bool same_authorization = false;
            for (const NodeId anchor : parent_anchors) {
                if (target_anchors.find(anchor) != target_anchors.end()) {
                    same_authorization = true;
                    break;
                }
            }

            if (sensitive) {
                report.findings.push_back(
                    Finding{FindingCode::SymlinkEscape, Severity::Critical, kNoIndex, link_path,
                            "symlink resolves to sensitive path " + logical_target});
            } else if (!parent_anchors.empty() && !same_authorization) {
                report.findings.push_back(
                    Finding{FindingCode::SymlinkEscape, Severity::Critical, kNoIndex, link_path,
                            "symlink escapes its authorized subtree to " + logical_target});
            }
        }
    }

    if (options.check_sensitive_reachability) {
        for (const VfsNode& node : vfs_.nodes()) {
            if (node.type == NodeType::Symlink) {
                continue;
            }
            const std::string path = vfs_.base_path(node.id);
            if (!detail::any_sensitive_path(path, options.extra_sensitive_paths)) {
                continue;
            }
            const ResolvedPath resolved = vfs_.resolve(path, true);
            if (!resolved.ok()) {
                continue;
            }
            const FsMask reachable = effective_access(resolved, kAllFsAccess);
            if (reachable != 0U) {
                report.findings.push_back(
                    Finding{FindingCode::SensitivePathReachable, Severity::Critical, kNoIndex,
                            path,
                            "policy grants rights to sensitive path: "
                                + format_fs_mask(reachable)});
            }
        }
    }

    if (options.check_rename_escalation) {
        std::vector<NodeId> directories;
        directories.push_back(vfs_.root());
        for (const VfsNode& node : vfs_.nodes()) {
            if (node.type == NodeType::Directory && node.id != vfs_.root()) {
                directories.push_back(node.id);
            }
        }

        std::size_t checks = 0U;
        bool found = false;
        for (const VfsNode& source_node : vfs_.nodes()) {
            if (found || source_node.id == vfs_.root() || source_node.parent == kInvalidNode) {
                continue;
            }
            const std::string source_path = vfs_.base_path(source_node.id);
            const bool source_is_directory = source_node.type == NodeType::Directory;
            for (const NodeId destination : directories) {
                if (checks >= options.max_rename_checks) {
                    found = true;
                    break;
                }
                if (destination == source_node.parent) {
                    continue;
                }
                ++checks;
                const AccessDecision decision = check_rename(
                    source_path, vfs_.base_path(destination), source_is_directory);
                bool only_escalation = !decision.denials.empty();
                FsMask escalated = 0U;
                for (const Denial& denial : decision.denials) {
                    if (denial.reason == DenialReason::PermissionEscalation) {
                        escalated = static_cast<FsMask>(
                            escalated | denial.rights);
                    } else {
                        only_escalation = false;
                    }
                }
                if (only_escalation && escalated != 0U) {
                    report.findings.push_back(
                        Finding{FindingCode::RenameEscalation, Severity::Critical, kNoIndex,
                                source_path,
                                "rename to " + vfs_.base_path(destination)
                                    + " would gain rights " + format_fs_mask(escalated)});
                    found = true;
                    break;
                }
            }
        }
    }

    return report;
}

}

#endif
