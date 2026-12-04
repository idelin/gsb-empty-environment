#define _POSIX_C_SOURCE 200809L

#include "snapshot_scan/types.hpp"

#include <sys/stat.h>

#include <algorithm>

namespace ss {

const char* toString(EntryKind kind) {
    switch (kind) {
    case EntryKind::Regular: return "regular";
    case EntryKind::Directory: return "directory";
    case EntryKind::Symlink: return "symlink";
    case EntryKind::Fifo: return "fifo";
    case EntryKind::Socket: return "socket";
    case EntryKind::CharDevice: return "char_device";
    case EntryKind::BlockDevice: return "block_device";
    case EntryKind::Unknown: return "unknown";
    }
    return "unknown";
}

bool FileStat::isRegular() const { return (mode & S_IFMT) == S_IFREG; }
bool FileStat::isDirectory() const { return (mode & S_IFMT) == S_IFDIR; }
bool FileStat::isSymlink() const { return (mode & S_IFMT) == S_IFLNK; }

std::string joinPath(std::string_view base, std::string_view name) {
    if (base.empty()) {
        return std::string(name);
    }
    std::string result;
    result.reserve(base.size() + 1U + name.size());
    result.append(base);
    if (base.back() != '/') {
        result.push_back('/');
    }
    result.append(name);
    return result;
}

std::string_view baseNameOf(std::string_view path) {
    const std::size_t slash = path.find_last_of('/');
    if (slash == std::string_view::npos) {
        return path;
    }
    return path.substr(slash + 1U);
}

std::string makeClassId(DevId dev, InoId ino) {
    return "dev=" + std::to_string(dev) + "|ino=" + std::to_string(ino);
}

EntryKind kindFromMode(std::uint32_t mode) {
    switch (mode & S_IFMT) {
    case S_IFREG: return EntryKind::Regular;
    case S_IFDIR: return EntryKind::Directory;
    case S_IFLNK: return EntryKind::Symlink;
    case S_IFIFO: return EntryKind::Fifo;
    case S_IFSOCK: return EntryKind::Socket;
    case S_IFCHR: return EntryKind::CharDevice;
    case S_IFBLK: return EntryKind::BlockDevice;
    default: return EntryKind::Unknown;
    }
}

std::uint32_t posixFileTypeBits(EntryKind kind) {
    switch (kind) {
    case EntryKind::Regular: return static_cast<std::uint32_t>(S_IFREG);
    case EntryKind::Directory: return static_cast<std::uint32_t>(S_IFDIR);
    case EntryKind::Symlink: return static_cast<std::uint32_t>(S_IFLNK);
    case EntryKind::Fifo: return static_cast<std::uint32_t>(S_IFIFO);
    case EntryKind::Socket: return static_cast<std::uint32_t>(S_IFSOCK);
    case EntryKind::CharDevice: return static_cast<std::uint32_t>(S_IFCHR);
    case EntryKind::BlockDevice: return static_cast<std::uint32_t>(S_IFBLK);
    case EntryKind::Unknown: return 0U;
    }
    return 0U;
}

const FileEntry* Snapshot::findByPath(std::string_view path) const {
    for (const FileEntry& entry : entries) {
        if (entry.path == path) {
            return &entry;
        }
    }
    return nullptr;
}

const HardlinkClass* Snapshot::findClass(std::string_view id) const {
    for (const HardlinkClass& cls : classes) {
        if (cls.id == id) {
            return &cls;
        }
    }
    return nullptr;
}

const HardlinkClass* Snapshot::findClass(DevId dev, InoId ino) const {
    const std::string id = makeClassId(dev, ino);
    return findClass(id);
}

} // namespace ss
