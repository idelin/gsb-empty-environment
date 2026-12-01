#include "sshv/version.hpp"

#include <algorithm>
#include <cctype>

namespace sshv {

namespace {

bool isDigit(char c) {
    return c >= '0' && c <= '9';
}

bool isPrintableAscii(char c) {
    const auto value = static_cast<unsigned char>(c);
    return value >= 0x20u && value <= 0x7Eu;
}

// Parse a dotted decimal protocol version immediately after the "SSH-" prefix.
// Returns false when the expected digits/dot/dash structure is absent.
bool parseProtocolVersion(std::string_view line, std::size_t& pos,
                         std::uint32_t& major, std::uint32_t& minor) {
    auto readNumber = [&](std::uint32_t& value) -> bool {
        std::size_t digits = 0;
        value = 0;
        while (pos < line.size() && isDigit(line[pos])) {
            const std::uint32_t digit = static_cast<std::uint32_t>(line[pos] - '0');
            value = value * 10u + digit;
            ++pos;
            ++digits;
            // Protocol version components are tiny; reject runaway digit runs.
            if (digits > 3u) {
                return false;
            }
        }
        return digits > 0;
    };

    if (!readNumber(major)) {
        return false;
    }
    if (pos >= line.size() || line[pos] != '.') {
        return false;
    }
    ++pos;
    if (!readNumber(minor)) {
        return false;
    }
    if (pos >= line.size() || line[pos] != '-') {
        return false;
    }
    ++pos;  // consume the dash separating protocol version from software.
    return true;
}

}  // namespace

Error parseVersionLine(std::string_view line, const VersionConfig& config, VersionInfo& out) {
    if (line.size() > config.maxLineLength) {
        return Error::VersionLineTooLong;
    }
    if (line.size() < 4u || line.compare(0, 4, "SSH-") != 0) {
        return Error::VersionMalformed;
    }

    std::size_t pos = 4;
    std::uint32_t major = 0;
    std::uint32_t minor = 0;
    if (!parseProtocolVersion(line, pos, major, minor)) {
        return Error::VersionMalformed;
    }

    const std::string_view remainder = line.substr(pos);
    if (remainder.empty()) {
        return Error::VersionMalformed;
    }
    for (char c : remainder) {
        if (!isPrintableAscii(c)) {
            return Error::VersionMalformed;
        }
    }

    // SSH-1.x (including the SSH-1.99 compatibility indicator) must never be
    // accepted by an SSHv2-only verification point.
    if (major == 1u) {
        return Error::VersionDowngrade;
    }
    if (major != 2u || minor != 0u) {
        return Error::VersionMalformed;
    }

    std::string software(remainder);
    if (const std::size_t space = software.find(' '); space != std::string::npos) {
        software.resize(space);
    }
    if (software.empty()) {
        return Error::VersionMalformed;
    }

    out = VersionInfo{};
    out.major = major;
    out.minor = minor;
    out.raw = std::string(line);
    out.software = std::move(software);
    out.isSsh2 = true;
    return Error::Ok;
}

Error parseVersionLine(std::string_view line, VersionInfo& out) {
    return parseVersionLine(line, VersionConfig{}, out);
}

VersionScanner::VersionScanner(VersionConfig config) : config_(config) {}

void VersionScanner::feed(ByteView bytes) {
    if (error_ != Error::Ok || ready_) {
        return;
    }
    buffer_.insert(buffer_.end(), bytes.ptr, bytes.ptr + bytes.len);
}

void VersionScanner::fail(Error error) {
    error_ = error;
}

VersionScanner::Status VersionScanner::poll(VersionInfo& out) {
    if (error_ != Error::Ok) {
        return Status::Failed;
    }
    if (ready_) {
        out = cachedVersion_;
        return Status::Ready;
    }

    for (;;) {
        const auto begin = buffer_.begin() + static_cast<std::ptrdiff_t>(lineStart_);
        const auto lfIt = std::find(begin, buffer_.end(), static_cast<std::uint8_t>('\n'));

        if (lfIt == buffer_.end()) {
            // No complete line yet: bound the length of the partial line and
            // the total prelude buffer to defeat line-flood DoS.
            const std::size_t partialLength = buffer_.size() - lineStart_;
            if (partialLength > config_.maxLineLength) {
                fail(Error::VersionLineTooLong);
                return Status::Failed;
            }
            if (buffer_.size() > config_.maxPreludeBytes) {
                fail(Error::PreludeBufferTooLarge);
                return Status::Failed;
            }
            return Status::NeedMore;
        }

        const std::size_t lfOffset = static_cast<std::size_t>(lfIt - buffer_.begin());
        std::size_t lineEnd = lfOffset;
        if (lineEnd > lineStart_ && buffer_[lineEnd - 1] == static_cast<std::uint8_t>('\r')) {
            --lineEnd;
        }
        const std::string_view line(
            reinterpret_cast<const char*>(buffer_.data() + lineStart_),
            lineEnd - lineStart_);

        if (line.size() > config_.maxLineLength) {
            fail(Error::VersionLineTooLong);
            return Status::Failed;
        }

        if (line.size() >= 4u && line.compare(0, 4, "SSH-") == 0) {
            VersionInfo parsed;
            const Error result = parseVersionLine(line, config_, parsed);
            if (result != Error::Ok) {
                fail(result);
                return Status::Failed;
            }
            cachedVersion_ = std::move(parsed);
            ready_ = true;
            consumed_ = lfOffset + 1u;
            out = cachedVersion_;
            return Status::Ready;
        }

        // A non-protocol prelude line (compatibility banner or junk).
        ++preludeLineCount_;
        if (preludeLineCount_ > config_.maxPreludeLines) {
            fail(Error::TooManyPreludeLines);
            return Status::Failed;
        }
        lineStart_ = lfOffset + 1u;
        if (lineStart_ > config_.maxPreludeBytes) {
            fail(Error::PreludeBufferTooLarge);
            return Status::Failed;
        }
    }
}

ByteView VersionScanner::tail() const {
    if (consumed_ >= buffer_.size()) {
        return ByteView{};
    }
    return ByteView(buffer_.data() + consumed_, buffer_.size() - consumed_);
}

void VersionScanner::clear() {
    buffer_.clear();
    lineStart_ = 0;
    preludeLineCount_ = 0;
    consumed_ = 0;
    ready_ = false;
    error_ = Error::Ok;
    cachedVersion_ = VersionInfo{};
}

}  // namespace sshv
