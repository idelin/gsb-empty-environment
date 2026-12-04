#pragma once

#include "snapshot_scan/vfs.hpp"

#include <functional>
#include <map>
#include <memory>
#include <string>
#include <vector>

namespace ss {

class SimVfs;

constexpr DevId kSimMainDev = 1U;
constexpr DevId kSimProcDev = 2U;
constexpr DevId kSimSysfsDev = 3U;
constexpr DevId kSimBindDev = 4U;

enum class HookPoint : std::uint8_t {
    StatChild,
    OpenChildDir,
    ListChildren,
    ReadRegular
};

// Metadata overrides for simulated regular files / directories.
struct SimFileOptions {
    std::uint32_t mode = 0644U;
    std::uint32_t uid = 1000U;
    std::uint32_t gid = 1000U;
    std::int64_t mtime_seconds = 1700000000LL;
    std::uint32_t mtime_nanoseconds = 0U;
};

struct SimInode {
    DevId dev = kSimMainDev;
    InoId ino = 0;
    FileStat stat;
    std::vector<std::uint8_t> content; // regular files
    std::string target;               // symlinks
};

struct SimNode {
    int id = -1;
    std::string name;
    std::shared_ptr<SimInode> inode;
    std::map<std::string, std::shared_ptr<SimNode>> children;
    std::weak_ptr<SimNode> parent;

    bool isDirectoryNode() const;
    std::string logicalPath() const;
};

struct RaceHook {
    HookPoint point = HookPoint::OpenChildDir;
    // Exact root-relative child path that triggers the hook; empty = any.
    std::string path;
    bool one_shot = true;
    bool fired = false;
    std::function<void(SimVfs& vfs, const std::string& logical_path)> action;
};

// Deterministic in-memory VFS that models a POSIX tree with real shared-inode
// hard links, per-subtree device ids and scripted TOCTOU race injections.
// The scanner runs unchanged against this backend.
class SimVfs final : public IVfs {
public:
    SimVfs();

    // ---- tree construction DSL (returns *this for chaining) ----------------
    SimVfs& addDirectory(const std::string& rel_path, DevId dev = kSimMainDev,
                         std::uint32_t mode = 0755U);
    SimVfs& addFile(const std::string& rel_path, std::string content,
                    const SimFileOptions& options = {},
                    DevId dev = kSimMainDev);
    SimVfs& addSymlink(const std::string& rel_path, std::string target,
                       std::uint32_t mode = 0777U);
    // Create a new hard-link path sharing the inode of `existing_path`.
    SimVfs& addHardlink(const std::string& existing_path,
                        const std::string& new_path);
    // Convenience: a mount-like directory on a foreign device.
    SimVfs& addMount(const std::string& rel_path, DevId dev);

    // ---- mutation API used by differential tests and race scripts -----------
    bool removePath(const std::string& rel_path);
    bool removeRecursive(const std::string& rel_path);
    bool renamePath(const std::string& from_path, const std::string& to_path);
    // Swap a directory node for a symlink at the same path (TOCTOU hijack).
    bool replaceDirectoryWithSymlink(const std::string& dir_path,
                                     const std::string& target);
    bool replaceSymlinkTarget(const std::string& symlink_path,
                              const std::string& new_target);
    bool modifyContent(const std::string& path, std::string new_content,
                       std::int64_t mtime_seconds = 1700000100LL);
    bool chmodPath(const std::string& path, std::uint32_t mode);
    bool chownPath(const std::string& path, std::uint32_t uid,
                   std::uint32_t gid);
    bool touchMtime(const std::string& path, std::int64_t seconds,
                    std::uint32_t nanoseconds = 0U);

    // ---- race injection -----------------------------------------------------
    void addHook(HookPoint point, std::string path,
                 std::function<void(SimVfs&, const std::string&)> action,
                 bool one_shot = true);
    void clearHooks();
    std::size_t hookFireCount() const;

    // ---- inspection ---------------------------------------------------------
    std::shared_ptr<SimNode> rootNode() const { return root_; }
    std::shared_ptr<SimNode> findNode(const std::string& rel_path) const;
    std::string dumpTree() const;

    // ---- IVfs ---------------------------------------------------------------
    ScanStatus openRoot(std::string_view root_arg, DirHandle& out,
                        FileStat& root_stat, int& errno_out) override;
    void closeDir(DirHandle handle) override;
    ScanStatus statChild(DirHandle dir, std::string_view name,
                         FileStat& out, int& errno_out) override;
    ScanStatus openChildDir(DirHandle dir, std::string_view name,
                            DirHandle& out, FileStat& opened_stat,
                            int& errno_out) override;
    ScanStatus listChildren(DirHandle dir, std::vector<std::string>& names,
                            int& errno_out) override;
    ScanStatus readSymlink(DirHandle dir, std::string_view name,
                           std::string& target, int& errno_out) override;
    ScanStatus readRegularFile(DirHandle dir, std::string_view name,
                               std::vector<std::uint8_t>& content,
                               FileStat& opened_stat, int& errno_out) override;

private:
    std::shared_ptr<SimNode> makeNode(const std::string& name);
    std::shared_ptr<SimInode> makeInode(DevId dev, std::uint32_t mode);
    std::shared_ptr<SimNode> resolveParent(const std::string& rel_path,
                                           std::string& final_name) const;
    std::shared_ptr<SimNode> nodeForHandle(DirHandle handle) const;
    void fireHooks(HookPoint point, const std::string& child_logical_path);
    void refreshStat(SimInode& inode) const;

    std::shared_ptr<SimNode> root_;
    std::map<int, std::shared_ptr<SimNode>> nodes_by_id_;
    int next_node_id_ = 0;
    InoId next_ino_ = 1U;
    std::vector<RaceHook> hooks_;
    std::size_t hook_fires_ = 0;
};

} // namespace ss
