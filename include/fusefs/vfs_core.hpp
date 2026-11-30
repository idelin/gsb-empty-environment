#ifndef FUSEFS_VFS_CORE_HPP
#define FUSEFS_VFS_CORE_HPP

#include <cstddef>
#include <cstdint>
#include <map>
#include <string>
#include <system_error>
#include <vector>

namespace fusefs {

inline constexpr uint64_t ROOT_INODE = 1;

enum class FileType : unsigned char {
    Regular,
    Directory,
    Symlink,
};

// Rename flags. The numeric values deliberately mirror the kernel UAPI so the
// layer can be wired directly to a real FUSE daemon.
inline constexpr unsigned int RENAME_FLAG_NOREPLACE = (1U << 0);
inline constexpr unsigned int RENAME_FLAG_EXCHANGE = (1U << 1);

// Thrown by every mutating/querying operation. ::code() carries a POSIX errno
// value (EEXIST, ENOENT, ENOTEMPTY, EINVAL, ...).
class FsError : public std::system_error {
public:
    explicit FsError(int errno_value)
        : std::system_error(errno_value, std::generic_category(),
                            "fusefs operation failed") {}
};

struct InodeInfo {
    uint64_t ino = 0;
    FileType type = FileType::Regular;
    uint64_t nlink = 0;
    uint64_t lookup_cnt = 0;
    uint64_t open_fh_cnt = 0;
    uint64_t size = 0;
    uint64_t parent = 0;
    std::string target;  // Symlink destination; empty for other types.
};

struct DirEntry {
    std::string name;
    uint64_t ino = 0;
    FileType type = FileType::Regular;
};

// Version entry point; also anchors the compiled static library target.
const char* fusefs_version() noexcept;

// Invoked exactly once, at the instant the last of {nlink, lookup_cnt,
// open_fh_cnt} reaches zero. The backend frees its physical data blocks here.
using ReclaimCallback =
    void (*)(uint64_t ino, FileType type, void* user_data);

namespace detail {

struct Inode {
    uint64_t ino = 0;
    FileType type = FileType::Regular;
    uint64_t nlink = 0;        // On-disk hard-link count.
    uint64_t lookup_cnt = 0;   // Kernel VFS dentry cache references.
    uint64_t open_fh_cnt = 0;  // Active open file handles.
    uint64_t parent = 0;       // Parent directory inode (== ino for root).
    std::string data;          // In-memory payload standing in for blocks.
    std::string symlink_target;
    // name -> child inode. The transparent comparator allows lookup by
    // std::string_view without allocating a temporary std::string.
    std::map<std::string, uint64_t, std::less<>> children;
};

}  // namespace detail

// Embeddable, zero-dependency VFS core. All methods are thread-unsafe: a FUSE
// daemon serialises FUSE requests or wraps an instance in its own lock.
class VfsCore {
public:
    VfsCore();
    explicit VfsCore(ReclaimCallback cb, void* user_data = nullptr);

    // ---- Tree construction -------------------------------------------------

    // All create-style operations succeed with lookup_cnt already incremented
    // by one, matching the kernel's expectation that CREATE/MKDIR/SYMLINK/
    // LINK return an extra reference balanced by a later FORGET.
    uint64_t create_file(uint64_t dir, const std::string& name);
    uint64_t mkdir(uint64_t dir, const std::string& name);
    uint64_t symlink(uint64_t dir, const std::string& name,
                     const std::string& target);
    uint64_t link(uint64_t dir, const std::string& name, uint64_t target_ino);

    // LOOKUP: resolves a single path component and takes one VFS reference.
    uint64_t lookup(uint64_t dir, const std::string& name);

    // ---- Dentry removal ----------------------------------------------------

    void unlink(uint64_t dir, const std::string& name);
    void rmdir(uint64_t dir, const std::string& name);

    // ---- Kernel reference accounting --------------------------------------

    // FORGET(nlookup): releases nlookup VFS references. Rejects an over-debit
    // (nlookup > lookup_cnt) with EINVAL and leaves the counter untouched.
    void forget(uint64_t ino, uint64_t nlookup);

    // BATCH_FORGET: applies every (ino, nlookup) pair atomically. If any pair
    // is invalid the whole batch is rejected and no counter is modified.
    struct ForgetRequest {
        uint64_t ino = 0;
        uint64_t nlookup = 0;
    };
    void batch_forget(const std::vector<ForgetRequest>& requests);

    // ---- Open file handles -------------------------------------------------

    // Opens an inode, bumping open_fh_cnt. The returned opaque handle must be
    // released exactly once via release().
    uint64_t open(uint64_t ino);
    void release(uint64_t fh);

    // ---- Data path ---------------------------------------------------------

    std::string read(uint64_t fh);
    // write_mode == true replaces the payload, false appends to it.
    void write(uint64_t fh, const std::string& data, bool append);
    std::string readlink(uint64_t ino) const;

    // ---- Rename ------------------------------------------------------------

    // flags is 0, RENAME_FLAG_NOREPLACE or RENAME_FLAG_EXCHANGE.
    void rename(uint64_t old_dir, const std::string& old_name,
                uint64_t new_dir, const std::string& new_name,
                unsigned int flags = 0);

    // ---- Introspection -----------------------------------------------------

    InodeInfo stat(uint64_t ino) const;
    std::vector<DirEntry> readdir(uint64_t dir) const;
    bool exists(uint64_t ino) const;
    std::vector<uint64_t> inode_ids() const;

private:
    detail::Inode& require_inode(uint64_t ino);
    const detail::Inode& require_inode(uint64_t ino) const;
    detail::Inode& require_dir(uint64_t dir);
    const detail::Inode& require_dir(uint64_t dir) const;
    void validate_name(const std::string& name) const;
    void init_root();
    uint64_t allocate_inode(FileType type, uint64_t parent);
    void maybe_reclaim(uint64_t ino);
    bool is_self_or_descendant(uint64_t ancestor, uint64_t candidate) const;
    void validate_rename_flags(unsigned int flags) const;

    // std::map keeps node references/pointer stable across inserts and
    // erases of unrelated keys, which the rename implementation relies on
    // while holding Inode& across further table accesses.
    std::map<uint64_t, detail::Inode> inodes_;
    std::map<uint64_t, uint64_t> handles_;  // fh -> ino
    uint64_t next_ino_;
    uint64_t next_fh_;
    ReclaimCallback reclaim_cb_;
    void* reclaim_user_data_;
};

}  // namespace fusefs

#endif  // FUSEFS_VFS_CORE_HPP
