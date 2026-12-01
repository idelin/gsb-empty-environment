#include "landlock/engine.hpp"

#include <algorithm>
#include <array>
#include <utility>

namespace landlock_sim {

namespace {

std::vector<std::string> splitPath(const std::string& path) {
    std::vector<std::string> components;
    std::size_t start = 0;
    while (start < path.size()) {
        const std::size_t slash = path.find('/', start);
        const std::size_t length =
            slash == std::string::npos ? std::string::npos : slash - start;
        if (length != 0) {
            components.push_back(path.substr(start, length));
        }
        if (slash == std::string::npos) {
            break;
        }
        start = slash + 1;
    }
    return components;
}

std::string joinNames(const std::vector<std::string>& names) {
    std::string result;
    for (std::size_t index = 0; index < names.size(); ++index) {
        if (index != 0) {
            result += '|';
        }
        result += names[index];
    }
    return result;
}

PolicyDecision denyDecision(
    std::string code,
    std::string reason,
    std::optional<std::size_t> blocking_domain = std::nullopt,
    std::uint64_t missing_fs = 0) {
    PolicyDecision decision;
    decision.allowed = false;
    decision.managed = true;
    decision.code = std::move(code);
    decision.reason = std::move(reason);
    decision.blocking_domain = blocking_domain;
    decision.missing_fs = missing_fs;
    return decision;
}

} // namespace

bool isSupportedAbiVersion(int abi) {
    return abi >= kMinAbiVersion && abi <= kMaxAbiVersion;
}

std::uint64_t fsMaskForAbiVersion(int abi) {
    switch (abi) {
    case 1:
        return kFsAbi1Mask;
    case 2:
        return kFsAbi2Mask;
    case 3:
    case 4:
        return kFsAbi3Mask;
    case 5:
        return kFsAbi5Mask;
    default:
        throw PolicyError("unsupported Landlock ABI version: " + std::to_string(abi));
    }
}

std::uint64_t netMaskForAbiVersion(int abi) {
    switch (abi) {
    case 1:
    case 2:
    case 3:
        return kNetAbi1Mask;
    case 4:
    case 5:
        return kNetAbi4Mask;
    default:
        throw PolicyError("unsupported Landlock ABI version: " + std::to_string(abi));
    }
}

std::uint64_t clampFsAccessForAbi(int abi, std::uint64_t mask) {
    return mask & fsMaskForAbiVersion(abi);
}

std::uint64_t clampNetAccessForAbi(int abi, std::uint64_t mask) {
    return mask & netMaskForAbiVersion(abi);
}

std::string fsAccessNames(std::uint64_t mask) {
    static constexpr std::array<const char*, 16> kNames = {
        "EXECUTE",
        "WRITE_FILE",
        "READ_FILE",
        "READ_DIR",
        "REMOVE_DIR",
        "REMOVE_FILE",
        "MAKE_CHAR",
        "MAKE_DIR",
        "MAKE_REG",
        "MAKE_SOCK",
        "MAKE_FIFO",
        "MAKE_BLOCK",
        "MAKE_SYM",
        "REFER",
        "TRUNCATE",
        "IOCTL_DEV",
    };

    std::vector<std::string> names;
    for (int bit = 0; bit < 16; ++bit) {
        const std::uint64_t access = std::uint64_t{1} << bit;
        if ((mask & access) != 0) {
            names.emplace_back(kNames[static_cast<std::size_t>(bit)]);
        }
    }
    if ((mask & ~kFsKnownMask) != 0) {
        names.emplace_back("RESERVED_FS_BITS");
    }
    return joinNames(names);
}

std::string netAccessNames(std::uint64_t mask) {
    std::vector<std::string> names;
    if ((mask & kNetBindTcp) != 0) {
        names.emplace_back("BIND_TCP");
    }
    if ((mask & kNetConnectTcp) != 0) {
        names.emplace_back("CONNECT_TCP");
    }
    if ((mask & ~kNetKnownMask) != 0) {
        names.emplace_back("RESERVED_NET_BITS");
    }
    return joinNames(names);
}

MaskCheck checkFsMask(int abi, std::uint64_t mask) {
    if (!isSupportedAbiVersion(abi)) {
        throw PolicyError("unsupported Landlock ABI version: " + std::to_string(abi));
    }
    const std::uint64_t abi_mask = fsMaskForAbiVersion(abi);
    MaskCheck result;
    result.reserved_bits = mask & ~kFsKnownMask;
    result.unsupported_by_abi = mask & kFsKnownMask & ~abi_mask;
    result.accepted = mask & kFsKnownMask & abi_mask;
    result.valid = result.reserved_bits == 0;
    return result;
}

MaskCheck checkNetMask(int abi, std::uint64_t mask) {
    if (!isSupportedAbiVersion(abi)) {
        throw PolicyError("unsupported Landlock ABI version: " + std::to_string(abi));
    }
    const std::uint64_t abi_mask = netMaskForAbiVersion(abi);
    MaskCheck result;
    result.reserved_bits = mask & ~kNetKnownMask;
    result.unsupported_by_abi = mask & kNetKnownMask & ~abi_mask;
    result.accepted = mask & kNetKnownMask & abi_mask;
    result.valid = result.reserved_bits == 0;
    return result;
}

std::string nodeKindName(NodeKind kind) {
    switch (kind) {
    case NodeKind::Directory:
        return "directory";
    case NodeKind::RegularFile:
        return "regular-file";
    case NodeKind::Symlink:
        return "symlink";
    case NodeKind::CharacterDevice:
        return "character-device";
    case NodeKind::BlockDevice:
        return "block-device";
    case NodeKind::Fifo:
        return "fifo";
    case NodeKind::Socket:
        return "socket";
    }
    return "unknown";
}

std::uint64_t removeAccessForNodeKind(NodeKind kind) {
    return kind == NodeKind::Directory ? kFsRemoveDir : kFsRemoveFile;
}

std::uint64_t makeAccessForNodeKind(NodeKind kind) {
    switch (kind) {
    case NodeKind::Directory:
        return kFsMakeDir;
    case NodeKind::RegularFile:
        return kFsMakeReg;
    case NodeKind::Symlink:
        return kFsMakeSym;
    case NodeKind::CharacterDevice:
        return kFsMakeChar;
    case NodeKind::BlockDevice:
        return kFsMakeBlock;
    case NodeKind::Fifo:
        return kFsMakeFifo;
    case NodeKind::Socket:
        return kFsMakeSock;
    }
    return 0;
}

VirtualFileSystem::VirtualFileSystem() {
    Node root;
    root.id = 1;
    root.kind = NodeKind::Directory;
    root.parent_id = 1;
    root.name = "";
    root_id_ = 1;
    next_id_ = 2;
    nodes_.emplace(root.id, root);
    children_.emplace(root_id_, std::unordered_map<std::string, std::uint64_t>{});
}

std::uint64_t VirtualFileSystem::createDirectory(const std::string& path) {
    return createNode(path, NodeKind::Directory, "");
}

std::uint64_t VirtualFileSystem::createFile(
    const std::string& path, NodeKind kind) {
    return createNode(path, kind, "");
}

std::uint64_t VirtualFileSystem::createSymlink(
    const std::string& link_path, const std::string& target) {
    return createNode(link_path, NodeKind::Symlink, target);
}

bool VirtualFileSystem::hasNode(std::uint64_t id) const {
    return nodes_.find(id) != nodes_.end();
}

NodeInfo VirtualFileSystem::node(std::uint64_t id) const {
    const Node& stored = nodes_.at(id);
    return NodeInfo{
        stored.id,
        stored.kind,
        stored.parent_id,
        stored.name,
        stored.target,
    };
}

std::uint64_t VirtualFileSystem::parentId(std::uint64_t id) const {
    return nodes_.at(id).parent_id;
}

std::optional<std::uint64_t> VirtualFileSystem::childId(
    std::uint64_t parent_id, const std::string& name) const {
    const auto parent_it = children_.find(parent_id);
    if (parent_it == children_.end()) {
        return std::nullopt;
    }
    const auto child_it = parent_it->second.find(name);
    if (child_it == parent_it->second.end()) {
        return std::nullopt;
    }
    return child_it->second;
}

std::uint64_t VirtualFileSystem::resolve(
    const std::string& path, bool follow_symlinks) const {
    return resolveComponents(splitPath(path), follow_symlinks);
}

ParentEntry VirtualFileSystem::resolveParentEntry(const std::string& path) const {
    if (path.empty() || path[0] != '/') {
        throw PolicyError("path must be absolute: " + path);
    }
    const std::vector<std::string> components = splitPath(path);
    if (components.empty()) {
        throw PolicyError("path has no parent entry: " + path);
    }
    const std::vector<std::string> parent_components(
        components.begin(), components.end() - 1);
    ParentEntry entry;
    entry.parent_id = resolveComponents(parent_components, true);
    entry.name = components.back();
    entry.entry_id = childId(entry.parent_id, entry.name);
    return entry;
}

std::string VirtualFileSystem::displayPath(std::uint64_t id) const {
    if (id == root_id_) {
        return "/";
    }
    std::vector<std::string> names;
    std::uint64_t current = id;
    while (true) {
        const Node& stored = nodes_.at(current);
        if (stored.parent_id == current) {
            break;
        }
        names.push_back(stored.name);
        current = stored.parent_id;
    }
    std::reverse(names.begin(), names.end());
    std::string result;
    for (const std::string& name : names) {
        result += '/';
        result += name;
    }
    return result.empty() ? "/" : result;
}

std::vector<std::uint64_t> VirtualFileSystem::ancestorChain(
    std::uint64_t id) const {
    std::vector<std::uint64_t> chain;
    std::uint64_t current = id;
    while (true) {
        chain.push_back(current);
        const Node& stored = nodes_.at(current);
        if (stored.parent_id == current) {
            break;
        }
        current = stored.parent_id;
    }
    return chain;
}

bool VirtualFileSystem::isAncestor(
    std::uint64_t ancestor_id, std::uint64_t node_id) const {
    const std::vector<std::uint64_t> chain = ancestorChain(node_id);
    return std::find(chain.begin(), chain.end(), ancestor_id) != chain.end();
}

std::uint64_t VirtualFileSystem::createNode(
    const std::string& path, NodeKind kind, const std::string& target) {
    if (path.empty() || path[0] != '/') {
        throw PolicyError("path must be absolute: " + path);
    }
    const std::vector<std::string> components = splitPath(path);
    if (components.empty()) {
        throw PolicyError("cannot create root node: " + path);
    }

    std::uint64_t current = root_id_;
    for (std::size_t index = 0; index + 1 < components.size(); ++index) {
        const std::string& part = components[index];
        if (part == ".") {
            continue;
        }
        if (part == "..") {
            current = nodes_.at(current).parent_id;
            continue;
        }

        auto parent_children = children_.find(current);
        if (parent_children == children_.end()) {
            throw PolicyError("internal virtual filesystem error");
        }
        auto child = parent_children->second.find(part);
        if (child == parent_children->second.end()) {
            const std::uint64_t directory_id = next_id_++;
            Node directory;
            directory.id = directory_id;
            directory.kind = NodeKind::Directory;
            directory.parent_id = current;
            directory.name = part;
            nodes_.emplace(directory_id, directory);
            parent_children->second.emplace(part, directory_id);
            children_.emplace(
                directory_id, std::unordered_map<std::string, std::uint64_t>{});
            current = directory_id;
        } else {
            current = child->second;
            if (nodes_.at(current).kind != NodeKind::Directory) {
                throw PolicyError("path component is not a directory: " + part);
            }
        }
    }

    const std::string& name = components.back();
    if (name == "." || name == "..") {
        throw PolicyError("invalid final path component: " + name);
    }
    auto& siblings = children_.at(current);
    if (siblings.find(name) != siblings.end()) {
        throw PolicyError("virtual path already exists: " + path);
    }

    const std::uint64_t id = next_id_++;
    Node created;
    created.id = id;
    created.kind = kind;
    created.parent_id = current;
    created.name = name;
    created.target = target;
    nodes_.emplace(id, created);
    siblings.emplace(name, id);
    children_.emplace(
        id, std::unordered_map<std::string, std::uint64_t>{});
    return id;
}

std::uint64_t VirtualFileSystem::resolveComponents(
    const std::vector<std::string>& components, bool follow_symlinks) const {
    std::vector<std::string> pending = components;
    std::uint64_t current = root_id_;
    int symlink_expansions = 0;

    for (std::size_t index = 0; index < pending.size(); ++index) {
        const std::string part = pending[index];
        if (part == ".") {
            continue;
        }
        if (part == "..") {
            current = nodes_.at(current).parent_id;
            continue;
        }

        const auto parent_children = children_.find(current);
        if (parent_children == children_.end()) {
            throw PolicyError("virtual directory is missing");
        }
        const auto child = parent_children->second.find(part);
        if (child == parent_children->second.end()) {
            throw PolicyError("virtual path component does not exist: " + part);
        }
        current = child->second;

        const Node& stored = nodes_.at(current);
        if (!follow_symlinks || stored.kind != NodeKind::Symlink) {
            continue;
        }
        if (++symlink_expansions > 40) {
            throw PolicyError("symbolic link expansion limit exceeded");
        }

        const std::vector<std::string> target_components = splitPath(stored.target);
        if (stored.target.empty() || stored.target[0] == '/') {
            current = root_id_;
        } else {
            current = stored.parent_id;
        }
        pending.insert(
            pending.begin() + static_cast<std::ptrdiff_t>(index + 1),
            target_components.begin(),
            target_components.end());
    }
    return current;
}

Domain::Domain(DomainConfig config)
    : config_(std::move(config)),
      abi_(config_.abi),
      name_(config_.name) {
    if (!isSupportedAbiVersion(abi_)) {
        throw PolicyError("unsupported Landlock ABI version: " + std::to_string(abi_));
    }
    const MaskCheck fs_check = checkFsMask(abi_, config_.handled_fs);
    const MaskCheck net_check = checkNetMask(abi_, config_.handled_net);
    if (!fs_check.valid) {
        throw PolicyError(
            "reserved filesystem access bits are not allowed: " +
            fsAccessNames(fs_check.reserved_bits));
    }
    if (!net_check.valid) {
        throw PolicyError(
            "reserved network access bits are not allowed: " +
            netAccessNames(net_check.reserved_bits));
    }
    handled_fs_ = fs_check.accepted;
    handled_net_ = net_check.accepted;
    unsupported_fs_ = fs_check.unsupported_by_abi;
    unsupported_net_ = net_check.unsupported_by_abi;
}

void Domain::addFsRule(
    const VirtualFileSystem& filesystem,
    std::uint64_t inode_id,
    std::uint64_t allowed_access,
    std::string label) {
    if (!filesystem.hasNode(inode_id)) {
        throw PolicyError("cannot add filesystem rule to unknown inode");
    }
    const MaskCheck check = checkFsMask(abi_, allowed_access);
    if (!check.valid) {
        throw PolicyError(
            "reserved filesystem access bits are not allowed: " +
            fsAccessNames(check.reserved_bits));
    }
    const std::uint64_t access = check.accepted;
    if (access == 0) {
        throw PolicyError("filesystem rule has no access supported by ABI " +
                          std::to_string(abi_));
    }
    if ((access & ~handled_fs_) != 0) {
        throw PolicyError(
            "filesystem rule grants access not handled by domain: " +
            fsAccessNames(access & ~handled_fs_));
    }

    FsRule rule;
    rule.id = next_fs_rule_id_++;
    rule.inode_id = inode_id;
    rule.allowed_access = access;
    rule.label = std::move(label);
    fs_rules_.push_back(std::move(rule));
}

void Domain::addTcpRule(
    std::uint64_t access, std::uint16_t port, std::string label) {
    const MaskCheck check = checkNetMask(abi_, access);
    if (!check.valid) {
        throw PolicyError(
            "reserved network access bits are not allowed: " +
            netAccessNames(check.reserved_bits));
    }
    const std::uint64_t accepted = check.accepted;
    if (accepted == 0) {
        throw PolicyError("network rule has no access supported by ABI " +
                          std::to_string(abi_));
    }
    if ((accepted & ~handled_net_) != 0) {
        throw PolicyError(
            "network rule grants access not handled by domain: " +
            netAccessNames(accepted & ~handled_net_));
    }

    NetRule rule;
    rule.id = next_net_rule_id_++;
    rule.access = accepted;
    rule.port = port;
    rule.label = std::move(label);
    net_rules_.push_back(std::move(rule));
}

std::uint64_t Domain::allowedFsAtInode(
    const VirtualFileSystem& filesystem, std::uint64_t inode_id) const {
    if (!filesystem.hasNode(inode_id)) {
        throw PolicyError("cannot evaluate unknown inode");
    }
    std::uint64_t allowed = 0;
    std::uint64_t current = inode_id;
    while (true) {
        for (const FsRule& rule : fs_rules_) {
            if (rule.inode_id == current) {
                allowed |= rule.allowed_access;
            }
        }
        const NodeInfo node = filesystem.node(current);
        if (node.parent_id == current) {
            break;
        }
        current = node.parent_id;
    }
    return allowed;
}

std::uint64_t Domain::allowedNetAtPort(std::uint16_t port) const {
    std::uint64_t allowed = 0;
    for (const NetRule& rule : net_rules_) {
        if (rule.port == port) {
            allowed |= rule.access;
        }
    }
    return allowed;
}

Domain& LandlockEngine::addDomain(DomainConfig config) {
    domains_.push_back(std::make_unique<Domain>(std::move(config)));
    return *domains_.back();
}

Domain& LandlockEngine::domain(std::size_t index) {
    if (index >= domains_.size()) {
        throw PolicyError("domain index out of range");
    }
    return *domains_[index];
}

const Domain& LandlockEngine::domain(std::size_t index) const {
    if (index >= domains_.size()) {
        throw PolicyError("domain index out of range");
    }
    return *domains_[index];
}

void LandlockEngine::addFsRule(
    std::size_t domain_index,
    const std::string& path,
    std::uint64_t allowed_access,
    std::string label) {
    const std::uint64_t inode_id = filesystem_.resolve(path, true);
    domain(domain_index).addFsRule(
        filesystem_, inode_id, allowed_access, std::move(label));
}

void LandlockEngine::addFsRuleInode(
    std::size_t domain_index,
    std::uint64_t inode_id,
    std::uint64_t allowed_access,
    std::string label) {
    domain(domain_index).addFsRule(
        filesystem_, inode_id, allowed_access, std::move(label));
}

void LandlockEngine::addTcpRule(
    std::size_t domain_index,
    std::uint64_t access,
    std::uint16_t port,
    std::string label) {
    domain(domain_index).addTcpRule(access, port, std::move(label));
}

PolicyDecision LandlockEngine::checkFsPath(
    const std::string& path, std::uint64_t requested_fs) const {
    std::uint64_t inode_id = 0;
    try {
        inode_id = filesystem_.resolve(path, true);
    } catch (const PolicyError& error) {
        return denyDecision("ENOENT", error.what());
    }
    PolicyDecision decision = checkFsInode(inode_id, requested_fs);
    decision.trace.push_back("canonical path: " + filesystem_.displayPath(inode_id));
    return decision;
}

PolicyDecision LandlockEngine::checkFsInode(
    std::uint64_t inode_id, std::uint64_t requested_fs) const {
    if (!filesystem_.hasNode(inode_id)) {
        return denyDecision("ENOENT", "unknown inode");
    }
    if ((requested_fs & ~kFsKnownMask) != 0) {
        return denyDecision(
            "EINVAL",
            "requested filesystem mask contains reserved bits: " +
                fsAccessNames(requested_fs & ~kFsKnownMask));
    }

    PolicyDecision decision;
    decision.allowed = true;
    decision.code = "OK";
    decision.managed = false;

    for (int bit_index = 0; bit_index < 16; ++bit_index) {
        const std::uint64_t access = std::uint64_t{1} << bit_index;
        if ((requested_fs & access) == 0) {
            continue;
        }

        bool handled_by_chain = false;
        for (std::size_t index = 0; index < domains_.size(); ++index) {
            const Domain& domain = *domains_[index];
            if ((domain.handledFs() & access) == 0) {
                continue;
            }
            handled_by_chain = true;
            decision.managed = true;
            const std::uint64_t granted =
                domain.allowedFsAtInode(filesystem_, inode_id);
            if ((granted & access) == 0) {
                return denyDecision(
                    "EACCES",
                    "domain " + std::to_string(index) + " (" + domain.name() +
                        ") does not allow fs." + fsAccessNames(access) +
                        " at inode " + std::to_string(inode_id),
                    index,
                    access);
            }
        }
        if (!handled_by_chain) {
            decision.trace.push_back(
                "fs." + fsAccessNames(access) +
                " is not handled by any domain; kernel would not restrict it");
        }
    }
    return decision;
}

PolicyDecision LandlockEngine::checkTcpBind(std::uint16_t port) const {
    return checkTcpPort(port, kNetBindTcp, "bind TCP");
}

PolicyDecision LandlockEngine::checkTcpConnect(std::uint16_t port) const {
    return checkTcpPort(port, kNetConnectTcp, "connect TCP");
}

PolicyDecision LandlockEngine::checkTcpPort(
    std::uint16_t port, std::uint64_t access, const std::string& operation) const {
    if ((access & ~kNetKnownMask) != 0) {
        return denyDecision("EINVAL", "invalid network access mask");
    }
    PolicyDecision decision;
    decision.allowed = true;
    decision.code = "OK";
    decision.managed = false;

    for (std::size_t index = 0; index < domains_.size(); ++index) {
        const Domain& domain = *domains_[index];
        if ((domain.handledNet() & access) == 0) {
            continue;
        }
        decision.managed = true;
        const std::uint64_t granted = domain.allowedNetAtPort(port);
        if ((granted & access) == 0) {
            return denyDecision(
                "EACCES",
                "domain " + std::to_string(index) + " (" + domain.name() +
                    ") does not allow " + operation + " port " +
                    std::to_string(port),
                index,
                access);
        }
    }
    return decision;
}

std::uint64_t LandlockEngine::chainInheritedMask(
    std::uint64_t inode_id, std::uint64_t comparison_mask) const {
    std::uint64_t effective = 0;
    for (int bit_index = 0; bit_index < 16; ++bit_index) {
        const std::uint64_t access = std::uint64_t{1} << bit_index;
        if ((comparison_mask & access) == 0) {
            continue;
        }
        bool handled = false;
        bool granted_by_all_handlers = true;
        for (const std::unique_ptr<Domain>& domain_pointer : domains_) {
            const Domain& domain = *domain_pointer;
            if ((domain.handledFs() & access) == 0) {
                continue;
            }
            handled = true;
            if ((domain.allowedFsAtInode(filesystem_, inode_id) & access) == 0) {
                granted_by_all_handlers = false;
            }
        }
        if (!handled || granted_by_all_handlers) {
            effective |= access;
        }
    }
    return effective;
}

PolicyDecision LandlockEngine::checkRename(
    const std::string& source_path, const std::string& destination_path) const {
    return checkReparent(source_path, destination_path, true);
}

PolicyDecision LandlockEngine::checkHardLink(
    const std::string& source_path, const std::string& link_path) const {
    return checkReparent(source_path, link_path, false);
}

PolicyDecision LandlockEngine::checkReparent(
    const std::string& source_path,
    const std::string& destination_path,
    bool is_rename) const {
    try {
        const ParentEntry source_entry = filesystem_.resolveParentEntry(source_path);
        if (!source_entry.entry_id.has_value()) {
            return denyDecision("ENOENT", "source path does not exist: " + source_path);
        }
        const ParentEntry destination_entry =
            filesystem_.resolveParentEntry(destination_path);
        if (!filesystem_.hasNode(destination_entry.parent_id)) {
            return denyDecision(
                "ENOENT", "destination parent does not exist: " + destination_path);
        }
        const NodeInfo source_node = filesystem_.node(*source_entry.entry_id);
        const NodeInfo destination_parent =
            filesystem_.node(destination_entry.parent_id);
        if (destination_parent.kind != NodeKind::Directory) {
            return denyDecision("ENOTDIR", "destination parent is not a directory");
        }

        const std::uint64_t remove_access = removeAccessForNodeKind(source_node.kind);
        const std::uint64_t make_access = makeAccessForNodeKind(source_node.kind);
        const bool crosses_parent =
            source_entry.parent_id != destination_entry.parent_id;
        std::size_t filesystem_domain_count = 0;

        for (std::size_t index = 0; index < domains_.size(); ++index) {
            const Domain& domain = *domains_[index];
            if (domain.handledFs() == 0) {
                continue;
            }
            ++filesystem_domain_count;

            const std::uint64_t source_parent_allowed =
                domain.allowedFsAtInode(filesystem_, source_entry.parent_id);
            const std::uint64_t destination_parent_allowed =
                domain.allowedFsAtInode(filesystem_, destination_entry.parent_id);

            if (is_rename && (source_parent_allowed & remove_access) == 0) {
                return denyDecision(
                    "EACCES",
                    "domain " + std::to_string(index) + " lacks source " +
                        fsAccessNames(remove_access) + " for rename",
                    index,
                    remove_access);
            }
            if ((destination_parent_allowed & make_access) == 0) {
                return denyDecision(
                    "EACCES",
                    "domain " + std::to_string(index) + " lacks destination " +
                        fsAccessNames(make_access) + " for " +
                        (is_rename ? "rename" : "hard-link"),
                    index,
                    make_access);
            }
            if (crosses_parent) {
                if ((source_parent_allowed & kFsRefer) == 0) {
                    return denyDecision(
                        "EXDEV",
                        "domain " + std::to_string(index) +
                            " lacks LANDLOCK_ACCESS_FS_REFER on source parent",
                        index,
                        kFsRefer);
                }
                if ((destination_parent_allowed & kFsRefer) == 0) {
                    return denyDecision(
                        "EXDEV",
                        "domain " + std::to_string(index) +
                            " lacks LANDLOCK_ACCESS_FS_REFER on destination parent",
                        index,
                        kFsRefer);
                }
            }
        }

        if (filesystem_domain_count == 0) {
            PolicyDecision unmanaged;
            unmanaged.allowed = true;
            unmanaged.code = "OK";
            unmanaged.managed = false;
            unmanaged.reason = "no filesystem domain handles this operation";
            return unmanaged;
        }

        if (!crosses_parent) {
            PolicyDecision allowed;
            allowed.allowed = true;
            allowed.code = "OK";
            allowed.managed = true;
            allowed.reason = "same parent directory; reparent REFER check not required";
            return allowed;
        }

        const std::uint64_t source_inherited = chainInheritedMask(
            *source_entry.entry_id, kFsKnownMask);
        const std::uint64_t destination_start =
            destination_entry.entry_id.value_or(destination_entry.parent_id);
        const std::uint64_t destination_inherited = chainInheritedMask(
            destination_start, kFsKnownMask);
        const std::uint64_t gained =
            destination_inherited & ~source_inherited &
            kFsKnownMask;

        if (gained != 0) {
            PolicyDecision denied;
            denied.allowed = false;
            denied.managed = true;
            denied.code = "EXDEV";
            denied.reason =
                "reparented path would gain inherited rights: " +
                fsAccessNames(gained);
            denied.source_inherited_fs = source_inherited;
            denied.destination_inherited_fs = destination_inherited;
            denied.extra_inherited_fs = gained;
            return denied;
        }

        PolicyDecision allowed;
        allowed.allowed = true;
        allowed.code = "OK";
        allowed.managed = true;
        allowed.reason = "cross-directory reparent satisfies REFER and inheritance subset";
        allowed.source_inherited_fs = source_inherited;
        allowed.destination_inherited_fs = destination_inherited;
        allowed.trace.push_back(
            "source inherited: " + fsAccessNames(source_inherited));
        allowed.trace.push_back(
            "destination inherited: " + fsAccessNames(destination_inherited));
        return allowed;
    } catch (const PolicyError& error) {
        return denyDecision("EINVAL", error.what());
    }
}

} // namespace landlock_sim
