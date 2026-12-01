#pragma once

#include <cstddef>
#include <cstdint>
#include <memory>
#include <optional>
#include <stdexcept>
#include <string>
#include <unordered_map>
#include <vector>

namespace landlock_sim {

inline constexpr int kMinAbiVersion = 1;
inline constexpr int kMaxAbiVersion = 5;

inline constexpr std::uint64_t kFsExecute = std::uint64_t{1} << 0;
inline constexpr std::uint64_t kFsWriteFile = std::uint64_t{1} << 1;
inline constexpr std::uint64_t kFsReadFile = std::uint64_t{1} << 2;
inline constexpr std::uint64_t kFsReadDir = std::uint64_t{1} << 3;
inline constexpr std::uint64_t kFsRemoveDir = std::uint64_t{1} << 4;
inline constexpr std::uint64_t kFsRemoveFile = std::uint64_t{1} << 5;
inline constexpr std::uint64_t kFsMakeChar = std::uint64_t{1} << 6;
inline constexpr std::uint64_t kFsMakeDir = std::uint64_t{1} << 7;
inline constexpr std::uint64_t kFsMakeReg = std::uint64_t{1} << 8;
inline constexpr std::uint64_t kFsMakeSock = std::uint64_t{1} << 9;
inline constexpr std::uint64_t kFsMakeFifo = std::uint64_t{1} << 10;
inline constexpr std::uint64_t kFsMakeBlock = std::uint64_t{1} << 11;
inline constexpr std::uint64_t kFsMakeSym = std::uint64_t{1} << 12;
inline constexpr std::uint64_t kFsRefer = std::uint64_t{1} << 13;
inline constexpr std::uint64_t kFsTruncate = std::uint64_t{1} << 14;
inline constexpr std::uint64_t kFsIoctlDev = std::uint64_t{1} << 15;

inline constexpr std::uint64_t kFsKnownMask = (std::uint64_t{1} << 16) - 1;
inline constexpr std::uint64_t kFsAbi1Mask = (std::uint64_t{1} << 13) - 1;
inline constexpr std::uint64_t kFsAbi2Mask = (std::uint64_t{1} << 14) - 1;
inline constexpr std::uint64_t kFsAbi3Mask = (std::uint64_t{1} << 15) - 1;
inline constexpr std::uint64_t kFsAbi4Mask = kFsAbi3Mask;
inline constexpr std::uint64_t kFsAbi5Mask = (std::uint64_t{1} << 16) - 1;

inline constexpr std::uint64_t kFsTopologyMask =
    kFsRefer | kFsRemoveDir | kFsRemoveFile | kFsMakeChar | kFsMakeDir |
    kFsMakeReg | kFsMakeSock | kFsMakeFifo | kFsMakeBlock | kFsMakeSym;
inline constexpr std::uint64_t kFsContentInheritanceMask =
    kFsKnownMask & ~kFsTopologyMask;

inline constexpr std::uint64_t kNetBindTcp = std::uint64_t{1} << 0;
inline constexpr std::uint64_t kNetConnectTcp = std::uint64_t{1} << 1;
inline constexpr std::uint64_t kNetKnownMask = (std::uint64_t{1} << 2) - 1;
inline constexpr std::uint64_t kNetAbi1Mask = 0;
inline constexpr std::uint64_t kNetAbi2Mask = 0;
inline constexpr std::uint64_t kNetAbi3Mask = 0;
inline constexpr std::uint64_t kNetAbi4Mask = kNetKnownMask;
inline constexpr std::uint64_t kNetAbi5Mask = kNetKnownMask;

class PolicyError : public std::runtime_error {
public:
    explicit PolicyError(const std::string& message) : std::runtime_error(message) {}
};

bool isSupportedAbiVersion(int abi);
std::uint64_t fsMaskForAbiVersion(int abi);
std::uint64_t netMaskForAbiVersion(int abi);
std::uint64_t clampFsAccessForAbi(int abi, std::uint64_t mask);
std::uint64_t clampNetAccessForAbi(int abi, std::uint64_t mask);
std::string fsAccessNames(std::uint64_t mask);
std::string netAccessNames(std::uint64_t mask);

struct MaskCheck {
    std::uint64_t accepted = 0;
    std::uint64_t unsupported_by_abi = 0;
    std::uint64_t reserved_bits = 0;
    bool valid = true;
};

MaskCheck checkFsMask(int abi, std::uint64_t mask);
MaskCheck checkNetMask(int abi, std::uint64_t mask);

enum class NodeKind {
    Directory,
    RegularFile,
    Symlink,
    CharacterDevice,
    BlockDevice,
    Fifo,
    Socket,
};

std::string nodeKindName(NodeKind kind);
std::uint64_t removeAccessForNodeKind(NodeKind kind);
std::uint64_t makeAccessForNodeKind(NodeKind kind);

struct NodeInfo {
    std::uint64_t id = 0;
    NodeKind kind = NodeKind::RegularFile;
    std::uint64_t parent_id = 0;
    std::string name;
    std::string symlink_target;
};

struct ParentEntry {
    std::uint64_t parent_id = 0;
    std::string name;
    std::optional<std::uint64_t> entry_id;
};

class VirtualFileSystem {
public:
    VirtualFileSystem();

    std::uint64_t rootId() const noexcept { return root_id_; }
    std::uint64_t createDirectory(const std::string& path);
    std::uint64_t createFile(
        const std::string& path, NodeKind kind = NodeKind::RegularFile);
    std::uint64_t createSymlink(
        const std::string& link_path, const std::string& target);

    bool hasNode(std::uint64_t id) const;
    NodeInfo node(std::uint64_t id) const;
    std::uint64_t parentId(std::uint64_t id) const;
    std::optional<std::uint64_t> childId(
        std::uint64_t parent_id, const std::string& name) const;

    std::uint64_t resolve(const std::string& path, bool follow_symlinks = true) const;
    ParentEntry resolveParentEntry(const std::string& path) const;
    std::string displayPath(std::uint64_t id) const;
    std::vector<std::uint64_t> ancestorChain(std::uint64_t id) const;
    bool isAncestor(std::uint64_t ancestor_id, std::uint64_t node_id) const;

private:
    struct Node {
        std::uint64_t id = 0;
        NodeKind kind = NodeKind::RegularFile;
        std::uint64_t parent_id = 0;
        std::string name;
        std::string target;
    };

    std::uint64_t createNode(
        const std::string& path, NodeKind kind, const std::string& target);
    std::uint64_t resolveComponents(
        const std::vector<std::string>& components, bool follow_symlinks) const;

    std::unordered_map<std::uint64_t, Node> nodes_;
    std::unordered_map<std::uint64_t, std::unordered_map<std::string, std::uint64_t>>
        children_;
    std::uint64_t next_id_ = 1;
    std::uint64_t root_id_ = 0;
};

struct DomainConfig {
    int abi = kMaxAbiVersion;
    std::uint64_t handled_fs = kFsAbi5Mask;
    std::uint64_t handled_net = kNetKnownMask;
    std::string name;
};

struct FsRule {
    std::uint64_t id = 0;
    std::uint64_t inode_id = 0;
    std::uint64_t allowed_access = 0;
    std::string label;
};

struct NetRule {
    std::uint64_t id = 0;
    std::uint64_t access = 0;
    std::uint16_t port = 0;
    std::string label;
};

class Domain {
public:
    explicit Domain(DomainConfig config);

    int abi() const noexcept { return abi_; }
    const std::string& name() const noexcept { return name_; }
    std::uint64_t handledFs() const noexcept { return handled_fs_; }
    std::uint64_t handledNet() const noexcept { return handled_net_; }
    std::uint64_t unsupportedFsMask() const noexcept { return unsupported_fs_; }
    std::uint64_t unsupportedNetMask() const noexcept { return unsupported_net_; }

    void addFsRule(
        const VirtualFileSystem& filesystem,
        std::uint64_t inode_id,
        std::uint64_t allowed_access,
        std::string label = {});
    void addTcpRule(
        std::uint64_t access, std::uint16_t port, std::string label = {});

    const std::vector<FsRule>& fsRules() const noexcept { return fs_rules_; }
    const std::vector<NetRule>& netRules() const noexcept { return net_rules_; }

    std::uint64_t allowedFsAtInode(
        const VirtualFileSystem& filesystem, std::uint64_t inode_id) const;
    std::uint64_t allowedNetAtPort(std::uint16_t port) const;

private:
    DomainConfig config_;
    int abi_ = kMaxAbiVersion;
    std::string name_;
    std::uint64_t handled_fs_ = 0;
    std::uint64_t handled_net_ = 0;
    std::uint64_t unsupported_fs_ = 0;
    std::uint64_t unsupported_net_ = 0;
    std::uint64_t next_fs_rule_id_ = 1;
    std::uint64_t next_net_rule_id_ = 1;
    std::vector<FsRule> fs_rules_;
    std::vector<NetRule> net_rules_;
};

struct PolicyDecision {
    bool allowed = false;
    bool managed = false;
    std::string code = "EINVAL";
    std::string reason;
    std::optional<std::size_t> blocking_domain;
    std::uint64_t missing_fs = 0;
    std::uint64_t source_inherited_fs = 0;
    std::uint64_t destination_inherited_fs = 0;
    std::uint64_t extra_inherited_fs = 0;
    std::vector<std::string> trace;
};

class LandlockEngine {
public:
    VirtualFileSystem& filesystem() noexcept { return filesystem_; }
    const VirtualFileSystem& filesystem() const noexcept { return filesystem_; }

    Domain& addDomain(DomainConfig config);
    Domain& domain(std::size_t index);
    const Domain& domain(std::size_t index) const;
    std::size_t domainCount() const noexcept { return domains_.size(); }

    void addFsRule(
        std::size_t domain_index,
        const std::string& path,
        std::uint64_t allowed_access,
        std::string label = {});
    void addFsRuleInode(
        std::size_t domain_index,
        std::uint64_t inode_id,
        std::uint64_t allowed_access,
        std::string label = {});
    void addTcpRule(
        std::size_t domain_index,
        std::uint64_t access,
        std::uint16_t port,
        std::string label = {});

    PolicyDecision checkFsPath(
        const std::string& path, std::uint64_t requested_fs) const;
    PolicyDecision checkFsInode(
        std::uint64_t inode_id, std::uint64_t requested_fs) const;
    PolicyDecision checkTcpBind(std::uint16_t port) const;
    PolicyDecision checkTcpConnect(std::uint16_t port) const;
    PolicyDecision checkRename(
        const std::string& source_path, const std::string& destination_path) const;
    PolicyDecision checkHardLink(
        const std::string& source_path, const std::string& link_path) const;

private:
    PolicyDecision checkTcpPort(
        std::uint16_t port, std::uint64_t access, const std::string& operation) const;
    PolicyDecision checkReparent(
        const std::string& source_path,
        const std::string& destination_path,
        bool is_rename) const;
    std::uint64_t chainInheritedMask(
        std::uint64_t inode_id, std::uint64_t comparison_mask) const;

    VirtualFileSystem filesystem_;
    std::vector<std::unique_ptr<Domain>> domains_;
};

} // namespace landlock_sim
