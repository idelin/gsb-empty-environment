#include "writecache/writecache.hpp"
#include "cache_format.hpp"

#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>

#include <cerrno>
#include <cstring>
#include <utility>

namespace writecache {

const char* statusName(Status status) {
    switch (status) {
    case Status::Ok: return "Ok";
    case Status::InvalidArgument: return "InvalidArgument";
    case Status::NotOpen: return "NotOpen";
    case Status::IoError: return "IoError";
    case Status::NoSpace: return "NoSpace";
    case Status::CorruptCache: return "CorruptCache";
    case Status::InternalError: return "InternalError";
    }
    return "Unknown";
}

uint64_t cacheMediaSize(const Config& config) {
    return static_cast<uint64_t>(detail::kCacheHeaderSize) +
           static_cast<uint64_t>(config.slot_count) *
               static_cast<uint64_t>(detail::kFrameSize);
}

namespace {

class MemoryBlockDevice final : public IBlockDevice {
public:
    explicit MemoryBlockDevice(uint64_t sector_count)
        : sector_count_(sector_count),
          image_(static_cast<size_t>(sector_count) * kSectorSize, 0U) {}

    bool readSectors(uint64_t lba, void* buffer, uint32_t sector_count) override {
        if (sector_count == 0U || lba >= sector_count_ ||
            static_cast<uint64_t>(sector_count) > sector_count_ - lba) {
            return false;
        }
        const size_t offset = static_cast<size_t>(lba) * kSectorSize;
        const size_t length = static_cast<size_t>(sector_count) * kSectorSize;
        std::memcpy(buffer, image_.data() + offset, length);
        return true;
    }

    bool writeSectors(uint64_t lba, const void* buffer, uint32_t sector_count) override {
        if (sector_count == 0U || buffer == nullptr || lba >= sector_count_ ||
            static_cast<uint64_t>(sector_count) > sector_count_ - lba) {
            return false;
        }
        const size_t offset = static_cast<size_t>(lba) * kSectorSize;
        const size_t length = static_cast<size_t>(sector_count) * kSectorSize;
        std::memcpy(image_.data() + offset, buffer, length);
        return true;
    }

    bool flush() override {
        ++flush_count_;
        return true;
    }

    uint64_t sectorCount() const override { return sector_count_; }

    const std::vector<uint8_t>& image() const { return image_; }
    uint64_t flushCount() const { return flush_count_; }

private:
    uint64_t sector_count_;
    std::vector<uint8_t> image_;
    uint64_t flush_count_ = 0;
};

class MemoryCacheMedia final : public ICacheMedia {
public:
    explicit MemoryCacheMedia(uint64_t size) : image_(static_cast<size_t>(size), 0U) {}

    bool readBytes(uint64_t offset, void* buffer, size_t length) override {
        if (buffer == nullptr || offset > image_.size() || length > image_.size() - offset) {
            return false;
        }
        std::memcpy(buffer, image_.data() + offset, length);
        return true;
    }

    bool writeBytes(uint64_t offset, const void* buffer, size_t length) override {
        if (buffer == nullptr || offset > image_.size() || length > image_.size() - offset) {
            return false;
        }
        std::memcpy(image_.data() + offset, buffer, length);
        return true;
    }

    bool flush() override {
        ++flush_count_;
        return flush_succeeds_;
    }

    uint64_t size() const override { return static_cast<uint64_t>(image_.size()); }
    const std::vector<uint8_t>& image() const { return image_; }
    uint64_t flushCount() const { return flush_count_; }

private:
    std::vector<uint8_t> image_;
    uint64_t flush_count_ = 0;
    bool flush_succeeds_ = true;
};

class FileBlockDevice final : public IBlockDevice {
public:
    FileBlockDevice(const std::string& path, uint64_t sector_count, bool create_if_missing)
        : sector_count_(sector_count) {
        const int flags = O_RDWR | (create_if_missing ? O_CREAT : 0);
        fd_ = ::open(path.c_str(), flags, 0640);
        if (fd_ < 0) {
            return;
        }
        struct stat status {};
        if (::fstat(fd_, &status) != 0) {
            ::close(fd_);
            fd_ = -1;
            return;
        }
        const uint64_t required_bytes = sector_count * static_cast<uint64_t>(kSectorSize);
        if (static_cast<uint64_t>(status.st_size) < required_bytes) {
            if (::ftruncate(fd_, static_cast<off_t>(required_bytes)) != 0) {
                ::close(fd_);
                fd_ = -1;
            }
        }
    }

    ~FileBlockDevice() override {
        if (fd_ >= 0) {
            ::close(fd_);
        }
    }

    FileBlockDevice(const FileBlockDevice&) = delete;
    FileBlockDevice& operator=(const FileBlockDevice&) = delete;

    bool valid() const { return fd_ >= 0; }

    bool readSectors(uint64_t lba, void* buffer, uint32_t sector_count) override {
        if (fd_ < 0 || sector_count == 0U || lba >= sector_count_ ||
            static_cast<uint64_t>(sector_count) > sector_count_ - lba) {
            return false;
        }
        const uint64_t offset = lba * static_cast<uint64_t>(kSectorSize);
        const size_t length = static_cast<size_t>(sector_count) * kSectorSize;
        return readFully(offset, buffer, length);
    }

    bool writeSectors(uint64_t lba, const void* buffer, uint32_t sector_count) override {
        if (fd_ < 0 || sector_count == 0U || buffer == nullptr || lba >= sector_count_ ||
            static_cast<uint64_t>(sector_count) > sector_count_ - lba) {
            return false;
        }
        const uint64_t offset = lba * static_cast<uint64_t>(kSectorSize);
        const size_t length = static_cast<size_t>(sector_count) * kSectorSize;
        return writeFully(offset, buffer, length);
    }

    bool flush() override {
        return fd_ >= 0 && ::fsync(fd_) == 0;
    }

    uint64_t sectorCount() const override { return sector_count_; }

private:
    bool readFully(uint64_t offset, void* buffer, size_t length) const {
        uint8_t* destination = static_cast<uint8_t*>(buffer);
        size_t completed = 0;
        while (completed < length) {
            const ssize_t result = ::pread(fd_, destination + completed,
                                           length - completed,
                                           static_cast<off_t>(offset + completed));
            if (result < 0) {
                if (errno == EINTR) {
                    continue;
                }
                return false;
            }
            if (result == 0) {
                return false;
            }
            completed += static_cast<size_t>(result);
        }
        return true;
    }

    bool writeFully(uint64_t offset, const void* buffer, size_t length) const {
        const uint8_t* source = static_cast<const uint8_t*>(buffer);
        size_t completed = 0;
        while (completed < length) {
            const ssize_t result = ::pwrite(fd_, source + completed,
                                           length - completed,
                                           static_cast<off_t>(offset + completed));
            if (result < 0) {
                if (errno == EINTR) {
                    continue;
                }
                return false;
            }
            if (result == 0) {
                return false;
            }
            completed += static_cast<size_t>(result);
        }
        return true;
    }

    int fd_ = -1;
    uint64_t sector_count_;
};

class FileCacheMedia final : public ICacheMedia {
public:
    FileCacheMedia(const std::string& path, uint64_t size, bool create_if_missing)
        : size_(size) {
        const int flags = O_RDWR | (create_if_missing ? O_CREAT : 0);
        fd_ = ::open(path.c_str(), flags, 0640);
        if (fd_ < 0) {
            return;
        }
        struct stat status {};
        if (::fstat(fd_, &status) != 0) {
            ::close(fd_);
            fd_ = -1;
            return;
        }
        if (static_cast<uint64_t>(status.st_size) < size_) {
            if (::ftruncate(fd_, static_cast<off_t>(size_)) != 0) {
                ::close(fd_);
                fd_ = -1;
            }
        }
    }

    ~FileCacheMedia() override {
        if (fd_ >= 0) {
            ::close(fd_);
        }
    }

    FileCacheMedia(const FileCacheMedia&) = delete;
    FileCacheMedia& operator=(const FileCacheMedia&) = delete;

    bool valid() const { return fd_ >= 0; }

    bool readBytes(uint64_t offset, void* buffer, size_t length) override {
        if (fd_ < 0 || offset > size_ || length > size_ - offset) {
            return false;
        }
        uint8_t* destination = static_cast<uint8_t*>(buffer);
        size_t completed = 0;
        while (completed < length) {
            const ssize_t result = ::pread(fd_, destination + completed,
                                           length - completed,
                                           static_cast<off_t>(offset + completed));
            if (result < 0) {
                if (errno == EINTR) {
                    continue;
                }
                return false;
            }
            if (result == 0) {
                return false;
            }
            completed += static_cast<size_t>(result);
        }
        return true;
    }

    bool writeBytes(uint64_t offset, const void* buffer, size_t length) override {
        if (fd_ < 0 || buffer == nullptr || offset > size_ || length > size_ - offset) {
            return false;
        }
        const uint8_t* source = static_cast<const uint8_t*>(buffer);
        size_t completed = 0;
        while (completed < length) {
            const ssize_t result = ::pwrite(fd_, source + completed,
                                            length - completed,
                                            static_cast<off_t>(offset + completed));
            if (result < 0) {
                if (errno == EINTR) {
                    continue;
                }
                return false;
            }
            if (result == 0) {
                return false;
            }
            completed += static_cast<size_t>(result);
        }
        return true;
    }

    bool flush() override {
        return fd_ >= 0 && ::fsync(fd_) == 0;
    }

    uint64_t size() const override { return size_; }

private:
    int fd_ = -1;
    uint64_t size_;
};

} // namespace

std::shared_ptr<IBlockDevice> makeMemoryBlockDevice(uint64_t sector_count) {
    return std::make_shared<MemoryBlockDevice>(sector_count);
}

std::shared_ptr<ICacheMedia> makeMemoryCacheMedia(uint64_t size) {
    return std::make_shared<MemoryCacheMedia>(size);
}

std::shared_ptr<IBlockDevice> makeFileBlockDevice(const std::string& path,
                                                 uint64_t sector_count,
                                                 bool create_if_missing) {
    auto device = std::make_shared<FileBlockDevice>(path, sector_count, create_if_missing);
    if (!device->valid()) {
        return nullptr;
    }
    return device;
}

std::shared_ptr<ICacheMedia> makeFileCacheMedia(const std::string& path,
                                                uint64_t size,
                                                bool create_if_missing) {
    auto media = std::make_shared<FileCacheMedia>(path, size, create_if_missing);
    if (!media->valid()) {
        return nullptr;
    }
    return media;
}

} // namespace writecache
