#pragma once

#include <cstddef>
#include <cstdint>
#include <cstring>
#include <mutex>
#include <vector>

#include "raid5/crash.hpp"
#include "raid5/types.hpp"

namespace raid5 {

class BlockDevice {
public:
    virtual ~BlockDevice() = default;

    virtual std::size_t block_size() const = 0;
    virtual uint64_t block_count() const = 0;
    virtual void read_block(uint64_t lba, uint8_t* destination) const = 0;
    virtual void write_block(uint64_t lba, const uint8_t* source) = 0;
    virtual void flush() = 0;
    virtual bool is_online() const = 0;
    virtual void set_online(bool online) = 0;
    virtual void set_crash_injector(CrashInjector*) {}
};

class MemoryBlockDevice : public BlockDevice {
public:
    MemoryBlockDevice(uint64_t block_count, std::size_t block_size = 4096)
        : block_size_(block_size),
          block_count_(block_count),
          media_(static_cast<std::size_t>(block_count) * block_size) {
        if (block_size == 0 || block_count == 0) {
            throw RaidError("memory block device geometry must be non-zero");
        }
    }

    std::size_t block_size() const override { return block_size_; }
    uint64_t block_count() const override { return block_count_; }

    void read_block(uint64_t lba, uint8_t* destination) const override {
        if (lba >= block_count_) {
            throw RaidError("block LBA is outside the member device");
        }
        std::lock_guard<std::mutex> lock(mutex_);
        if (!online_) {
            throw RaidError("read from offline member device");
        }
        const std::size_t offset = static_cast<std::size_t>(lba) * block_size_;
        std::memcpy(destination, media_.data() + offset, block_size_);
    }

    void write_block(uint64_t lba, const uint8_t* source) override {
        if (!online_) {
            throw RaidError("write to offline member device");
        }
        if (lba >= block_count_) {
            throw RaidError("block LBA is outside the member device");
        }

        std::lock_guard<std::mutex> lock(mutex_);
        uint8_t* destination =
            media_.data() + static_cast<std::size_t>(lba) * block_size_;

        std::size_t prefix = 0;
        if (crash_ != nullptr &&
            crash_->partial_prefix(CrashPoint::MemberBlockPartial, block_size_, prefix)) {
            std::memcpy(destination, source, prefix);
            crash_->raise(CrashPoint::MemberBlockPartial, lba, prefix, block_size_);
        }

        std::memcpy(destination, source, block_size_);
        if (crash_ != nullptr) {
            crash_->hit(CrashPoint::MemberBlockWritten, lba);
        }
    }

    void flush() override {
        std::lock_guard<std::mutex> lock(mutex_);
        // The in-memory media is already the durable simulation target.
    }

    bool is_online() const override {
        std::lock_guard<std::mutex> lock(mutex_);
        return online_;
    }

    void set_online(bool online) override {
        std::lock_guard<std::mutex> lock(mutex_);
        online_ = online;
    }

    void set_crash_injector(CrashInjector* injector) override {
        std::lock_guard<std::mutex> lock(mutex_);
        crash_ = injector;
    }

    Bytes snapshot_block(uint64_t lba) const {
        Bytes block(block_size_);
        read_block(lba, block.data());
        return block;
    }

private:
    std::size_t block_size_;
    uint64_t block_count_;
    std::vector<uint8_t> media_;
    mutable std::mutex mutex_;
    bool online_ = true;
    CrashInjector* crash_ = nullptr;
};

}  // namespace raid5
