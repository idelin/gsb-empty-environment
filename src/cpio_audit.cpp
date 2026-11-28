#include "cpio_audit/cpio_audit.hpp"

#include <algorithm>
#include <deque>
#include <map>
#include <unordered_map>

namespace cpio_audit {
namespace {

// ---- CPIO SVR4 newc/crc layout constants ---------------------------------

constexpr std::size_t kHeaderSize = 110;
constexpr std::size_t kFieldWidth = 8;
constexpr std::size_t kFieldCount = 13;
constexpr const char* kMagicNewc = "070701";
constexpr const char* kMagicCrc = "070702";
constexpr const char* kTrailerName = "TRAILER!!!";
constexpr unsigned kMaxSymlinkExpansions = 40;

// mode / S_IFMT values (octal constants as used by the CPIO specification).
constexpr std::uint32_t kTypeMask = 0170000;
constexpr std::uint32_t kTypeFifo = 0010000;
constexpr std::uint32_t kTypeChar = 0020000;
constexpr std::uint32_t kTypeDir = 0040000;
constexpr std::uint32_t kTypeBlock = 0060000;
constexpr std::uint32_t kTypeReg = 0100000;
constexpr std::uint32_t kTypeSymlink = 0120000;
constexpr std::uint32_t kTypeSocket = 0140000;
constexpr std::uint32_t kSetUid = 04000;
constexpr std::uint32_t kSetGid = 02000;
constexpr std::uint32_t kPrivilegedMask = kSetUid | kSetGid;

struct ParsedHeader {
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
    std::uint32_t namesize{0};
    std::uint32_t check{0};
    bool crc_format{false};
};

struct VfsNode {
    std::uint32_t mode{0};
    std::uint32_t type{0};
    std::string symlink_target;
};

struct HardlinkKey {
    std::uint32_t devmajor{0};
    std::uint32_t devminor{0};
    std::uint32_t ino{0};

    bool operator==(const HardlinkKey& other) const {
        return devmajor == other.devmajor && devminor == other.devminor &&
               ino == other.ino;
    }
};

struct HardlinkKeyHash {
    std::size_t operator()(const HardlinkKey& key) const {
        std::size_t h = static_cast<std::size_t>(key.devmajor);
        h = h * 1000003u ^ static_cast<std::size_t>(key.devminor);
        h = h * 1000003u ^ static_cast<std::size_t>(key.ino);
        return h;
    }
};

struct HardlinkGroup {
    std::uint32_t mode{0};
    std::uint32_t nlink{0};
    std::size_t member_count{0};
    std::size_t data_member_count{0};
    std::size_t last_data_member_order{0};
    bool touches_protected{false};
    bool touches_writable{false};
    bool mode_conflict{false};
    bool nlink_conflict{false};
};

enum class ResolveStatus { kOk, kEscape, kLoop };

struct ResolveResult {
    ResolveStatus status{ResolveStatus::kOk};
    std::string path;
};

std::size_t Align4(std::size_t value) {
    return (value + 3u) & ~static_cast<std::size_t>(3);
}

bool IsHexDigit(std::uint8_t byte) {
    return (byte >= '0' && byte <= '9') || (byte >= 'a' && byte <= 'f') ||
           (byte >= 'A' && byte <= 'F');
}

int HexValue(std::uint8_t byte) {
    if (byte >= '0' && byte <= '9') {
        return static_cast<int>(byte - '0');
    }
    if (byte >= 'a' && byte <= 'f') {
        return static_cast<int>(byte - 'a' + 10);
    }
    return static_cast<int>(byte - 'A' + 10);
}

// Parses exactly 8 ASCII hex characters. Any non-hex byte (space, symbol,
// NUL, high-bit byte, ...) is rejected.
bool ParseHex8(const std::uint8_t* bytes, std::uint32_t& value) {
    std::uint32_t accumulator = 0;
    for (std::size_t i = 0; i < kFieldWidth; ++i) {
        std::uint8_t byte = bytes[i];
        if (!IsHexDigit(byte)) {
            return false;
        }
        accumulator = (accumulator << 4) |
                      static_cast<std::uint32_t>(HexValue(byte));
    }
    value = accumulator;
    return true;
}

bool MagicEquals(const std::uint8_t* bytes, const char* magic) {
    for (std::size_t i = 0; i < 6; ++i) {
        if (bytes[i] != static_cast<std::uint8_t>(magic[i])) {
            return false;
        }
    }
    return true;
}

std::vector<std::string> SplitPath(const std::string& path) {
    std::vector<std::string> components;
    std::string current;
    for (char raw : path) {
        if (raw == '/') {
            if (!current.empty()) {
                components.push_back(current);
                current.clear();
            }
        } else {
            current.push_back(raw);
        }
    }
    if (!current.empty()) {
        components.push_back(current);
    }
    return components;
}

bool HasParentTraversal(const std::vector<std::string>& components) {
    return std::any_of(components.begin(), components.end(),
                       [](const std::string& component) {
                           return component == "..";
                       });
}

std::string JoinPath(const std::vector<std::string>& components) {
    std::string result;
    for (const std::string& component : components) {
        result.push_back('/');
        result += component;
    }
    if (result.empty()) {
        return "/";
    }
    return result;
}

// Prefix match used by directory based policy lists: `path` equals
// `prefix` or lies inside it (prefix + "/...").
bool PathHasPrefix(const std::string& path, const std::string& prefix) {
    if (path == prefix) {
        return true;
    }
    if (path.size() > prefix.size() &&
        path.compare(0, prefix.size(), prefix) == 0 &&
        path[prefix.size()] == '/') {
        return true;
    }
    return false;
}

bool MatchPattern(const std::string& path, const std::string& pattern) {
    if (pattern.size() >= 2 &&
        pattern.compare(pattern.size() - 2, 2, "/*") == 0) {
        return PathHasPrefix(path, pattern.substr(0, pattern.size() - 2));
    }
    return path == pattern;
}

// Resolves an absolute path against the current virtual file system,
// expanding symbolic links POSIX style. Escapes above the root and symlink
// loops are reported rather than silently clamped.
ResolveResult ResolvePath(const std::string& absolute_path,
                          const std::map<std::string, VfsNode>& vfs) {
    std::deque<std::string> pending;
    for (const std::string& component : SplitPath(absolute_path)) {
        if (component != ".") {
            pending.push_back(component);
        }
    }

    std::vector<std::string> work;
    unsigned expansions = 0;

    while (!pending.empty()) {
        std::string component = pending.front();
        pending.pop_front();

        if (component == "..") {
            if (work.empty()) {
                return {ResolveStatus::kEscape, "/"};
            }
            work.pop_back();
            continue;
        }

        std::string candidate = JoinPath(work);
        if (candidate == "/") {
            candidate.clear();
        }
        candidate.push_back('/');
        candidate += component;

        auto it = vfs.find(candidate);
        if (it != vfs.end() && it->second.type == kTypeSymlink) {
            ++expansions;
            if (expansions > kMaxSymlinkExpansions) {
                return {ResolveStatus::kLoop, candidate};
            }
            const std::string& target = it->second.symlink_target;
            std::vector<std::string> target_components = SplitPath(target);
            if (!target.empty() && target[0] == '/') {
                work.clear();
            }
            for (auto reverse_it = target_components.rbegin();
                 reverse_it != target_components.rend(); ++reverse_it) {
                pending.push_front(*reverse_it);
            }
            continue;
        }

        work.push_back(component);
    }

    return {ResolveStatus::kOk, JoinPath(work)};
}

class Auditor {
public:
    Auditor(const std::uint8_t* data, std::size_t size, AuditConfig config)
        : data_(data), size_(size), config_(std::move(config)) {}

    AuditResult Run() {
        if (size_ < kHeaderSize) {
            AddFatal(Code::kTruncated, 0, "",
                     "archive smaller than a single CPIO header");
            return result_;
        }

        std::size_t offset = 0;
        while (offset < size_) {
            ++result_.segment_count;
            std::size_t segment_start = offset;
            offset = ParseSegment(offset);
            if (fatal_) {
                return result_;
            }
            if (!segment_has_trailer_) {
                AddFatal(Code::kBadTrailer, segment_start, "",
                         "segment is missing its TRAILER!!! terminator");
                return result_;
            }
            segment_has_trailer_ = false;
            if (offset == size_) {
                break;
            }
        }

        FinalizeHardlinks();
        return result_;
    }

private:
    const std::uint8_t* data_;
    std::size_t size_;
    AuditConfig config_;
    AuditResult result_;
    std::map<std::string, VfsNode> vfs_;
    std::unordered_map<HardlinkKey, HardlinkGroup, HardlinkKeyHash> hardlinks_;
    std::size_t entry_order_{0};
    bool fatal_{false};
    bool segment_has_trailer_{false};

    void AddFinding(Severity severity, Code code, std::size_t offset,
                    std::string path, std::string detail) {
        result_.findings.push_back(
            Finding{severity, code, offset, std::move(path), std::move(detail)});
    }

    void AddFatal(Code code, std::size_t offset, std::string path,
                  std::string detail) {
        AddFinding(Severity::kError, code, offset, std::move(path),
                   std::move(detail));
        fatal_ = true;
    }

    // Parses one CPIO segment starting at `offset`, returning the offset of
    // the next concatenated segment (or the end of the blob).
    std::size_t ParseSegment(std::size_t offset) {
        bool trailer_seen = false;

        while (!trailer_seen) {
            if (size_ - offset < kHeaderSize) {
                AddFatal(Code::kTruncated, offset, "", "truncated CPIO header");
                return offset;
            }
            if (!MagicEquals(data_ + offset, kMagicNewc) &&
                !MagicEquals(data_ + offset, kMagicCrc)) {
                AddFatal(Code::kBadMagic, offset, "",
                         "expected 070701/070702 CPIO magic");
                return offset;
            }

            ParsedHeader header;
            std::size_t field_offset = offset + 6;
            std::uint32_t* fields[kFieldCount] = {
                &header.ino,       &header.mode,      &header.uid,
                &header.gid,       &header.nlink,     &header.mtime,
                &header.filesize,  &header.devmajor,  &header.devminor,
                &header.rdevmajor, &header.rdevminor, &header.namesize,
                &header.check,
            };
            for (std::uint32_t* field : fields) {
                if (!ParseHex8(data_ + field_offset, *field)) {
                    AddFatal(Code::kBadHexField, offset, "",
                             "header field contains non-hexadecimal bytes");
                    return offset;
                }
                field_offset += kFieldWidth;
            }
            header.crc_format = MagicEquals(data_ + offset, kMagicCrc);

            if (header.namesize < 1) {
                AddFatal(Code::kBadName, offset, "",
                         "namesize must be at least 1 for the NUL terminator");
                return offset;
            }

            std::size_t name_start = offset + kHeaderSize;
            std::size_t name_end = name_start + header.namesize;
            if (name_end > size_) {
                AddFatal(Code::kTruncated, offset, "", "truncated file name");
                return offset;
            }

            const std::uint8_t* name_bytes = data_ + name_start;
            if (name_bytes[header.namesize - 1] != 0) {
                AddFatal(Code::kBadName, offset, "",
                         "file name is not NUL terminated");
                return offset;
            }
            for (std::uint32_t i = 0; i + 1 < header.namesize; ++i) {
                if (name_bytes[i] == 0) {
                    AddFatal(Code::kBadName, offset, "",
                             "file name contains an embedded NUL");
                    return offset;
                }
            }

            std::size_t padded_name_end = Align4(name_end);
            if (padded_name_end > size_) {
                AddFatal(Code::kTruncated, offset, "",
                         "truncated header/name padding");
                return offset;
            }
            for (std::size_t pad = name_end; pad < padded_name_end; ++pad) {
                if (data_[pad] != 0) {
                    AddFatal(Code::kBadPadding, offset, "",
                             "header/name alignment padding must be zero");
                    return offset;
                }
            }

            std::size_t data_start = padded_name_end;
            std::size_t data_end = data_start + header.filesize;
            if (data_end > size_) {
                AddFatal(Code::kTruncated, offset, "", "truncated file body");
                return offset;
            }
            std::size_t padded_data_end = Align4(data_end);
            if (padded_data_end > size_) {
                AddFatal(Code::kTruncated, offset, "",
                         "truncated body alignment padding");
                return offset;
            }
            for (std::size_t pad = data_end; pad < padded_data_end; ++pad) {
                if (data_[pad] != 0) {
                    AddFatal(Code::kBadPadding, offset, "",
                             "body alignment padding must be zero");
                    return offset;
                }
            }

            std::string raw_name(
                reinterpret_cast<const char*>(name_bytes),
                static_cast<std::size_t>(header.namesize) - 1u);

            if (raw_name == kTrailerName) {
                if (header.filesize != 0) {
                    AddFatal(Code::kBadTrailer, offset, raw_name,
                             "TRAILER!!! must carry filesize == 0");
                    return offset;
                }
                trailer_seen = true;
                segment_has_trailer_ = true;
                offset = padded_data_end;
                break;
            }

            if (header.nlink == 0) {
                AddFinding(Severity::kError, Code::kInvalidField, offset,
                           raw_name, "nlink must be greater than zero");
            }

            std::uint32_t entry_type = header.mode & kTypeMask;
            if (!IsKnownType(entry_type)) {
                AddFinding(Severity::kError, Code::kUnsupportedEntryType,
                           offset, raw_name,
                           "mode does not name a supported CPIO entry type");
            }

            if (header.crc_format) {
                std::uint32_t computed = ComputeCrc(data_ + data_start,
                                                     header.filesize);
                if (computed != header.check) {
                    AddFinding(Severity::kError, Code::kCrcMismatch, offset,
                               raw_name,
                               "070702 checksum does not match body byte sum");
                }
            }

            ProcessEntry(header, raw_name, offset);
            offset = padded_data_end;
        }

        if (!fatal_) {
            offset = SkipTrailerPadding(offset);
        }
        return offset;
    }

    // After TRAILER!!! the kernel pads the segment up to the next 4 byte
    // boundary (and early initramfs code may add larger zero runs). Any
    // non-zero byte that does not start another CPIO segment is smuggled
    // garbage and must be rejected.
    std::size_t SkipTrailerPadding(std::size_t offset) {
        std::size_t scan = offset;
        while (scan < size_) {
            if (data_[scan] == 0) {
                ++scan;
                continue;
            }
            if (size_ - scan >= kHeaderSize &&
                (MagicEquals(data_ + scan, kMagicNewc) ||
                 MagicEquals(data_ + scan, kMagicCrc))) {
                return scan;
            }
            AddFatal(Code::kGarbageAfterTrailer, scan, "",
                     "non-zero padding/garbage between concatenated segments");
            return scan;
        }
        return scan;
    }

    static bool IsKnownType(std::uint32_t type) {
        switch (type) {
            case kTypeFifo:
            case kTypeChar:
            case kTypeDir:
            case kTypeBlock:
            case kTypeReg:
            case kTypeSymlink:
            case kTypeSocket:
                return true;
            default:
                return false;
        }
    }

    static std::uint32_t ComputeCrc(const std::uint8_t* body,
                                    std::uint32_t filesize) {
        std::uint32_t sum = 0;
        for (std::uint32_t i = 0; i < filesize; ++i) {
            sum += static_cast<std::uint32_t>(body[i]);
        }
        return sum;
    }

    void ProcessEntry(const ParsedHeader& header, const std::string& raw_name,
                      std::size_t offset) {
        result_.entries.push_back(EntryInfo{
            header.crc_format,
            header.ino,
            header.mode,
            header.uid,
            header.gid,
            header.nlink,
            header.mtime,
            header.filesize,
            header.devmajor,
            header.devminor,
            header.rdevmajor,
            header.rdevminor,
            header.check,
        });

        std::string absolute_path = NormalizePath(raw_name);
        std::vector<std::string> components = SplitPath(absolute_path);

        bool traversal = HasParentTraversal(components);
        if (traversal) {
            AddFinding(Severity::kError, Code::kPathTraversal, offset,
                       absolute_path,
                       "entry name contains a '..' path traversal component");
        }

        std::uint32_t type = header.mode & kTypeMask;
        std::string symlink_target;
        if (type == kTypeSymlink) {
            symlink_target.assign(
                reinterpret_cast<const char*>(data_ +
                                               NameBodyStart(offset, header)),
                header.filesize);
            CheckSymlinkTarget(symlink_target, offset, absolute_path);
        }

        if (IsKnownType(type)) {
            AuditDevice(header, type, offset, absolute_path);
            AuditPrivileged(header, type, offset, absolute_path);
        }

        if (traversal || !IsKnownType(type)) {
            return;
        }

        ResolveResult resolved = ResolvePath(absolute_path, vfs_);
        if (resolved.status == ResolveStatus::kEscape) {
            AddFinding(Severity::kError, Code::kSymlinkEscape, offset,
                       absolute_path,
                       "path resolves outside the archive root via symlinks");
            return;
        }
        if (resolved.status == ResolveStatus::kLoop) {
            AddFinding(Severity::kError, Code::kSymlinkLoop, offset,
                       absolute_path, "symbolic link chain contains a loop");
            return;
        }

        InsertIntoVfs(header, type, resolved.path, symlink_target, offset);
        UpdateHardlinks(header, resolved.path);
    }

    static std::string NormalizePath(const std::string& raw_name) {
        if (!raw_name.empty() && raw_name[0] == '/') {
            return raw_name;
        }
        return std::string("/") + raw_name;
    }

    std::size_t NameBodyStart(std::size_t offset,
                              const ParsedHeader& header) const {
        std::size_t name_end = offset + kHeaderSize + header.namesize;
        return Align4(name_end);
    }

    // Symlink targets are checked eagerly against the current VFS so a
    // later lookup cannot escape the archive root.
    void CheckSymlinkTarget(const std::string& target, std::size_t offset,
                            const std::string& link_path) {
        std::string absolute_target = target;
        if (absolute_target.empty() || absolute_target[0] != '/') {
            absolute_target = ParentPath(link_path) + "/" + target;
        }
        ResolveResult resolved = ResolvePath(absolute_target, vfs_);
        if (resolved.status == ResolveStatus::kEscape) {
            AddFinding(Severity::kError, Code::kSymlinkEscape, offset,
                       link_path,
                       "symbolic link target resolves outside the root");
        } else if (resolved.status == ResolveStatus::kLoop) {
            AddFinding(Severity::kError, Code::kSymlinkLoop, offset,
                       link_path, "symbolic link target forms a loop");
        } else if (HasParentTraversal(SplitPath(absolute_target))) {
            AddFinding(Severity::kError, Code::kPathTraversal, offset,
                       link_path,
                       "symbolic link target contains a '..' traversal");
        }
    }

    static std::string ParentPath(const std::string& parent_candidate) {
        std::size_t slash = parent_candidate.find_last_of('/');
        if (slash == 0) {
            return "/";
        }
        return parent_candidate.substr(0, slash);
    }

    void InsertIntoVfs(const ParsedHeader& header, std::uint32_t type,
                       const std::string& resolved_path,
                       const std::string& symlink_target,
                       std::size_t offset) {
        auto existing = vfs_.find(resolved_path);
        if (existing != vfs_.end()) {
            if (existing->second.type == kTypeDir && type == kTypeSymlink) {
                AddFinding(Severity::kError, Code::kShadowHijack, offset,
                           resolved_path,
                           "existing directory replaced by a symbolic link");
            } else if (config_.IsCritical(resolved_path)) {
                AddFinding(Severity::kError, Code::kCriticalOverwrite, offset,
                           resolved_path,
                           "later segment silently overwrites a critical path");
            } else {
                AddFinding(Severity::kWarning, Code::kOverwrite, offset,
                           resolved_path,
                           "later segment overwrites an existing path");
            }
        }

        VfsNode node;
        node.mode = header.mode;
        node.type = type;
        if (type == kTypeSymlink) {
            node.symlink_target = symlink_target;
        }
        vfs_[resolved_path] = std::move(node);
    }

    void UpdateHardlinks(const ParsedHeader& header,
                         const std::string& resolved_path) {
        if (header.nlink <= 1) {
            return;
        }

        HardlinkKey key{header.devmajor, header.devminor, header.ino};
        HardlinkGroup& group = hardlinks_[key];
        if (group.member_count == 0) {
            group.mode = header.mode;
            group.nlink = header.nlink;
        } else {
            if (group.mode != header.mode) {
                group.mode_conflict = true;
            }
            if (group.nlink != header.nlink) {
                group.nlink_conflict = true;
            }
        }

        ++group.member_count;
        ++entry_order_;
        if (header.filesize != 0) {
            ++group.data_member_count;
            group.last_data_member_order = group.member_count;
        }
        if (config_.IsProtected(resolved_path)) {
            group.touches_protected = true;
        }
        if (config_.IsWritable(resolved_path)) {
            group.touches_writable = true;
        }
    }

    void FinalizeHardlinks() {
        for (const auto& item : hardlinks_) {
            const HardlinkKey& key = item.first;
            const HardlinkGroup& group = item.second;

            if (group.mode_conflict) {
                AddFinding(Severity::kError, Code::kHardlinkInconsistent, 0,
                           KeyPath(key),
                           "hardlink group members disagree on mode/type");
            }
            if (group.nlink_conflict) {
                AddFinding(Severity::kWarning, Code::kHardlinkInconsistent, 0,
                           KeyPath(key),
                           "hardlink group members disagree on nlink");
            }
            if (group.data_member_count > 1) {
                AddFinding(Severity::kError, Code::kHardlinkData, 0,
                           KeyPath(key),
                           "multiple hardlink members carry file data");
            } else if (group.data_member_count == 1 &&
                       group.last_data_member_order + 1 != group.member_count) {
                AddFinding(Severity::kError, Code::kHardlinkData, 0,
                           KeyPath(key),
                           "only the last hardlink member may carry data");
            }
            if (group.touches_protected && group.touches_writable) {
                AddFinding(Severity::kError, Code::kHardlinkZoneCross, 0,
                           KeyPath(key),
                           "hardlink aliases cross protected/writable zones");
            }
        }
    }

    static std::string KeyPath(const HardlinkKey& key) {
        return "dev=" + std::to_string(key.devmajor) + ":" +
               std::to_string(key.devminor) + " ino=" +
               std::to_string(key.ino);
    }

    void AuditDevice(const ParsedHeader& header, std::uint32_t type,
                     std::size_t offset, const std::string& path) {
        if (type != kTypeChar && type != kTypeBlock) {
            return;
        }
        bool block = type == kTypeBlock;
        for (const DeviceRule& rule : config_.device_whitelist) {
            if (rule.path == path && rule.block_device == block &&
                rule.major == header.rdevmajor &&
                rule.minor == header.rdevminor) {
                return;
            }
        }
        AddFinding(Severity::kError, Code::kDeviceNotWhitelisted, offset, path,
                   "block/character device node is not in the whitelist");
    }

    void AuditPrivileged(const ParsedHeader& header, std::uint32_t type,
                         std::size_t offset, const std::string& path) {
        if (type != kTypeReg) {
            return;
        }
        if ((header.mode & kPrivilegedMask) == 0) {
            return;
        }
        if (config_.IsPrivilegedAllowed(path)) {
            return;
        }
        AddFinding(Severity::kError, Code::kPrivilegedNotWhitelisted, offset,
                   path,
                   "SUID/SGID regular file is not in the whitelist");
    }

};  // class Auditor

}  // namespace

AuditConfig::AuditConfig() {
    critical_paths = {
        "/init", "/etc/*", "/sbin/*", "/bin/*", "/lib/*", "/lib64/*",
    };
    device_whitelist = {
        {"/dev/null", 1, 3, false},
        {"/dev/zero", 1, 5, false},
        {"/dev/full", 1, 7, false},
        {"/dev/random", 1, 8, false},
        {"/dev/urandom", 1, 9, false},
        {"/dev/tty", 5, 0, false},
        {"/dev/console", 5, 1, false},
    };
    privileged_whitelist = {};
    protected_dirs = {"/etc", "/sbin", "/bin", "/lib", "/lib64", "/boot",
                      "/root"};
    writable_dirs = {"/tmp", "/var/tmp", "/dev/shm", "/run", "/home"};
}

bool AuditConfig::IsCritical(const std::string& path) const {
    for (const std::string& pattern : critical_paths) {
        if (MatchPattern(path, pattern)) {
            return true;
        }
    }
    return false;
}

bool AuditConfig::IsPrivilegedAllowed(const std::string& path) const {
    for (const std::string& allowed : privileged_whitelist) {
        if (allowed == path) {
            return true;
        }
    }
    return false;
}

bool AuditConfig::IsProtected(const std::string& path) const {
    for (const std::string& prefix : protected_dirs) {
        if (PathHasPrefix(path, prefix)) {
            return true;
        }
    }
    return false;
}

bool AuditConfig::IsWritable(const std::string& path) const {
    for (const std::string& prefix : writable_dirs) {
        if (PathHasPrefix(path, prefix)) {
            return true;
        }
    }
    return false;
}

bool AuditResult::ok() const {
    return std::none_of(findings.begin(), findings.end(),
                        [](const Finding& finding) {
                            return finding.severity == Severity::kError;
                        });
}

bool AuditResult::has_code(Code code) const {
    return std::any_of(findings.begin(), findings.end(),
                       [code](const Finding& finding) {
                           return finding.code == code;
                       });
}

const Finding* AuditResult::find(Code code) const {
    for (const Finding& finding : findings) {
        if (finding.code == code) {
            return &finding;
        }
    }
    return nullptr;
}

AuditResult Audit(const std::uint8_t* data, std::size_t size,
                  const AuditConfig& cfg) {
    Auditor auditor(data, size, cfg);
    return auditor.Run();
}

AuditResult Audit(const std::string& blob, const AuditConfig& cfg) {
    return Audit(reinterpret_cast<const std::uint8_t*>(blob.data()),
                 blob.size(), cfg);
}

}  // namespace cpio_audit
