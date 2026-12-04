#pragma once

#include "snapshot_scan/status.hpp"
#include "snapshot_scan/types.hpp"

#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

namespace ss {

// Opaque anchored directory handle.
//   PosixVfs:  id is the underlying file descriptor.
//   SimVfs:    id is the stable simulated node id.
struct DirHandle {
    int id = -1;

    bool valid() const noexcept { return id >= 0; }

    static DirHandle invalid() noexcept { return DirHandle{-1}; }
};

// Filesystem abstraction used by the scanner and resolver. Every child lookup
// is relative to an already-anchored directory handle; there is no absolute
// path resolution inside a scan. Operations mirror the safe POSIX primitives:
//   statChild    ~ fstatat(handle, name, ..., AT_SYMLINK_NOFOLLOW)
//   openChildDir ~ openat(handle, name, O_RDONLY|O_DIRECTORY|O_NOFOLLOW|O_CLOEXEC)
//   readSymlink  ~ readlinkat(handle, name, ...)
// All methods return a ScanStatus and set `errno_out` to the raw POSIX errno
// (0 for non-POSIX backends / success).
class IVfs {
public:
    virtual ~IVfs() = default;

    // Anchor the scan root. `root_arg` is a host path for PosixVfs and an
    // arbitrary label for SimVfs.
    virtual ScanStatus openRoot(std::string_view root_arg, DirHandle& out,
                                FileStat& root_stat, int& errno_out) = 0;

    virtual void closeDir(DirHandle handle) = 0;

    virtual ScanStatus statChild(DirHandle dir, std::string_view name,
                                 FileStat& out, int& errno_out) = 0;

    // Open a child directory with no-follow semantics. On success
    // `opened_stat` is the fstat of the opened handle (authoritative for the
    // inode actually anchored, which may differ from a prior statChild under
    // a race).
    virtual ScanStatus openChildDir(DirHandle dir, std::string_view name,
                                    DirHandle& out, FileStat& opened_stat,
                                    int& errno_out) = 0;

    // Enumerate child names (implementation order unspecified; the scanner
    // sorts them for deterministic traversal). "." and ".." are never returned.
    virtual ScanStatus listChildren(DirHandle dir,
                                    std::vector<std::string>& names,
                                    int& errno_out) = 0;

    virtual ScanStatus readSymlink(DirHandle dir, std::string_view name,
                                   std::string& target, int& errno_out) = 0;

    // Open a regular file no-follow, read all bytes and return the fstat of
    // the opened descriptor. Rejects directories/symlinks with an error status.
    virtual ScanStatus readRegularFile(DirHandle dir, std::string_view name,
                                       std::vector<std::uint8_t>& content,
                                       FileStat& opened_stat,
                                       int& errno_out) = 0;
};

// Move-only RAII guard that closes an anchored handle exactly once.
class DirHandleGuard {
public:
    DirHandleGuard(IVfs& vfs, DirHandle handle) noexcept
        : vfs_(&vfs), handle_(handle) {}

    ~DirHandleGuard() {
        reset();
    }

    DirHandleGuard(const DirHandleGuard&) = delete;
    DirHandleGuard& operator=(const DirHandleGuard&) = delete;

    DirHandleGuard(DirHandleGuard&& other) noexcept
        : vfs_(other.vfs_), handle_(other.handle_) {
        other.handle_ = DirHandle::invalid();
    }

    DirHandleGuard& operator=(DirHandleGuard&& other) noexcept {
        if (this != &other) {
            reset();
            vfs_ = other.vfs_;
            handle_ = other.handle_;
            other.handle_ = DirHandle::invalid();
        }
        return *this;
    }

    DirHandle get() const noexcept { return handle_; }
    bool valid() const noexcept { return handle_.valid(); }

    DirHandle release() noexcept {
        DirHandle released = handle_;
        handle_ = DirHandle::invalid();
        return released;
    }

    void reset() noexcept {
        if (handle_.valid() && vfs_ != nullptr) {
            vfs_->closeDir(handle_);
        }
        handle_ = DirHandle::invalid();
    }

private:
    IVfs* vfs_ = nullptr;
    DirHandle handle_;
};

} // namespace ss
