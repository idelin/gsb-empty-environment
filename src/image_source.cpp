#include "image_source.hpp"

#include <cerrno>
#include <cstring>
#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>

namespace btrfs_guard {

bool BufferImage::readAt(std::uint64_t offset, void* destination,
                         std::size_t length) const {
    if (length == 0) {
        return true;
    }
    if (offset > static_cast<std::uint64_t>(size_) ||
        length > static_cast<std::size_t>(
                     static_cast<std::uint64_t>(size_) - offset)) {
        return false;
    }
    std::memcpy(destination, data_ + static_cast<std::size_t>(offset),
                length);
    return true;
}

std::unique_ptr<FileImage> FileImage::open(const std::string& path,
                                            std::string& error) {
    const int fd = ::open(path.c_str(), O_RDONLY);
    if (fd < 0) {
        error = std::string("open failed: ") + std::strerror(errno);
        return nullptr;
    }

    struct stat st {};
    if (::fstat(fd, &st) != 0) {
        error = std::string("fstat failed: ") + std::strerror(errno);
        ::close(fd);
        return nullptr;
    }
    if (st.st_size < 0) {
        error = "not a regular readable image";
        ::close(fd);
        return nullptr;
    }

    return std::unique_ptr<FileImage>(
        new FileImage(fd, static_cast<std::uint64_t>(st.st_size)));
}

FileImage::~FileImage() {
    if (fd_ >= 0) {
        ::close(fd_);
        fd_ = -1;
    }
}

bool FileImage::readAt(std::uint64_t offset, void* destination,
                       std::size_t length) const {
    if (length == 0) {
        return true;
    }
    if (offset > size_ ||
        length > static_cast<std::size_t>(size_ - offset)) {
        return false;
    }

    auto* out = static_cast<std::uint8_t*>(destination);
    std::size_t done = 0;
    while (done < length) {
        const std::uint64_t current = offset + static_cast<std::uint64_t>(done);
        const ssize_t result = ::pread(
            fd_, out + done, length - done,
            static_cast<off_t>(current));
        if (result < 0) {
            if (errno == EINTR) {
                continue;
            }
            return false;
        }
        if (result == 0) {
            return false;
        }
        done += static_cast<std::size_t>(result);
    }
    return true;
}

} // namespace btrfs_guard
