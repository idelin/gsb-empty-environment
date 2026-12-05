#include "vmdk_audit/vmdk_audit.hpp"

#include <cstring>

namespace vmdk_audit {

BufferReader::BufferReader(const uint8_t* data, std::size_t size)
    : data_(data), size_(size) {}

uint64_t BufferReader::size() const {
    return static_cast<uint64_t>(size_);
}

bool BufferReader::readAt(uint64_t offset, void* destination, std::size_t length) {
    if (length == 0) {
        return true;
    }
    if (destination == nullptr || data_ == nullptr) {
        return false;
    }
    if (offset > static_cast<uint64_t>(size_)) {
        return false;
    }
    if (static_cast<uint64_t>(length) > static_cast<uint64_t>(size_) - offset) {
        return false;
    }
    std::memcpy(destination, data_ + static_cast<std::size_t>(offset), length);
    return true;
}

CallbackReader::CallbackReader(uint64_t image_size, ReadCallback callback)
    : size_(image_size), callback_(std::move(callback)) {}

uint64_t CallbackReader::size() const {
    return size_;
}

bool CallbackReader::readAt(uint64_t offset, void* destination, std::size_t length) {
    if (length == 0) {
        return true;
    }
    if (!callback_) {
        return false;
    }
    return callback_(offset, destination, length);
}

AuditReport auditBuffer(const uint8_t* data, std::size_t size,
                        const AuditOptions& options) {
    return auditReader(std::make_shared<BufferReader>(data, size), options);
}

AuditReport auditBuffer(const std::vector<uint8_t>& image,
                        const AuditOptions& options) {
    return auditBuffer(image.data(), image.size(), options);
}

AuditReport auditCallback(uint64_t image_size, ReadCallback callback,
                          const AuditOptions& options) {
    return auditReader(std::make_shared<CallbackReader>(image_size, std::move(callback)),
                       options);
}

} // namespace vmdk_audit
