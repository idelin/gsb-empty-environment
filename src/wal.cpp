#include "aries/wal.hpp"

#include <fcntl.h>
#include <unistd.h>

#include <algorithm>
#include <cerrno>
#include <cstring>

namespace aries {

namespace {

std::vector<uint8_t> readWholeFile(const std::string& path) {
    int fd = ::open(path.c_str(), O_RDONLY);
    if (fd < 0) {
        if (errno == ENOENT) {
            return {};
        }
        throw AriesError(std::string("cannot open WAL for scan: ") +
                         std::strerror(errno));
    }
    std::vector<uint8_t> data;
    uint8_t buffer[4096];
    for (;;) {
        ssize_t n = ::read(fd, buffer, sizeof(buffer));
        if (n < 0) {
            if (errno == EINTR) continue;
            ::close(fd);
            throw AriesError(std::string("cannot read WAL: ") +
                             std::strerror(errno));
        }
        if (n == 0) break;
        data.insert(data.end(), buffer, buffer + n);
    }
    ::close(fd);
    return data;
}

void writeAll(int fd, const uint8_t* data, size_t length) {
    size_t written = 0;
    while (written < length) {
        ssize_t n = ::write(fd, data + written, length - written);
        if (n < 0) {
            if (errno == EINTR) continue;
            throw AriesError(std::string("WAL write failed: ") +
                             std::strerror(errno));
        }
        if (n == 0) {
            throw AriesError("WAL write made no progress");
        }
        written += static_cast<size_t>(n);
    }
}

}  // namespace

std::vector<uint8_t> buildWalFrame(const std::vector<uint8_t>& payload) {
    std::vector<uint8_t> frame;
    frame.resize(kWalFrameHeaderSize + payload.size());
    storeLeU32(frame.data() + 0, kWalFrameMagic);
    storeLeU32(frame.data() + 4,
               checkedU32(payload.size(), "WAL payload length"));
    storeLeU32(frame.data() + 8, crc32Ieee(payload));
    if (!payload.empty()) {
        std::memcpy(frame.data() + kWalFrameHeaderSize, payload.data(),
                    payload.size());
    }
    return frame;
}

std::vector<LogRecord> scanWalFile(const std::string& path) {
    const std::vector<uint8_t> file = readWholeFile(path);
    std::vector<LogRecord> records;
    size_t offset = 0;
    while (offset + kWalFrameHeaderSize <= file.size()) {
        const uint8_t* header = file.data() + offset;
        const uint32_t magic = loadLeU32(header + 0);
        const uint32_t length = loadLeU32(header + 4);
        const uint32_t crc = loadLeU32(header + 8);
        if (magic != kWalFrameMagic) {
            break;
        }
        const size_t frame_end = offset + kWalFrameHeaderSize + length;
        if (frame_end > file.size()) {
            break;  // Torn tail frame.
        }
        const uint8_t* payload = file.data() + offset + kWalFrameHeaderSize;
        if (crc32Ieee(payload, length) != crc) {
            break;  // Corrupt tail; stop at the last valid frame.
        }
        auto record = deserializeLogRecord(payload, length);
        if (!record.has_value()) {
            break;
        }
        records.push_back(std::move(*record));
        offset = frame_end;
    }
    return records;
}

Wal::Wal(std::string path, bool fsync, CrashController* crash)
    : path_(std::move(path)), fsync_(fsync), crash_(crash) {
    openExisting();
    fd_ = ::open(path_.c_str(), O_WRONLY | O_CREAT | O_APPEND, 0644);
    if (fd_ < 0) {
        throw AriesError(std::string("cannot open WAL for append: ") +
                         std::strerror(errno));
    }
}

Wal::~Wal() {
    if (fd_ >= 0) {
        ::close(fd_);
        fd_ = -1;
    }
}

Wal::Wal(Wal&& other) noexcept
    : path_(std::move(other.path_)),
      fsync_(other.fsync_),
      crash_(other.crash_),
      fd_(other.fd_),
      next_lsn_(other.next_lsn_),
      records_(std::move(other.records_)) {
    other.fd_ = -1;
    other.next_lsn_ = kFirstLsn;
}

Wal& Wal::operator=(Wal&& other) noexcept {
    if (this != &other) {
        if (fd_ >= 0) ::close(fd_);
        path_ = std::move(other.path_);
        fsync_ = other.fsync_;
        crash_ = other.crash_;
        fd_ = other.fd_;
        next_lsn_ = other.next_lsn_;
        records_ = std::move(other.records_);
        other.fd_ = -1;
        other.next_lsn_ = kFirstLsn;
    }
    return *this;
}

void Wal::openExisting() {
    records_ = scanWalFile(path_);
    Lsn max_lsn = kInvalidLsn;
    for (const LogRecord& record : records_) {
        if (record.lsn > max_lsn) max_lsn = record.lsn;
    }
    next_lsn_ = (max_lsn == kInvalidLsn) ? kFirstLsn : max_lsn + 1U;
}

void Wal::writeFrame(const std::vector<uint8_t>& frame) {
    writeAll(fd_, frame.data(), frame.size());
    if (fsync_) {
        if (::fsync(fd_) != 0 && errno != EINVAL) {
            throw AriesError(std::string("WAL fsync failed: ") +
                             std::strerror(errno));
        }
    }
}

void Wal::sync() {
    if (fd_ >= 0 && fsync_) {
        if (::fsync(fd_) != 0) {
            throw AriesError(std::string("WAL fsync failed: ") +
                             std::strerror(errno));
        }
    }
}

Lsn Wal::append(LogRecord& record) {
    record.lsn = next_lsn_;
    ++next_lsn_;

    const std::vector<uint8_t> body = serializeLogRecord(record);
    const std::vector<uint8_t> frame = buildWalFrame(body);
    writeFrame(frame);

    records_.push_back(record);

    if (crash_ != nullptr) {
        crash_->emit(CrashEvent{CrashPoint::WalAppended, 0, record.lsn,
                                record.type, record.page_id});
    }
    return record.lsn;
}

const LogRecord* Wal::find(Lsn lsn) const {
    auto it = std::lower_bound(
        records_.begin(), records_.end(), lsn,
        [](const LogRecord& record, Lsn value) { return record.lsn < value; });
    if (it != records_.end() && it->lsn == lsn) {
        return &*it;
    }
    return nullptr;
}

}  // namespace aries
