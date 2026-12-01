#pragma once

#if defined(__linux__) || defined(__APPLE__)
#  ifndef _GNU_SOURCE
#    define _GNU_SOURCE 1
#  endif
#endif

#include "tailer/fingerprint.hpp"

#include <cerrno>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <string>
#include <system_error>

#include <fcntl.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <unistd.h>

namespace tailer {

struct FileInfo {
    bool exists = false;
    std::uint64_t inode = 0;
    std::uint64_t size = 0;
};

/// stat() a path without following... plain stat follows symlinks, which is
/// what a tail agent wants for the configured log path.
inline bool statFile(const std::string& path, FileInfo& out) {
    struct stat st {};
    if (::stat(path.c_str(), &st) != 0) {
        out = FileInfo{};
        return false;
    }
    out.exists = true;
    out.inode = static_cast<std::uint64_t>(st.st_ino);
    out.size = static_cast<std::uint64_t>(st.st_size >= 0 ? st.st_size : 0);
    return true;
}

inline void ensureDirectory(const std::string& path) {
    if (path.empty()) return;
    std::string current;
    current.reserve(path.size());
    for (std::size_t i = 0; i < path.size(); ++i) {
        current.push_back(path[i]);
        if (path[i] == '/' || i == path.size() - 1) {
            // Build the mkdir target from the prefix without its terminating
            // slash; keep `current` (slash included) so later components append
            // after the separator.
            std::string target = current;
            while (target.size() > 1U && target.back() == '/') target.pop_back();
            if (target.empty()) continue;  // root "/"
            if (::mkdir(target.c_str(), 0755) != 0 && errno != EEXIST) {
                throw std::system_error(errno, std::generic_category(),
                                        "mkdir failed: " + target);
            }
        }
    }
}

/// RAII wrapper around a read-only POSIX file descriptor with positional IO.
class PosixFile {
public:
    PosixFile() = default;

    explicit PosixFile(const std::string& path) { open(path); }

    ~PosixFile() { close(); }

    PosixFile(const PosixFile&) = delete;
    PosixFile& operator=(const PosixFile&) = delete;

    PosixFile(PosixFile&& other) noexcept : fd_(other.fd_) { other.fd_ = -1; }
    PosixFile& operator=(PosixFile&& other) noexcept {
        if (this != &other) {
            close();
            fd_ = other.fd_;
            other.fd_ = -1;
        }
        return *this;
    }

    void open(const std::string& path) {
        close();
        int fd = ::open(path.c_str(), O_RDONLY | O_CLOEXEC);
        if (fd < 0) {
            throw std::system_error(errno, std::generic_category(),
                                    "open failed: " + path);
        }
        fd_ = fd;
    }

    void close() {
        if (fd_ >= 0) {
            ::close(fd_);
            fd_ = -1;
        }
    }

    bool valid() const { return fd_ >= 0; }
    int fd() const { return fd_; }

    /// Positional read. Returns the number of bytes read, 0 at EOF.
    std::size_t readAt(void* buffer, std::size_t length,
                       std::uint64_t offset) const {
        if (fd_ < 0) throw std::runtime_error("PosixFile::readAt on closed file");
        std::size_t total = 0;
        auto* dst = static_cast<unsigned char*>(buffer);
        while (total < length) {
            ssize_t n = ::pread(fd_, dst + total, length - total,
                                static_cast<off_t>(offset + total));
            if (n < 0) {
                if (errno == EINTR) continue;
                throw std::system_error(errno, std::generic_category(),
                                        "pread failed");
            }
            if (n == 0) break;
            total += static_cast<std::size_t>(n);
        }
        return total;
    }

    /// Read the first kFingerprintHeadBytes and fingerprint the bytes found.
    Fingerprint headFingerprint() const {
        std::string sample = readHeadSample();
        return fingerprintBytes(sample.data(), sample.size());
    }

    /// Raw leading head bytes (up to kFingerprintHeadBytes), used both for the
    /// fingerprint and for stable prefix comparison across growth.
    std::string readHeadSample(
        std::size_t maxBytes = kFingerprintHeadBytes) const {
        unsigned char head[kFingerprintHeadBytes];
        std::size_t wanted = maxBytes > kFingerprintHeadBytes
                                 ? kFingerprintHeadBytes
                                 : maxBytes;
        std::size_t n = readAt(head, wanted, 0);
        return std::string(reinterpret_cast<const char*>(head), n);
    }

private:
    int fd_ = -1;
};

/// Atomically replace a file with the given contents (temp file + rename).
inline void writeFileAtomic(const std::string& path, const std::string& content) {
    const std::string tmp = path + ".tmp";
    int fd = ::open(tmp.c_str(), O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0644);
    if (fd < 0) {
        throw std::system_error(errno, std::generic_category(),
                                "open temp failed: " + tmp);
    }
    const auto* data = reinterpret_cast<const unsigned char*>(content.data());
    std::size_t written = 0;
    while (written < content.size()) {
        ssize_t n = ::write(fd, data + written, content.size() - written);
        if (n < 0) {
            if (errno == EINTR) continue;
            int saved = errno;
            ::close(fd);
            ::unlink(tmp.c_str());
            throw std::system_error(saved, std::generic_category(),
                                    "write failed: " + tmp);
        }
        written += static_cast<std::size_t>(n);
    }
    if (::fsync(fd) != 0) {
        int saved = errno;
        ::close(fd);
        ::unlink(tmp.c_str());
        throw std::system_error(saved, std::generic_category(), "fsync failed");
    }
    if (::close(fd) != 0) {
        int saved = errno;
        ::unlink(tmp.c_str());
        throw std::system_error(saved, std::generic_category(), "close failed");
    }
    if (::rename(tmp.c_str(), path.c_str()) != 0) {
        int saved = errno;
        ::unlink(tmp.c_str());
        throw std::system_error(saved, std::generic_category(),
                                "rename failed: " + path);
    }
}

}  // namespace tailer
