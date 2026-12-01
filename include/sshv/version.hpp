#ifndef SSHV_VERSION_HPP
#define SSHV_VERSION_HPP

#include "sshv/error.hpp"
#include "sshv/byte_io.hpp"

#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

namespace sshv {

struct VersionConfig {
    // Maximum length of any single identification/prelude line (bytes).
    std::size_t maxLineLength = kMaxVersionLineLength;
    // Maximum number of non-protocol lines allowed before the version line.
    std::size_t maxPreludeLines = kDefaultMaxPreludeLines;
    // Maximum total bytes buffered while scanning the version exchange.
    std::size_t maxPreludeBytes = kDefaultMaxPreludeBytes;
};

struct VersionInfo {
    std::uint32_t major = 0;
    std::uint32_t minor = 0;
    // Raw identification line without the CR/LF terminator.
    std::string raw;
    // Software version token (and optional comments after the first space).
    std::string software;
    // True only for the mandated SSH-2.0 protocol.
    bool isSsh2 = false;
};

// Strictly parse one identification line, e.g. "SSH-2.0-OpenSSH_9.6".
// The line must not contain its line terminator.
Error parseVersionLine(std::string_view line, const VersionConfig& config, VersionInfo& out);
Error parseVersionLine(std::string_view line, VersionInfo& out);

// Streaming scanner for the SSH version exchange. It accepts arbitrary TCP
// segments, tolerates a bounded number of prelude (compatibility/garbage)
// lines, and stops at the SSH identification line. Any bytes following the
// version line terminator are exposed through tail() for the binary framer.
class VersionScanner {
public:
    enum class Status { NeedMore, Ready, Failed };

    explicit VersionScanner(VersionConfig config = VersionConfig{});

    void feed(ByteView bytes);
    Status poll(VersionInfo& out);

    Error error() const { return error_; }
    // Offset of the byte immediately after the version line terminator.
    std::size_t consumed() const { return consumed_; }
    // Unconsumed bytes inside the internal buffer (valid until clear/feed).
    ByteView tail() const;
    void clear();

    const VersionConfig& config() const { return config_; }

private:
    void fail(Error error);

    VersionConfig config_;
    std::vector<std::uint8_t> buffer_;
    std::size_t lineStart_ = 0;
    std::size_t preludeLineCount_ = 0;
    std::size_t consumed_ = 0;
    bool ready_ = false;
    Error error_ = Error::Ok;
    VersionInfo cachedVersion_;
};

}  // namespace sshv

#endif  // SSHV_VERSION_HPP
