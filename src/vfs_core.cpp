#include "fusefs/vfs_core.hpp"

#include <algorithm>
#include <cerrno>
#include <string>
#include <utility>
#include <vector>

namespace fusefs {

const char* fusefs_version() noexcept {
    return "1.0.0";
}

VfsCore::VfsCore() : VfsCore(nullptr, nullptr) {}

VfsCore::VfsCore(ReclaimCallback cb, void* user_data)
    : next_ino_(ROOT_INODE + 1),
      next_fh_(1),
      reclaim_cb_(cb),
      reclaim_user_data_(user_data) {
    init_root();
}

void VfsCore::init_root() {
    detail::Inode root;
    root.ino = ROOT_INODE;
    root.type = FileType::Directory;
    root.nlink = 2;
    root.lookup_cnt = 1;
    root.open_fh_cnt = 0;
    root.parent = ROOT_INODE;
    inodes_.emplace(ROOT_INODE, std::move(root));
}

void VfsCore::validate_name(const std::string& name) const {
    if (name.empty() || name == "." || name == ".." ||
        name.find('/') != std::string::npos) {
        throw FsError(EINVAL);
    }
}

detail::Inode& VfsCore::require_inode(uint64_t ino) {
    auto it = inodes_.find(ino);
    if (it == inodes_.end()) {
        throw FsError(ENOENT);
    }
    return it->second;
}

const detail::Inode& VfsCore::require_inode(uint64_t ino) const {
    auto it = inodes_.find(ino);
    if (it == inodes_.end()) {
        throw FsError(ENOENT);
    }
    return it->second;
}

detail::Inode& VfsCore::require_dir(uint64_t dir) {
    detail::Inode& node = require_inode(dir);
    if (node.type != FileType::Directory) {
        throw FsError(ENOTDIR);
    }
    return node;
}

const detail::Inode& VfsCore::require_dir(uint64_t dir) const {
    const detail::Inode& node = require_inode(dir);
    if (node.type != FileType::Directory) {
        throw FsError(ENOTDIR);
    }
    return node;
}

uint64_t VfsCore::allocate_inode(FileType type, uint64_t parent) {
    const uint64_t ino = next_ino_++;
    detail::Inode node;
    node.ino = ino;
    node.type = type;
    node.nlink = (type == FileType::Directory) ? 2U : 1U;
    node.lookup_cnt = 1;
    node.open_fh_cnt = 0;
    node.parent = parent;
    inodes_.emplace(ino, std::move(node));
    return ino;
}

uint64_t VfsCore::create_file(uint64_t dir, const std::string& name) {
    validate_name(name);
    detail::Inode& parent = require_dir(dir);
    if (parent.children.find(name) != parent.children.end()) {
        throw FsError(EEXIST);
    }
    const uint64_t ino = allocate_inode(FileType::Regular, dir);
    parent.children.emplace(name, ino);
    return ino;
}

uint64_t VfsCore::mkdir(uint64_t dir, const std::string& name) {
    validate_name(name);
    detail::Inode& parent = require_dir(dir);
    if (parent.children.find(name) != parent.children.end()) {
        throw FsError(EEXIST);
    }
    const uint64_t ino = allocate_inode(FileType::Directory, dir);
    parent.children.emplace(name, ino);
    ++parent.nlink;
    return ino;
}

uint64_t VfsCore::symlink(uint64_t dir, const std::string& name,
                          const std::string& target) {
    validate_name(name);
    detail::Inode& parent = require_dir(dir);
    if (parent.children.find(name) != parent.children.end()) {
        throw FsError(EEXIST);
    }
    const uint64_t ino = allocate_inode(FileType::Symlink, dir);
    inodes_.at(ino).symlink_target = target;
    parent.children.emplace(name, ino);
    return ino;
}

uint64_t VfsCore::link(uint64_t dir, const std::string& name,
                       uint64_t target_ino) {
    validate_name(name);
    detail::Inode& parent = require_dir(dir);
    if (parent.children.find(name) != parent.children.end()) {
        throw FsError(EEXIST);
    }
    detail::Inode& target = require_inode(target_ino);
    if (target.type == FileType::Directory) {
        throw FsError(EPERM);
    }
    ++target.nlink;
    ++target.lookup_cnt;
    parent.children.emplace(name, target_ino);
    return target_ino;
}

uint64_t VfsCore::lookup(uint64_t dir, const std::string& name) {
    validate_name(name);
    const detail::Inode& parent = require_dir(dir);
    auto child_it = parent.children.find(name);
    if (child_it == parent.children.end()) {
        throw FsError(ENOENT);
    }
    detail::Inode& child = require_inode(child_it->second);
    ++child.lookup_cnt;
    return child.ino;
}

void VfsCore::unlink(uint64_t dir, const std::string& name) {
    validate_name(name);
    detail::Inode& parent = require_dir(dir);
    auto child_it = parent.children.find(name);
    if (child_it == parent.children.end()) {
        throw FsError(ENOENT);
    }
    const uint64_t ino = child_it->second;
    detail::Inode& child = require_inode(ino);
    if (child.type == FileType::Directory) {
        throw FsError(EISDIR);
    }
    parent.children.erase(child_it);
    --child.nlink;
    maybe_reclaim(ino);
}

void VfsCore::rmdir(uint64_t dir, const std::string& name) {
    validate_name(name);
    detail::Inode& parent = require_dir(dir);
    auto child_it = parent.children.find(name);
    if (child_it == parent.children.end()) {
        throw FsError(ENOENT);
    }
    const uint64_t ino = child_it->second;
    detail::Inode& child = require_inode(ino);
    if (child.type != FileType::Directory) {
        throw FsError(ENOTDIR);
    }
    if (ino == ROOT_INODE) {
        throw FsError(EBUSY);
    }
    if (!child.children.empty()) {
        throw FsError(ENOTEMPTY);
    }
    parent.children.erase(child_it);
    --parent.nlink;
    child.nlink -= 2;  // Parent dentry and "." self link both disappear.
    maybe_reclaim(ino);
}

void VfsCore::maybe_reclaim(uint64_t ino) {
    auto it = inodes_.find(ino);
    if (it == inodes_.end()) {
        return;
    }
    detail::Inode& node = it->second;
    if (node.nlink != 0 || node.lookup_cnt != 0 || node.open_fh_cnt != 0) {
        return;
    }
    const ReclaimCallback cb = reclaim_cb_;
    void* const user_data = reclaim_user_data_;
    const FileType type = node.type;
    inodes_.erase(it);
    if (cb != nullptr) {
        cb(ino, type, user_data);
    }
}

void VfsCore::forget(uint64_t ino, uint64_t nlookup) {
    detail::Inode& node = require_inode(ino);
    if (nlookup > node.lookup_cnt) {
        throw FsError(EINVAL);
    }
    node.lookup_cnt -= nlookup;
    maybe_reclaim(ino);
}

void VfsCore::batch_forget(const std::vector<ForgetRequest>& requests) {
    for (const ForgetRequest& req : requests) {
        auto it = inodes_.find(req.ino);
        if (it == inodes_.end()) {
            throw FsError(ENOENT);
        }
        if (req.nlookup > it->second.lookup_cnt) {
            throw FsError(EINVAL);
        }
    }
    std::vector<uint64_t> candidates;
    candidates.reserve(requests.size());
    for (const ForgetRequest& req : requests) {
        detail::Inode& node = inodes_.at(req.ino);
        node.lookup_cnt -= req.nlookup;
        candidates.push_back(req.ino);
    }
    for (const uint64_t ino : candidates) {
        maybe_reclaim(ino);
    }
}

uint64_t VfsCore::open(uint64_t ino) {
    detail::Inode& node = require_inode(ino);
    const uint64_t fh = next_fh_++;
    handles_.emplace(fh, ino);
    ++node.open_fh_cnt;
    return fh;
}

void VfsCore::release(uint64_t fh) {
    auto handle_it = handles_.find(fh);
    if (handle_it == handles_.end()) {
        throw FsError(EBADF);
    }
    const uint64_t ino = handle_it->second;
    handles_.erase(handle_it);
    detail::Inode& node = require_inode(ino);
    --node.open_fh_cnt;
    maybe_reclaim(ino);
}

std::string VfsCore::read(uint64_t fh) {
    auto handle_it = handles_.find(fh);
    if (handle_it == handles_.end()) {
        throw FsError(EBADF);
    }
    return require_inode(handle_it->second).data;
}

void VfsCore::write(uint64_t fh, const std::string& data, bool append) {
    auto handle_it = handles_.find(fh);
    if (handle_it == handles_.end()) {
        throw FsError(EBADF);
    }
    detail::Inode& node = require_inode(handle_it->second);
    if (node.type != FileType::Regular) {
        throw FsError(EISDIR);
    }
    if (append) {
        node.data += data;
    } else {
        node.data = data;
    }
}

std::string VfsCore::readlink(uint64_t ino) const {
    const detail::Inode& node = require_inode(ino);
    if (node.type != FileType::Symlink) {
        throw FsError(EINVAL);
    }
    return node.symlink_target;
}

void VfsCore::validate_rename_flags(unsigned int flags) const {
    const unsigned int known = RENAME_FLAG_NOREPLACE | RENAME_FLAG_EXCHANGE;
    if ((flags & ~known) != 0U) {
        throw FsError(EINVAL);
    }
    if ((flags & RENAME_FLAG_NOREPLACE) != 0U &&
        (flags & RENAME_FLAG_EXCHANGE) != 0U) {
        throw FsError(EINVAL);
    }
}

bool VfsCore::is_self_or_descendant(uint64_t ancestor,
                                    uint64_t candidate) const {
    uint64_t cur = candidate;
    while (true) {
        if (cur == ancestor) {
            return true;
        }
        const detail::Inode& node = require_inode(cur);
        if (cur == node.parent) {
            return false;
        }
        cur = node.parent;
    }
}

void VfsCore::rename(uint64_t old_dir, const std::string& old_name,
                     uint64_t new_dir, const std::string& new_name,
                     unsigned int flags) {
    validate_rename_flags(flags);
    validate_name(old_name);
    validate_name(new_name);

    const bool exchange = (flags & RENAME_FLAG_EXCHANGE) != 0U;
    const bool noreplace = (flags & RENAME_FLAG_NOREPLACE) != 0U;

    detail::Inode& old_parent = require_dir(old_dir);
    detail::Inode& new_parent = require_dir(new_dir);

    auto src_it = old_parent.children.find(old_name);
    if (src_it == old_parent.children.end()) {
        throw FsError(ENOENT);
    }
    const uint64_t src_ino = src_it->second;
    detail::Inode& src = require_inode(src_ino);

    auto dst_it = new_parent.children.find(new_name);
    const bool target_exists = dst_it != new_parent.children.end();

    if (noreplace && target_exists) {
        throw FsError(EEXIST);
    }
    if (exchange && !target_exists) {
        throw FsError(ENOENT);
    }

    uint64_t dst_ino = 0;
    detail::Inode* dst = nullptr;
    if (target_exists) {
        dst_ino = dst_it->second;
        dst = &require_inode(dst_ino);
    }

    // Renaming a hard link onto another dentry of the same inode is a
    // successful no-op (POSIX). RENAME_FLAG_NOREPLACE already handled the existing
    // target above, so reaching here means flags == 0 or EXCHANGE.
    if (target_exists && dst_ino == src_ino) {
        return;
    }

    // ---------------- Validation phase: no mutation below may fail --------
    if (exchange) {
        if (src.type != dst->type) {
            // Directories and non-directories cannot be swapped.
            throw (src.type == FileType::Directory) ? FsError(ENOTDIR)
                                                     : FsError(EISDIR);
        }
        if (src.type == FileType::Directory &&
            (is_self_or_descendant(src_ino, dst_ino) ||
             is_self_or_descendant(dst_ino, src_ino))) {
            throw FsError(EINVAL);
        }
    } else {
        if (target_exists) {
            if (src.type == FileType::Directory) {
                if (dst->type != FileType::Directory) {
                    throw FsError(ENOTDIR);
                }
                if (!dst->children.empty()) {
                    throw FsError(ENOTEMPTY);
                }
            } else if (dst->type == FileType::Directory) {
                throw FsError(EISDIR);
            }
        }
        if (src.type == FileType::Directory &&
            is_self_or_descendant(src_ino, new_dir)) {
            throw FsError(EINVAL);
        }
    }

    // ---------------- Mutation phase (cannot throw) ----------------------
    if (exchange) {
        // Swap the two dentry values in place; nlink counts never change
        // because neither inode gains nor loses a name. Within one map the
        // two keys always differ, so in-place writes cannot collide.
        old_parent.children.at(old_name) = dst_ino;
        new_parent.children.at(new_name) = src_ino;
        if (src.type == FileType::Directory) {
            const uint64_t src_parent = src.parent;
            src.parent = dst->parent;
            dst->parent = src_parent;
        }
        return;
    }

    const bool moving_directory = src.type == FileType::Directory;
    const bool cross_directory = old_dir != new_dir;

    // Settle the overwritten victim before touching the source, so the two
    // parent-directory nlink adjustments never cancel each other out.
    if (target_exists) {
        new_parent.children.erase(dst_it);
        detail::Inode& victim = inodes_.at(dst_ino);
        if (victim.type == FileType::Directory) {
            // The replaced empty directory loses both its parent entry and
            // its "." self link; the container loses the child's ".." link.
            --new_parent.nlink;
            victim.nlink -= 2;
        } else {
            --victim.nlink;
        }
        maybe_reclaim(dst_ino);
    }

    old_parent.children.erase(src_it);
    new_parent.children.emplace(new_name, src_ino);

    if (moving_directory) {
        src.parent = new_dir;
        if (cross_directory) {
            --old_parent.nlink;
            ++new_parent.nlink;
        }
    }
}

InodeInfo VfsCore::stat(uint64_t ino) const {
    const detail::Inode& node = require_inode(ino);
    InodeInfo info;
    info.ino = node.ino;
    info.type = node.type;
    info.nlink = node.nlink;
    info.lookup_cnt = node.lookup_cnt;
    info.open_fh_cnt = node.open_fh_cnt;
    info.size = static_cast<uint64_t>(node.data.size());
    info.parent = node.parent;
    info.target = node.symlink_target;
    return info;
}

std::vector<DirEntry> VfsCore::readdir(uint64_t dir) const {
    const detail::Inode& parent = require_dir(dir);
    std::vector<DirEntry> entries;
    entries.reserve(parent.children.size());
    for (const auto& kv : parent.children) {
        const detail::Inode& child = require_inode(kv.second);
        DirEntry entry;
        entry.name = kv.first;
        entry.ino = child.ino;
        entry.type = child.type;
        entries.push_back(std::move(entry));
    }
    return entries;
}

bool VfsCore::exists(uint64_t ino) const {
    return inodes_.find(ino) != inodes_.end();
}

std::vector<uint64_t> VfsCore::inode_ids() const {
    std::vector<uint64_t> ids;
    ids.reserve(inodes_.size());
    for (const auto& kv : inodes_) {
        ids.push_back(kv.first);
    }
    std::sort(ids.begin(), ids.end());
    return ids;
}

}  // namespace fusefs
