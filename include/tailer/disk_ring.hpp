#pragma once

#include "tailer/file_util.hpp"

#include <cstdint>
#include <cstring>
#include <memory>
#include <stdexcept>
#include <string>
#include <vector>

namespace tailer {

/// Block-device-like storage for the disk ring tier. The library ships two
/// implementations: an in-memory "simulated disk" for deterministic tests and
/// a real POSIX file-backed store for production spooling.
class IDiskStore {
public:
    virtual ~IDiskStore() = default;

    virtual std::uint64_t capacity() const = 0;
    virtual bool readAt(std::uint64_t offset, void* dst, std::size_t length) = 0;
    virtual bool writeAt(std::uint64_t offset, const void* src,
                         std::size_t length) = 0;
    virtual bool flush() = 0;
};

/// Simulated disk: a fixed-capacity byte array with bounds-checked IO.
class MemoryDiskStore final : public IDiskStore {
public:
    explicit MemoryDiskStore(std::uint64_t capacityBytes)
        : storage_(static_cast<std::size_t>(capacityBytes)) {}

    std::uint64_t capacity() const override {
        return static_cast<std::uint64_t>(storage_.size());
    }

    bool readAt(std::uint64_t offset, void* dst, std::size_t length) override {
        if (offset > capacity() || length > capacity() - offset) return false;
        std::memcpy(dst, storage_.data() + static_cast<std::size_t>(offset), length);
        return true;
    }

    bool writeAt(std::uint64_t offset, const void* src, std::size_t length) override {
        if (offset > capacity() || length > capacity() - offset) return false;
        std::memcpy(storage_.data() + static_cast<std::size_t>(offset), src, length);
        return true;
    }

    bool flush() override { return true; }

private:
    std::vector<unsigned char> storage_;
};

/// Real file-backed disk store (spool ring file in the state directory).
class FileDiskStore final : public IDiskStore {
public:
    FileDiskStore(const std::string& path, std::uint64_t capacityBytes) {
        fd_ = ::open(path.c_str(), O_RDWR | O_CREAT | O_CLOEXEC, 0644);
        if (fd_ < 0) {
            throw std::system_error(errno, std::generic_category(),
                                    "open spool failed: " + path);
        }
        if (::ftruncate(fd_, static_cast<off_t>(capacityBytes)) != 0) {
            int saved = errno;
            ::close(fd_);
            throw std::system_error(saved, std::generic_category(),
                                    "ftruncate spool failed: " + path);
        }
        capacity_ = capacityBytes;
    }

    ~FileDiskStore() override {
        if (fd_ >= 0) ::close(fd_);
    }

    FileDiskStore(const FileDiskStore&) = delete;
    FileDiskStore& operator=(const FileDiskStore&) = delete;

    std::uint64_t capacity() const override { return capacity_; }

    bool readAt(std::uint64_t offset, void* dst, std::size_t length) override {
        auto* out = static_cast<unsigned char*>(dst);
        std::size_t done = 0;
        while (done < length) {
            ssize_t n = ::pread(fd_, out + done, length - done,
                                static_cast<off_t>(offset + done));
            if (n < 0) {
                if (errno == EINTR) continue;
                return false;
            }
            if (n == 0) break;
            done += static_cast<std::size_t>(n);
        }
        return done == length;
    }

    bool writeAt(std::uint64_t offset, const void* src, std::size_t length) override {
        const auto* in = static_cast<const unsigned char*>(src);
        std::size_t done = 0;
        while (done < length) {
            ssize_t n = ::pwrite(fd_, in + done, length - done,
                                 static_cast<off_t>(offset + done));
            if (n < 0) {
                if (errno == EINTR) continue;
                return false;
            }
            if (n == 0) return false;
            done += static_cast<std::size_t>(n);
        }
        return true;
    }

    bool flush() override { return ::fsync(fd_) == 0; }

private:
    int fd_ = -1;
    std::uint64_t capacity_ = 0;
};

namespace detail {

constexpr std::size_t kDiskRingHeaderBytes = 128;
constexpr std::uint32_t kDiskRingMagic = 0x54524E47U;  // "TRNG"
constexpr std::uint32_t kDiskRingVersion = 1U;
constexpr std::size_t kSlotLengthField = 4U;

inline void putU32LE(unsigned char* p, std::uint32_t value) {
    p[0] = static_cast<unsigned char>(value & 0xFFU);
    p[1] = static_cast<unsigned char>((value >> 8) & 0xFFU);
    p[2] = static_cast<unsigned char>((value >> 16) & 0xFFU);
    p[3] = static_cast<unsigned char>((value >> 24) & 0xFFU);
}

inline std::uint32_t getU32LE(const unsigned char* p) {
    return static_cast<std::uint32_t>(p[0]) |
           (static_cast<std::uint32_t>(p[1]) << 8) |
           (static_cast<std::uint32_t>(p[2]) << 16) |
           (static_cast<std::uint32_t>(p[3]) << 24);
}

inline void putU64LE(unsigned char* p, std::uint64_t value) {
    for (std::size_t i = 0; i < 8U; ++i) {
        p[i] = static_cast<unsigned char>((value >> (8U * i)) & 0xFFU);
    }
}

inline std::uint64_t getU64LE(const unsigned char* p) {
    std::uint64_t value = 0;
    for (std::size_t i = 0; i < 8U; ++i) {
        value |= static_cast<std::uint64_t>(p[i]) << (8U * i);
    }
    return value;
}

}  // namespace detail

/// Persistent fixed-slot circular ring of length-framed records on top of an
/// IDiskStore. The ring header (including read/write slots and count) is
/// persisted on every mutation, so reopening the same store recovers the
/// unconsumed records.
class DiskRingBuffer {
public:
    DiskRingBuffer(std::shared_ptr<IDiskStore> store, std::size_t slotCount,
                    std::size_t slotBytes)
        : store_(std::move(store)),
          slotCount_(slotCount == 0U ? 1U : slotCount),
          slotBytes_(slotBytes),
          dataStart_(detail::kDiskRingHeaderBytes) {
        if (slotBytes_ <= detail::kSlotLengthField) {
            throw std::invalid_argument("disk ring slotBytes too small");
        }
        std::uint64_t required =
            dataStart_ + static_cast<std::uint64_t>(slotCount_) *
                             static_cast<std::uint64_t>(slotBytes_);
        if (!store_ || store_->capacity() < required) {
            throw std::invalid_argument("disk store capacity smaller than ring geometry");
        }
        loadOrInitHeader();
    }

    bool push(const std::string& record) {
        if (count_ == slotCount_) return false;
        if (record.size() > slotBytes_ - detail::kSlotLengthField) return false;
        std::uint64_t slotOffset = slotOffsetOf(writeSlot_);
        unsigned char lengthField[detail::kSlotLengthField];
        detail::putU32LE(lengthField, static_cast<std::uint32_t>(record.size()));
        if (!store_->writeAt(slotOffset, lengthField, sizeof(lengthField))) return false;
        if (!record.empty() &&
            !store_->writeAt(slotOffset + detail::kSlotLengthField,
                             record.data(), record.size())) {
            return false;
        }
        writeSlot_ = (writeSlot_ + 1U) % slotCount_;
        ++count_;
        return saveHeader();
    }

    bool pop(std::string& record) {
        if (count_ == 0U) return false;
        std::uint64_t slotOffset = slotOffsetOf(readSlot_);
        unsigned char lengthField[detail::kSlotLengthField]{};
        if (!store_->readAt(slotOffset, lengthField, sizeof(lengthField))) return false;
        std::uint32_t length = detail::getU32LE(lengthField);
        if (length > slotBytes_ - detail::kSlotLengthField) return false;
        record.resize(static_cast<std::size_t>(length));
        if (length > 0U &&
            !store_->readAt(slotOffset + detail::kSlotLengthField,
                            record.data(), record.size())) {
            return false;
        }
        // Clear the length field so stale data cannot be mistaken for a record.
        unsigned char zero[detail::kSlotLengthField]{};
        store_->writeAt(slotOffset, zero, sizeof(zero));
        readSlot_ = (readSlot_ + 1U) % slotCount_;
        --count_;
        return saveHeader();
    }

    std::size_t size() const { return count_; }
    std::size_t capacity() const { return slotCount_; }
    bool empty() const { return count_ == 0U; }

private:
    std::uint64_t slotOffsetOf(std::size_t slot) const {
        return dataStart_ + static_cast<std::uint64_t>(slot) *
                                 static_cast<std::uint64_t>(slotBytes_);
    }

    void loadOrInitHeader() {
        unsigned char header[64]{};
        bool readOk = store_->readAt(0, header, sizeof(header));
        if (readOk && detail::getU32LE(header + 0) == detail::kDiskRingMagic &&
            detail::getU32LE(header + 4) == detail::kDiskRingVersion &&
            detail::getU64LE(header + 8) == slotBytes_ &&
            detail::getU64LE(header + 16) == slotCount_) {
            readSlot_ = static_cast<std::size_t>(detail::getU64LE(header + 24));
            writeSlot_ = static_cast<std::size_t>(detail::getU64LE(header + 32));
            count_ = static_cast<std::size_t>(detail::getU64LE(header + 40));
            if (readSlot_ >= slotCount_ || writeSlot_ >= slotCount_ ||
                count_ > slotCount_) {
                throw std::runtime_error("disk ring header corrupt");
            }
            return;
        }
        readSlot_ = 0;
        writeSlot_ = 0;
        count_ = 0;
        saveHeader();
    }

    bool saveHeader() {
        unsigned char header[64]{};
        detail::putU32LE(header + 0, detail::kDiskRingMagic);
        detail::putU32LE(header + 4, detail::kDiskRingVersion);
        detail::putU64LE(header + 8, static_cast<std::uint64_t>(slotBytes_));
        detail::putU64LE(header + 16, static_cast<std::uint64_t>(slotCount_));
        detail::putU64LE(header + 24, static_cast<std::uint64_t>(readSlot_));
        detail::putU64LE(header + 32, static_cast<std::uint64_t>(writeSlot_));
        detail::putU64LE(header + 40, static_cast<std::uint64_t>(count_));
        if (!store_->writeAt(0, header, sizeof(header))) return false;
        return store_->flush();
    }

    std::shared_ptr<IDiskStore> store_;
    std::size_t slotCount_;
    std::size_t slotBytes_;
    std::uint64_t dataStart_;
    std::size_t readSlot_ = 0;
    std::size_t writeSlot_ = 0;
    std::size_t count_ = 0;
};

}  // namespace tailer
