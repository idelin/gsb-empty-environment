#include "aries/page_file.hpp"

#include <fcntl.h>
#include <unistd.h>

#include <cerrno>
#include <cstring>

namespace aries {

namespace {

uint64_t fileSize(int fd) {
    off_t size = ::lseek(fd, 0, SEEK_END);
    if (size < 0) {
        throw AriesError(std::string("lseek page file failed: ") +
                         std::strerror(errno));
    }
    return static_cast<uint64_t>(size);
}

void writeAllAt(int fd, uint64_t offset, const uint8_t* data,
                size_t length) {
    size_t written = 0;
    while (written < length) {
        ssize_t n = ::pwrite(fd, data + written, length - written,
                             static_cast<off_t>(offset + written));
        if (n < 0) {
            if (errno == EINTR) continue;
            throw AriesError(std::string("page write failed: ") +
                             std::strerror(errno));
        }
        if (n == 0) {
            throw AriesError("page write made no progress");
        }
        written += static_cast<size_t>(n);
    }
}

}  // namespace

PageFile::PageFile(std::string path, bool fsync)
    : path_(std::move(path)), fsync_(fsync) {
    fd_ = ::open(path_.c_str(), O_RDWR | O_CREAT, 0644);
    if (fd_ < 0) {
        throw AriesError(std::string("cannot open page file: ") +
                         std::strerror(errno));
    }
}

PageFile::~PageFile() {
    if (fd_ >= 0) {
        ::close(fd_);
        fd_ = -1;
    }
}

uint64_t PageFile::pageCount() const {
    return fileSize(fd_) / static_cast<uint64_t>(kPageSize);
}

bool PageFile::exists(PageId page_id) const {
    const uint64_t size = fileSize(fd_);
    const uint64_t required =
        (static_cast<uint64_t>(page_id) + 1U) * static_cast<uint64_t>(kPageSize);
    return size >= required;
}

std::optional<std::vector<uint8_t>> PageFile::tryRead(PageId page_id) const {
    if (!exists(page_id)) {
        return std::nullopt;
    }
    std::vector<uint8_t> buffer(kPageSize);
    uint64_t offset = static_cast<uint64_t>(page_id) * kPageSize;
    size_t read_total = 0;
    while (read_total < kPageSize) {
        ssize_t n = ::pread(fd_, buffer.data() + read_total,
                            kPageSize - read_total,
                            static_cast<off_t>(offset + read_total));
        if (n < 0) {
            if (errno == EINTR) continue;
            throw AriesError(std::string("page read failed: ") +
                             std::strerror(errno));
        }
        if (n == 0) break;
        read_total += static_cast<size_t>(n);
    }
    if (read_total != kPageSize) {
        throw AriesError("short page read");
    }
    return buffer;
}

std::vector<uint8_t> PageFile::read(PageId page_id) const {
    auto page = tryRead(page_id);
    if (!page.has_value()) {
        throw AriesError("page does not exist");
    }
    return std::move(*page);
}

void PageFile::write(PageId page_id, const std::vector<uint8_t>& bytes) {
    if (bytes.size() != kPageSize) {
        throw AriesError("page write requires exactly kPageSize bytes");
    }
    const uint64_t offset = static_cast<uint64_t>(page_id) * kPageSize;
    writeAllAt(fd_, offset, bytes.data(), bytes.size());
    if (fsync_) {
        if (::fsync(fd_) != 0 && errno != EINVAL) {
            throw AriesError(std::string("page fsync failed: ") +
                             std::strerror(errno));
        }
    }
}

void PageFile::sync() {
    if (fd_ >= 0 && fsync_) {
        if (::fsync(fd_) != 0) {
            throw AriesError(std::string("page fsync failed: ") +
                             std::strerror(errno));
        }
    }
}

}  // namespace aries
