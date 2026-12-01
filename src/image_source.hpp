#pragma once

#include <cstddef>
#include <cstdint>
#include <memory>
#include <string>

namespace btrfs_guard {

// Random-access byte source over the raw image. All reads are bounds-checked
// by the implementation: readAt() returns false when [offset, offset+length)
// lies outside the image or an I/O error occurs.
class ImageSource {
public:
    virtual ~ImageSource() = default;

    virtual std::uint64_t size() const = 0;
    virtual bool readAt(std::uint64_t offset, void* destination,
                        std::size_t length) const = 0;
};

// Non-owning view over an in-memory image.
class BufferImage final : public ImageSource {
public:
    BufferImage(const std::uint8_t* data, std::size_t size)
        : data_(data), size_(size) {}

    std::uint64_t size() const override {
        return static_cast<std::uint64_t>(size_);
    }

    bool readAt(std::uint64_t offset, void* destination,
                std::size_t length) const override;

private:
    const std::uint8_t* data_;
    std::size_t size_;
};

// Owned read-only file descriptor backed by pread().
class FileImage final : public ImageSource {
public:
    static std::unique_ptr<FileImage> open(const std::string& path,
                                             std::string& error);
    ~FileImage() override;

    FileImage(const FileImage&) = delete;
    FileImage& operator=(const FileImage&) = delete;

    std::uint64_t size() const override { return size_; }
    bool readAt(std::uint64_t offset, void* destination,
                std::size_t length) const override;

private:
    explicit FileImage(int fd, std::uint64_t size) : fd_(fd), size_(size) {}

    int fd_;
    std::uint64_t size_;
};

} // namespace btrfs_guard
