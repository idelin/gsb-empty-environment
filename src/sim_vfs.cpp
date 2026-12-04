#define _POSIX_C_SOURCE 200809L

#include "snapshot_scan/sim_vfs.hpp"

#include "snapshot_scan/paths.hpp"

#include <sys/stat.h>

#include <cerrno>
#include <sstream>
#include <utility>

namespace ss {

bool SimNode::isDirectoryNode() const {
    return inode != nullptr && S_ISDIR(inode->stat.mode);
}

std::string SimNode::logicalPath() const {
    std::vector<std::string> names;
    const SimNode* current = this;
    std::shared_ptr<SimNode> parent_node = parent.lock();
    while (parent_node) {
        names.push_back(current->name);
        current = parent_node.get();
        parent_node = current->parent.lock();
    }
    std::string result;
    for (auto it = names.rbegin(); it != names.rend(); ++it) {
        if (!result.empty()) {
            result.push_back('/');
        }
        result.append(*it);
    }
    return result;
}

SimVfs::SimVfs() {
    root_ = makeNode(std::string{});
    root_->inode = makeInode(kSimMainDev, static_cast<std::uint32_t>(S_IFDIR | 0755));
    root_->inode->stat.nlink = 2U;
}

std::shared_ptr<SimNode> SimVfs::makeNode(const std::string& name) {
    auto node = std::make_shared<SimNode>();
    node->id = next_node_id_++;
    node->name = name;
    nodes_by_id_.emplace(node->id, node);
    return node;
}

std::shared_ptr<SimInode> SimVfs::makeInode(DevId dev, std::uint32_t mode) {
    auto inode = std::make_shared<SimInode>();
    inode->dev = dev;
    inode->ino = next_ino_++;
    inode->stat.dev = dev;
    inode->stat.ino = inode->ino;
    inode->stat.mode = mode;
    inode->stat.nlink = 1U;
    inode->stat.uid = 1000U;
    inode->stat.gid = 1000U;
    inode->stat.mtime.seconds = 1700000000LL;
    inode->stat.mtime.nanoseconds = 0U;
    inode->stat.ctime.seconds = 1700000000LL;
    inode->stat.atime.seconds = 1700000000LL;
    return inode;
}

void SimVfs::refreshStat(SimInode& inode) const {
    if (S_ISREG(inode.stat.mode)) {
        inode.stat.size = static_cast<std::uint64_t>(inode.content.size());
    } else if (S_ISLNK(inode.stat.mode)) {
        inode.stat.size = static_cast<std::uint64_t>(inode.target.size());
    }
}

std::shared_ptr<SimNode> SimVfs::nodeForHandle(DirHandle handle) const {
    if (!handle.valid()) {
        return nullptr;
    }
    auto it = nodes_by_id_.find(handle.id);
    if (it == nodes_by_id_.end()) {
        return nullptr;
    }
    return it->second;
}

std::shared_ptr<SimNode> SimVfs::findNode(const std::string& rel_path) const {
    const PathParts parts = splitPath(rel_path);
    std::shared_ptr<SimNode> current = root_;
    for (const std::string& component : parts.components) {
        auto it = current->children.find(component);
        if (it == current->children.end()) {
            return nullptr;
        }
        current = it->second;
    }
    return current;
}

std::shared_ptr<SimNode> SimVfs::resolveParent(const std::string& rel_path,
                                                std::string& final_name) const {
    const PathParts parts = splitPath(rel_path);
    if (parts.components.empty()) {
        return nullptr;
    }
    final_name = parts.components.back();
    std::shared_ptr<SimNode> current = root_;
    for (std::size_t i = 0; i + 1U < parts.components.size(); ++i) {
        auto it = current->children.find(parts.components[i]);
        if (it == current->children.end()) {
            return nullptr;
        }
        current = it->second;
    }
    return current;
}

namespace {

void attachChild(const std::shared_ptr<SimNode>& parent,
                 const std::string& name,
                 const std::shared_ptr<SimNode>& child) {
    child->name = name;
    child->parent = parent;
    parent->children[name] = child;
}

} // namespace

SimVfs& SimVfs::addDirectory(const std::string& rel_path, DevId dev,
                            std::uint32_t mode) {
    const PathParts parts = splitPath(rel_path);
    std::shared_ptr<SimNode> current = root_;
    for (const std::string& component : parts.components) {
        auto it = current->children.find(component);
        if (it != current->children.end()) {
            current = it->second;
            continue;
        }
        auto node = makeNode(component);
        node->inode = makeInode(dev, static_cast<std::uint32_t>(S_IFDIR) |
                                          (mode & 07777U));
        node->inode->stat.nlink = 2U;
        attachChild(current, component, node);
        current->inode->stat.nlink += 1U; // one more subdirectory link
        current = node;
    }
    return *this;
}

SimVfs& SimVfs::addFile(const std::string& rel_path, std::string content,
                        const SimFileOptions& options, DevId dev) {
    const PathParts parts = splitPath(rel_path);
    if (parts.components.empty()) {
        return *this;
    }
    std::shared_ptr<SimNode> parent = root_;
    for (std::size_t i = 0; i + 1U < parts.components.size(); ++i) {
        const std::string& component = parts.components[i];
        auto it = parent->children.find(component);
        if (it == parent->children.end()) {
            auto dir_node = makeNode(component);
            dir_node->inode = makeInode(
                dev, static_cast<std::uint32_t>(S_IFDIR) | 0755U);
            dir_node->inode->stat.nlink = 2U;
            attachChild(parent, component, dir_node);
            parent->inode->stat.nlink += 1U;
            parent = dir_node;
        } else {
            parent = it->second;
        }
    }

    const std::string& final_name = parts.components.back();
    auto node = makeNode(final_name);
    node->inode = makeInode(
        dev, static_cast<std::uint32_t>(S_IFREG) | (options.mode & 07777U));
    node->inode->stat.uid = options.uid;
    node->inode->stat.gid = options.gid;
    node->inode->stat.mtime.seconds = options.mtime_seconds;
    node->inode->stat.mtime.nanoseconds = options.mtime_nanoseconds;
    node->inode->stat.ctime.seconds = options.mtime_seconds;
    node->inode->stat.atime.seconds = options.mtime_seconds;
    node->inode->content.assign(content.begin(), content.end());
    refreshStat(*node->inode);
    attachChild(parent, final_name, node);
    return *this;
}

SimVfs& SimVfs::addSymlink(const std::string& rel_path, std::string target,
                           std::uint32_t mode) {
    const PathParts parts = splitPath(rel_path);
    if (parts.components.empty()) {
        return *this;
    }
    std::string final_name;
    std::shared_ptr<SimNode> parent = resolveParent(rel_path, final_name);
    if (parent == nullptr) {
        addDirectory(rel_path.substr(0, rel_path.find_last_of('/')), kSimMainDev);
        parent = resolveParent(rel_path, final_name);
    }
    if (parent == nullptr) {
        return *this;
    }
    auto node = makeNode(final_name);
    node->inode = makeInode(kSimMainDev,
                            static_cast<std::uint32_t>(S_IFLNK) |
                                (mode & 07777U));
    node->inode->target = std::move(target);
    refreshStat(*node->inode);
    attachChild(parent, final_name, node);
    return *this;
}

SimVfs& SimVfs::addHardlink(const std::string& existing_path,
                            const std::string& new_path) {
    std::shared_ptr<SimNode> original = findNode(existing_path);
    if (original == nullptr || original->inode == nullptr ||
        !S_ISREG(original->inode->stat.mode)) {
        return *this;
    }
    const PathParts parts = splitPath(new_path);
    if (parts.components.empty()) {
        return *this;
    }
    std::shared_ptr<SimNode> parent = root_;
    for (std::size_t i = 0; i + 1U < parts.components.size(); ++i) {
        const std::string& component = parts.components[i];
        auto it = parent->children.find(component);
        if (it == parent->children.end()) {
            auto dir_node = makeNode(component);
            dir_node->inode = makeInode(original->inode->dev,
                                         static_cast<std::uint32_t>(S_IFDIR) |
                                             0755U);
            dir_node->inode->stat.nlink = 2U;
            attachChild(parent, component, dir_node);
            parent->inode->stat.nlink += 1U;
            parent = dir_node;
        } else {
            parent = it->second;
        }
    }
    auto node = makeNode(parts.components.back());
    node->inode = original->inode; // shared (dev, ino) identity
    original->inode->stat.nlink += 1U;
    attachChild(parent, parts.components.back(), node);
    return *this;
}

SimVfs& SimVfs::addMount(const std::string& rel_path, DevId dev) {
    return addDirectory(rel_path, dev, 0755U);
}

bool SimVfs::removePath(const std::string& rel_path) {
    std::string final_name;
    std::shared_ptr<SimNode> parent = resolveParent(rel_path, final_name);
    if (parent == nullptr) {
        return false;
    }
    auto it = parent->children.find(final_name);
    if (it == parent->children.end()) {
        return false;
    }
    std::shared_ptr<SimNode> node = it->second;
    if (node->isDirectoryNode()) {
        if (parent->inode != nullptr && parent->inode->stat.nlink > 2U) {
            parent->inode->stat.nlink -= 1U;
        }
    } else if (node->inode != nullptr && node->inode->stat.nlink > 0U) {
        node->inode->stat.nlink -= 1U;
    }
    parent->children.erase(it);
    return true;
}

namespace {

void eraseRecursive(const std::shared_ptr<SimNode>& node,
                    const std::shared_ptr<SimNode>& parent) {
    std::vector<std::string> child_names;
    child_names.reserve(node->children.size());
    for (const auto& [name, child] : node->children) {
        child_names.push_back(name);
    }
    for (const std::string& name : child_names) {
        eraseRecursive(node->children.at(name), node);
    }
    if (parent != nullptr) {
        auto it = parent->children.find(node->name);
        if (it != parent->children.end()) {
            parent->children.erase(it);
        }
        if (node->isDirectoryNode() && parent->inode != nullptr &&
            parent->inode->stat.nlink > 2U) {
            parent->inode->stat.nlink -= 1U;
        }
    }
}

} // namespace

bool SimVfs::removeRecursive(const std::string& rel_path) {
    std::shared_ptr<SimNode> node = findNode(rel_path);
    if (node == nullptr) {
        return false;
    }
    std::shared_ptr<SimNode> parent = node->parent.lock();
    eraseRecursive(node, parent);
    return true;
}

bool SimVfs::renamePath(const std::string& from_path, const std::string& to_path) {
    std::string from_name;
    std::shared_ptr<SimNode> old_parent = resolveParent(from_path, from_name);
    if (old_parent == nullptr) {
        return false;
    }
    auto from_it = old_parent->children.find(from_name);
    if (from_it == old_parent->children.end()) {
        return false;
    }
    std::shared_ptr<SimNode> node = from_it->second;

    std::string to_name;
    std::shared_ptr<SimNode> new_parent = resolveParent(to_path, to_name);
    if (new_parent == nullptr ||
        new_parent->children.find(to_name) != new_parent->children.end()) {
        return false;
    }

    const bool moving_directory = node->isDirectoryNode();
    old_parent->children.erase(from_it);
    if (moving_directory && old_parent->inode != nullptr &&
        old_parent->inode->stat.nlink > 2U) {
        old_parent->inode->stat.nlink -= 1U;
    }
    attachChild(new_parent, to_name, node);
    if (moving_directory && new_parent->inode != nullptr) {
        new_parent->inode->stat.nlink += 1U;
    }
    return true;
}

bool SimVfs::replaceDirectoryWithSymlink(const std::string& dir_path,
                                         const std::string& target) {
    std::string final_name;
    std::shared_ptr<SimNode> parent = resolveParent(dir_path, final_name);
    if (parent == nullptr) {
        return false;
    }
    auto it = parent->children.find(final_name);
    if (it == parent->children.end() || !it->second->isDirectoryNode()) {
        return false;
    }
    parent->children.erase(it);
    if (parent->inode != nullptr && parent->inode->stat.nlink > 2U) {
        parent->inode->stat.nlink -= 1U;
    }
    auto link_node = makeNode(final_name);
    link_node->inode = makeInode(parent->inode != nullptr ? parent->inode->dev
                                                            : kSimMainDev,
                                  static_cast<std::uint32_t>(S_IFLNK) | 0777U);
    link_node->inode->target = target;
    refreshStat(*link_node->inode);
    attachChild(parent, final_name, link_node);
    return true;
}

bool SimVfs::replaceSymlinkTarget(const std::string& symlink_path,
                                  const std::string& new_target) {
    std::shared_ptr<SimNode> node = findNode(symlink_path);
    if (node == nullptr || node->inode == nullptr ||
        !S_ISLNK(node->inode->stat.mode)) {
        return false;
    }
    node->inode->target = new_target;
    refreshStat(*node->inode);
    return true;
}

bool SimVfs::modifyContent(const std::string& path, std::string new_content,
                           std::int64_t mtime_seconds) {
    std::shared_ptr<SimNode> node = findNode(path);
    if (node == nullptr || node->inode == nullptr ||
        !S_ISREG(node->inode->stat.mode)) {
        return false;
    }
    node->inode->content.assign(new_content.begin(), new_content.end());
    node->inode->stat.mtime.seconds = mtime_seconds;
    node->inode->stat.ctime.seconds = mtime_seconds;
    refreshStat(*node->inode);
    return true;
}

bool SimVfs::chmodPath(const std::string& path, std::uint32_t mode) {
    std::shared_ptr<SimNode> node = findNode(path);
    if (node == nullptr || node->inode == nullptr) {
        return false;
    }
    node->inode->stat.mode =
        (node->inode->stat.mode & static_cast<std::uint32_t>(S_IFMT)) |
        (mode & 07777U);
    node->inode->stat.ctime.seconds += 1;
    return true;
}

bool SimVfs::chownPath(const std::string& path, std::uint32_t uid,
                       std::uint32_t gid) {
    std::shared_ptr<SimNode> node = findNode(path);
    if (node == nullptr || node->inode == nullptr) {
        return false;
    }
    node->inode->stat.uid = uid;
    node->inode->stat.gid = gid;
    node->inode->stat.ctime.seconds += 1;
    return true;
}

bool SimVfs::touchMtime(const std::string& path, std::int64_t seconds,
                        std::uint32_t nanoseconds) {
    std::shared_ptr<SimNode> node = findNode(path);
    if (node == nullptr || node->inode == nullptr) {
        return false;
    }
    node->inode->stat.mtime.seconds = seconds;
    node->inode->stat.mtime.nanoseconds = nanoseconds;
    return true;
}

void SimVfs::addHook(HookPoint point, std::string path,
                     std::function<void(SimVfs&, const std::string&)> action,
                     bool one_shot) {
    RaceHook hook;
    hook.point = point;
    hook.path = std::move(path);
    hook.one_shot = one_shot;
    hook.action = std::move(action);
    hooks_.push_back(std::move(hook));
}

void SimVfs::clearHooks() { hooks_.clear(); }

std::size_t SimVfs::hookFireCount() const { return hook_fires_; }

void SimVfs::fireHooks(HookPoint point, const std::string& child_logical_path) {
    for (RaceHook& hook : hooks_) {
        if (hook.point != point) {
            continue;
        }
        if (!hook.path.empty() && hook.path != child_logical_path) {
            continue;
        }
        if (hook.one_shot && hook.fired) {
            continue;
        }
        hook.fired = true;
        ++hook_fires_;
        if (hook.action) {
            hook.action(*this, child_logical_path);
        }
    }
}

std::string SimVfs::dumpTree() const {
    std::ostringstream out;
    std::function<void(const SimNode&, std::size_t)> walk =
        [&](const SimNode& node, std::size_t depth) {
            for (std::size_t i = 0; i < depth; ++i) {
                out << "  ";
            }
            out << (node.name.empty() ? "<root>" : node.name) << " [dev="
                << (node.inode ? node.inode->dev : 0U) << ",ino="
                << (node.inode ? node.inode->ino : 0U) << ",nlink="
                << (node.inode ? node.inode->stat.nlink : 0U) << "]";
            if (node.inode && S_ISLNK(node.inode->stat.mode)) {
                out << " -> " << node.inode->target;
            }
            out << '\n';
            for (const auto& [name, child] : node.children) {
                (void)name;
                walk(*child, depth + 1U);
            }
        };
    walk(*root_, 0U);
    return out.str();
}

ScanStatus SimVfs::openRoot(std::string_view /*root_arg*/, DirHandle& out,
                            FileStat& root_stat, int& errno_out) {
    out.id = root_->id;
    root_stat = root_->inode->stat;
    errno_out = 0;
    return ScanStatus::Ok;
}

void SimVfs::closeDir(DirHandle /*handle*/) {
    // Nodes are owned by the tree / id map; handles are plain ids.
}

ScanStatus SimVfs::statChild(DirHandle dir, std::string_view name,
                               FileStat& out, int& errno_out) {
    std::shared_ptr<SimNode> directory = nodeForHandle(dir);
    if (directory == nullptr) {
        errno_out = EBADF;
        return ScanStatus::InvalidArgument;
    }
    const std::string child_logical =
        joinPath(directory->logicalPath(), std::string(name));
    fireHooks(HookPoint::StatChild, child_logical);
    auto it = directory->children.find(std::string(name));
    if (it == directory->children.end()) {
        errno_out = ENOENT;
        return ScanStatus::NotFound;
    }
    out = it->second->inode->stat;
    errno_out = 0;
    return ScanStatus::Ok;
}

ScanStatus SimVfs::openChildDir(DirHandle dir, std::string_view name,
                                DirHandle& out, FileStat& opened_stat,
                                int& errno_out) {
    std::shared_ptr<SimNode> directory = nodeForHandle(dir);
    if (directory == nullptr) {
        errno_out = EBADF;
        return ScanStatus::InvalidArgument;
    }
    const std::string child_logical =
        joinPath(directory->logicalPath(), std::string(name));
    fireHooks(HookPoint::OpenChildDir, child_logical);
    auto it = directory->children.find(std::string(name));
    if (it == directory->children.end()) {
        errno_out = ENOENT;
        out = DirHandle::invalid();
        return ScanStatus::NotFound;
    }
    const std::shared_ptr<SimNode> child = it->second;
    if (child->inode != nullptr && S_ISLNK(child->inode->stat.mode)) {
        errno_out = ELOOP;
        out = DirHandle::invalid();
        return ScanStatus::SymlinkLoop;
    }
    if (!child->isDirectoryNode()) {
        errno_out = ENOTDIR;
        out = DirHandle::invalid();
        return ScanStatus::NotDirectory;
    }
    out.id = child->id;
    opened_stat = child->inode->stat;
    errno_out = 0;
    return ScanStatus::Ok;
}

ScanStatus SimVfs::listChildren(DirHandle dir,
                                std::vector<std::string>& names,
                                int& errno_out) {
    std::shared_ptr<SimNode> directory = nodeForHandle(dir);
    if (directory == nullptr) {
        errno_out = EBADF;
        return ScanStatus::InvalidArgument;
    }
    fireHooks(HookPoint::ListChildren, directory->logicalPath());
    names.clear();
    names.reserve(directory->children.size());
    for (const auto& [name, child] : directory->children) {
        (void)child;
        names.push_back(name);
    }
    errno_out = 0;
    return ScanStatus::Ok;
}

ScanStatus SimVfs::readSymlink(DirHandle dir, std::string_view name,
                               std::string& target, int& errno_out) {
    std::shared_ptr<SimNode> directory = nodeForHandle(dir);
    if (directory == nullptr) {
        errno_out = EBADF;
        return ScanStatus::InvalidArgument;
    }
    auto it = directory->children.find(std::string(name));
    if (it == directory->children.end()) {
        errno_out = ENOENT;
        return ScanStatus::NotFound;
    }
    if (it->second->inode == nullptr || !S_ISLNK(it->second->inode->stat.mode)) {
        errno_out = EINVAL;
        return ScanStatus::InvalidArgument;
    }
    target = it->second->inode->target;
    errno_out = 0;
    return ScanStatus::Ok;
}

ScanStatus SimVfs::readRegularFile(DirHandle dir, std::string_view name,
                                   std::vector<std::uint8_t>& content,
                                   FileStat& opened_stat, int& errno_out) {
    std::shared_ptr<SimNode> directory = nodeForHandle(dir);
    if (directory == nullptr) {
        errno_out = EBADF;
        return ScanStatus::InvalidArgument;
    }
    const std::string child_logical =
        joinPath(directory->logicalPath(), std::string(name));
    fireHooks(HookPoint::ReadRegular, child_logical);
    auto it = directory->children.find(std::string(name));
    if (it == directory->children.end()) {
        errno_out = ENOENT;
        return ScanStatus::NotFound;
    }
    const std::shared_ptr<SimNode> node = it->second;
    if (node->inode != nullptr && S_ISLNK(node->inode->stat.mode)) {
        errno_out = ELOOP;
        return ScanStatus::SymlinkLoop;
    }
    if (node->inode == nullptr || !S_ISREG(node->inode->stat.mode)) {
        errno_out = EISDIR;
        return ScanStatus::NotDirectory;
    }
    content = node->inode->content;
    opened_stat = node->inode->stat;
    errno_out = 0;
    return ScanStatus::Ok;
}

} // namespace ss
