#include "common.hpp"
#include "reader.hpp"

namespace isorr {

struct Image::Impl {
    std::shared_ptr<BlockDevice> device;
    std::unique_ptr<TreeReader> reader;
    std::string lastError;
};

Image::Image() : impl_(std::make_unique<Impl>()) {}
Image::~Image() = default;

bool Image::open(std::shared_ptr<BlockDevice> device,
                 std::unique_ptr<Image>& out, std::string& err) {
    if (!device) {
        err = "null block device";
        return false;
    }
    auto img = std::unique_ptr<Image>(new Image());
    img->impl_->device = std::move(device);
    img->impl_->reader =
        std::make_unique<TreeReader>(*img->impl_->device);
    if (!img->impl_->reader->open(err)) return false;
    out = std::move(img);
    return true;
}

bool Image::stat(const std::string& path, Stat& out) const {
    DirNode node;
    if (!impl_->reader->lookup(path, node)) {
        impl_->lastError = "lookup failed: " + path;
        return false;
    }
    out = node.stat;
    return true;
}

bool Image::listDir(const std::string& path,
                    std::vector<DirEntry>& out) const {
    if (!impl_->reader->listDir(path, out)) {
        impl_->lastError = "listdir failed: " + path + ": " +
                           impl_->reader->internalError();
        return false;
    }
    return true;
}

bool Image::readFile(const std::string& path,
                     std::vector<uint8_t>& out) const {
    DirNode node;
    if (!impl_->reader->lookup(path, node)) {
        impl_->lastError = "lookup failed: " + path;
        return false;
    }
    if (node.stat.type != NodeType::File) {
        impl_->lastError = "not a regular file: " + path;
        return false;
    }
    out.resize(static_cast<size_t>(node.stat.size));
    if (node.stat.size == 0) return true;
    uint32_t got = 0;
    if (!impl_->reader->readRange(node, 0, out.data(),
                                  narrow<uint32_t>(out.size()), got)) {
        impl_->lastError = "read failed: " + path;
        return false;
    }
    return got == out.size();
}

bool Image::readFileRange(const std::string& path, uint64_t offset,
                          uint8_t* dst, uint32_t bytes,
                          uint32_t& readBytes) const {
    DirNode node;
    if (!impl_->reader->lookup(path, node)) {
        impl_->lastError = "lookup failed: " + path;
        return false;
    }
    if (!impl_->reader->readRange(node, offset, dst, bytes, readBytes)) {
        impl_->lastError = "read failed: " + path;
        return false;
    }
    return true;
}

bool Image::readLink(const std::string& path, std::string& target) const {
    DirNode node;
    if (!impl_->reader->lookup(path, node)) {
        impl_->lastError = "lookup failed: " + path;
        return false;
    }
    if (node.stat.type != NodeType::Symlink) {
        impl_->lastError = "not a symlink: " + path;
        return false;
    }
    target = node.susp.slTarget;
    return true;
}

const ReaderStats& Image::stats() const {
    return impl_->reader->suspStats();
}

const std::string& Image::lastError() const {
    return impl_->lastError;
}

}  // namespace isorr
