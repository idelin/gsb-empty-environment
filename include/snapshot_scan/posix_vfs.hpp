#pragma once

#include "snapshot_scan/vfs.hpp"

namespace ss {

// Real POSIX backend. Handles are raw file descriptors. Every directory open
// uses O_RDONLY|O_DIRECTORY|O_NOFOLLOW|O_CLOEXEC and every child stat uses
// AT_SYMLINK_NOFOLLOW, so the traversal kernel state itself refuses to cross
// a trailing symlink.
class PosixVfs final : public IVfs {
public:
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
                               FileStat& opened_stat,
                               int& errno_out) override;
};

} // namespace ss
