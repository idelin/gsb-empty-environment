#ifndef _GNU_SOURCE
#define _GNU_SOURCE 1
#endif

#include "snapshot_scan/posix_vfs.hpp"

#include <dirent.h>
#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>

#include <array>
#include <cerrno>
#include <cstring>
#include <string>

namespace ss {

namespace {

FileStat toFileStat(const struct stat& st) {
    FileStat out;
    out.dev = static_cast<DevId>(st.st_dev);
    out.ino = static_cast<InoId>(st.st_ino);
    out.mode = static_cast<std::uint32_t>(st.st_mode);
    out.nlink = static_cast<std::uint32_t>(st.st_nlink);
    out.uid = static_cast<std::uint32_t>(st.st_uid);
    out.gid = static_cast<std::uint32_t>(st.st_gid);
    out.size = static_cast<std::uint64_t>(st.st_size);
    out.atime.seconds = static_cast<std::int64_t>(st.st_atim.tv_sec);
    out.atime.nanoseconds = static_cast<std::uint32_t>(st.st_atim.tv_nsec);
    out.mtime.seconds = static_cast<std::int64_t>(st.st_mtim.tv_sec);
    out.mtime.nanoseconds = static_cast<std::uint32_t>(st.st_mtim.tv_nsec);
    out.ctime.seconds = static_cast<std::int64_t>(st.st_ctim.tv_sec);
    out.ctime.nanoseconds = static_cast<std::uint32_t>(st.st_ctim.tv_nsec);
    return out;
}

} // namespace

ScanStatus PosixVfs::openRoot(std::string_view root_arg, DirHandle& out,
                              FileStat& root_stat, int& errno_out) {
    const std::string path(root_arg);
    const int fd = ::open(path.c_str(),
                          O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
    if (fd < 0) {
        errno_out = errno;
        out = DirHandle::invalid();
        return statusFromErrno(errno_out);
    }
    struct stat st{};
    if (::fstat(fd, &st) != 0) {
        errno_out = errno;
        ::close(fd);
        out = DirHandle::invalid();
        return statusFromErrno(errno_out);
    }
    out.id = fd;
    root_stat = toFileStat(st);
    errno_out = 0;
    return ScanStatus::Ok;
}

void PosixVfs::closeDir(DirHandle handle) {
    if (handle.valid()) {
        ::close(handle.id);
    }
}

ScanStatus PosixVfs::statChild(DirHandle dir, std::string_view name,
                               FileStat& out, int& errno_out) {
    const std::string name_str(name);
    struct stat st{};
    if (::fstatat(dir.id, name_str.c_str(), &st, AT_SYMLINK_NOFOLLOW) != 0) {
        errno_out = errno;
        return statusFromErrno(errno_out);
    }
    out = toFileStat(st);
    errno_out = 0;
    return ScanStatus::Ok;
}

ScanStatus PosixVfs::openChildDir(DirHandle dir, std::string_view name,
                                  DirHandle& out, FileStat& opened_stat,
                                  int& errno_out) {
    const std::string name_str(name);
    const int fd = ::openat(dir.id, name_str.c_str(),
                            O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
    if (fd < 0) {
        errno_out = errno;
        out = DirHandle::invalid();
        return statusFromErrno(errno_out);
    }
    struct stat st{};
    if (::fstat(fd, &st) != 0) {
        errno_out = errno;
        ::close(fd);
        out = DirHandle::invalid();
        return statusFromErrno(errno_out);
    }
    out.id = fd;
    opened_stat = toFileStat(st);
    errno_out = 0;
    return ScanStatus::Ok;
}

ScanStatus PosixVfs::listChildren(DirHandle dir,
                                  std::vector<std::string>& names,
                                  int& errno_out) {
    // fdopendir() takes ownership of its argument, so duplicate the anchored
    // descriptor: the original handle must remain usable for stat/openat.
    const int dup_fd = ::dup(dir.id);
    if (dup_fd < 0) {
        errno_out = errno;
        return statusFromErrno(errno_out);
    }
    DIR* directory = ::fdopendir(dup_fd);
    if (directory == nullptr) {
        errno_out = errno;
        ::close(dup_fd);
        return statusFromErrno(errno_out);
    }

    while (true) {
        errno = 0;
        struct dirent* entry = ::readdir(directory);
        if (entry == nullptr) {
            if (errno != 0) {
                errno_out = errno;
                ::closedir(directory);
                return statusFromErrno(errno_out);
            }
            break;
        }
        const char* entry_name = entry->d_name;
        if (std::strcmp(entry_name, ".") == 0 ||
            std::strcmp(entry_name, "..") == 0) {
            continue;
        }
        names.emplace_back(entry_name);
    }
    ::closedir(directory); // closes dup_fd
    errno_out = 0;
    return ScanStatus::Ok;
}

ScanStatus PosixVfs::readSymlink(DirHandle dir, std::string_view name,
                                 std::string& target, int& errno_out) {
    const std::string name_str(name);
    std::size_t capacity = 256U;
    std::vector<char> buffer(capacity);
    while (true) {
        const ssize_t length =
            ::readlinkat(dir.id, name_str.c_str(), buffer.data(), buffer.size());
        if (length < 0) {
            errno_out = errno;
            return statusFromErrno(errno_out);
        }
        const std::size_t unsigned_length = static_cast<std::size_t>(length);
        if (unsigned_length < buffer.size()) {
            target.assign(buffer.data(), unsigned_length);
            errno_out = 0;
            return ScanStatus::Ok;
        }
        capacity *= 2U;
        if (capacity > (1U << 20)) {
            errno_out = ENAMETOOLONG;
            return ScanStatus::NameTooLong;
        }
        buffer.resize(capacity);
    }
}

ScanStatus PosixVfs::readRegularFile(DirHandle dir, std::string_view name,
                                     std::vector<std::uint8_t>& content,
                                     FileStat& opened_stat, int& errno_out) {
    const std::string name_str(name);
    const int fd = ::openat(dir.id, name_str.c_str(),
                            O_RDONLY | O_NOFOLLOW | O_CLOEXEC);
    if (fd < 0) {
        errno_out = errno;
        return statusFromErrno(errno_out);
    }
    struct stat st{};
    if (::fstat(fd, &st) != 0) {
        errno_out = errno;
        ::close(fd);
        return statusFromErrno(errno_out);
    }
    if (!S_ISREG(st.st_mode)) {
        errno_out = S_ISDIR(st.st_mode) ? EISDIR : EINVAL;
        ::close(fd);
        return ScanStatus::NotDirectory;
    }

    content.clear();
    const std::uint64_t reported_size = static_cast<std::uint64_t>(st.st_size);
    if (reported_size <= 64ULL * 1024ULL * 1024ULL) {
        content.reserve(static_cast<std::size_t>(reported_size));
    }

    std::array<char, 65536> chunk{};
    while (true) {
        const ssize_t read_length = ::read(fd, chunk.data(), chunk.size());
        if (read_length < 0) {
            if (errno == EINTR) {
                continue;
            }
            errno_out = errno;
            ::close(fd);
            return statusFromErrno(errno_out);
        }
        if (read_length == 0) {
            break;
        }
        const std::size_t bytes = static_cast<std::size_t>(read_length);
        const auto* begin = reinterpret_cast<const std::uint8_t*>(chunk.data());
        content.insert(content.end(), begin, begin + bytes);
    }

    if (::close(fd) != 0) {
        errno_out = errno;
        return statusFromErrno(errno_out);
    }
    opened_stat = toFileStat(st);
    errno_out = 0;
    return ScanStatus::Ok;
}

} // namespace ss
