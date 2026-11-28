// SPDX-License-Identifier: MIT
//
// cpio_audit: embeddable security scanner for uncompressed SVR4 "newc"/"crc"
// CPIO archives as used by Linux initramfs images. Zero third-party
// dependencies, C++17, header + static library interface.

#ifndef CPIO_AUDIT_CPIO_AUDIT_HPP
#define CPIO_AUDIT_CPIO_AUDIT_HPP

#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

namespace cpio_audit {

// Severity of an audit finding.
enum class Severity {
    kWarning,
    kError,
};

// Machine readable identifiers for every condition the scanner reports.
enum class Code {
    // Structural / format errors (fatal: scanning of the stream stops).
    kTruncated,
    kBadMagic,
    kBadHexField,
    kBadName,
    kBadPadding,
    kBadTrailer,
    kGarbageAfterTrailer,
    kCrcMismatch,
    kUnsupportedEntryType,
    kInvalidField,

    // Policy / semantic findings.
    kPathTraversal,
    kSymlinkEscape,
    kSymlinkLoop,
    kCriticalOverwrite,
    kShadowHijack,
    kOverwrite,
    kHardlinkInconsistent,
    kHardlinkData,
    kHardlinkZoneCross,
    kDeviceNotWhitelisted,
    kPrivilegedNotWhitelisted,
};

// A single audit finding. `offset` is the byte offset of the offending entry
// header inside the supplied blob (zero for whole-stream findings).
struct Finding {
    Severity severity{Severity::kError};
    Code code{Code::kTruncated};
    std::size_t offset{0};
    std::string path;
    std::string detail;
};

// Subset of CPIO header fields that policy decisions rely on.
struct EntryInfo {
    bool crc_format{false};
    std::uint32_t ino{0};
    std::uint32_t mode{0};
    std::uint32_t uid{0};
    std::uint32_t gid{0};
    std::uint32_t nlink{0};
    std::uint32_t mtime{0};
    std::uint32_t filesize{0};
    std::uint32_t devmajor{0};
    std::uint32_t devminor{0};
    std::uint32_t rdevmajor{0};
    std::uint32_t rdevminor{0};
    std::uint32_t check{0};
};

// A device whitelist rule. Entries are matched on normalized path and
// (rdevmajor, rdevminor); the entry type must match the expected kind.
struct DeviceRule {
    std::string path;
    std::uint32_t major{0};
    std::uint32_t minor{0};
    bool block_device{false};  // false == character device
};

// Scanner policy. Default-constructing yields a hardened, usable default.
struct AuditConfig {
    // Critical paths protected against silent overwrite / shadow hijack.
    // A trailing '*' matches every path under the given directory prefix.
    std::vector<std::string> critical_paths;

    // Allowed character/block device nodes.
    std::vector<DeviceRule> device_whitelist;

    // Regular files that are legitimately SUID/SGID.
    std::vector<std::string> privileged_whitelist;

    // Directory prefixes considered protected security zones.
    std::vector<std::string> protected_dirs;

    // Directory prefixes considered writable/untrusted zones.
    std::vector<std::string> writable_dirs;

    AuditConfig();

    // Convenience: true if `path` matches an entry in critical_paths.
    bool IsCritical(const std::string& path) const;
    bool IsPrivilegedAllowed(const std::string& path) const;
    bool IsProtected(const std::string& path) const;
    bool IsWritable(const std::string& path) const;
};

struct AuditResult {
    std::vector<Finding> findings;
    std::vector<EntryInfo> entries;
    std::size_t segment_count{0};

    bool ok() const;
    bool has_code(Code code) const;
    const Finding* find(Code code) const;
};

// Audit an uncompressed CPIO blob. Never throws on malformed input: every
// structural problem is reported as an error finding. `cfg` may be omitted
// to use the hardened default policy.
AuditResult Audit(const std::uint8_t* data, std::size_t size,
                  const AuditConfig& cfg = AuditConfig{});

AuditResult Audit(const std::string& blob, const AuditConfig& cfg = AuditConfig{});

}  // namespace cpio_audit

#endif  // CPIO_AUDIT_CPIO_AUDIT_HPP
