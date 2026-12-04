#include "snapshot_scan/scanner.hpp"

#include "snapshot_scan/hardlinks.hpp"
#include "snapshot_scan/mount_policy.hpp"
#include "snapshot_scan/paths.hpp"
#include "snapshot_scan/sha256.hpp"

#include <algorithm>
#include <cerrno>
#include <sstream>
#include <utility>

namespace ss {

namespace {

class ScannerEngine {
public:
    ScannerEngine(IVfs& vfs, ScanConfig config, std::string root_arg)
        : vfs_(vfs), config_(std::move(config)), root_arg_(std::move(root_arg)) {}

    ScanResult run() {
        ScanResult result;
        Snapshot& snapshot = result.snapshot;
        snapshot.root_label = root_arg_;

        audit(AuditCode::ScanStarted, ScanStatus::Ok, std::string{},
              "scan started; one_file_system=" +
                  std::string(config_.one_file_system ? "true" : "false"),
              0);

        DirHandle root = DirHandle::invalid();
        FileStat root_stat{};
        int errno_value = 0;
        const ScanStatus root_status =
            vfs_.openRoot(root_arg_, root, root_stat, errno_value);
        if (root_status != ScanStatus::Ok || !root.valid()) {
            report_.completed = false;
            report_.terminal_status = root_status;
            audit(AuditCode::RootOpened, root_status, std::string{},
                  std::string("root anchor open failed: ") + toString(root_status),
                  errno_value);
            snapshot.audit = std::move(audits_);
            snapshot.report = report_;
            result.status = root_status;
            return result;
        }
        DirHandleGuard root_guard(vfs_, root);
        root_dev_ = root_stat.dev;
        snapshot.root_dev = root_dev_;

        audit(AuditCode::RootOpened, ScanStatus::Ok, std::string{},
              "root anchored dev=" + std::to_string(root_stat.dev) +
                  " ino=" + std::to_string(root_stat.ino) +
                  " mode=" + std::to_string(root_stat.mode),
              0);

        scanDirectory(root, std::string{}, 0U);

        snapshot.entries = std::move(entries_);
        snapshot.classes = buildHardlinkClasses(snapshot.entries);

        for (const HardlinkClass& cls : snapshot.classes) {
            ++report_.inode_class_count;
            if (cls.observed_link_count > 1U) {
                ++report_.hardlink_set_count;
                report_.hardlink_extra_link_count +=
                    static_cast<std::uint64_t>(cls.observed_link_count - 1U);
            }
        }

        report_.completed = true;
        report_.terminal_status = ScanStatus::Ok;
        audit(AuditCode::ScanFinished, ScanStatus::Ok, std::string{},
              "scan finished entries=" + std::to_string(report_.entry_count) +
                  " classes=" + std::to_string(report_.inode_class_count) +
                  " boundary_skips=" + std::to_string(report_.boundary_skip_count) +
                  " race_rejections=" + std::to_string(report_.race_rejection_count) +
                  " errors=" + std::to_string(report_.error_count),
              0);
        report_.audit_count = static_cast<std::uint64_t>(audits_.size());

        snapshot.audit = std::move(audits_);
        snapshot.report = report_;
        result.status = ScanStatus::Ok;
        return result;
    }

private:
    void audit(AuditCode code, ScanStatus status, std::string path,
               std::string detail, int errno_value) {
        AuditEvent event;
        event.seq = static_cast<std::uint64_t>(audits_.size()) + 1U;
        event.code = code;
        event.status = status;
        event.path = std::move(path);
        event.detail = std::move(detail);
        event.errno_value = errno_value;
        audits_.push_back(std::move(event));
    }

    void appendEntry(FileEntry entry) {
        ++report_.entry_count;
        switch (entry.kind) {
        case EntryKind::Directory: ++report_.directory_count; break;
        case EntryKind::Regular: ++report_.regular_count; break;
        case EntryKind::Symlink: ++report_.symlink_count; break;
        default: ++report_.other_count; break;
        }
        entries_.push_back(std::move(entry));
    }

    void scanDirectory(DirHandle dir, const std::string& rel_path,
                       std::uint32_t depth) {
        std::vector<std::string> names;
        int errno_value = 0;
        const ScanStatus list_status =
            vfs_.listChildren(dir, names, errno_value);
        if (list_status != ScanStatus::Ok) {
            ++report_.error_count;
            audit(AuditCode::ListDirectoryFailed, list_status, rel_path,
                  std::string("directory enumeration failed: ") +
                      toString(list_status),
                  errno_value);
            return;
        }
        std::sort(names.begin(), names.end());
        for (const std::string& name : names) {
            processChild(dir, rel_path, depth, name);
        }
    }

    void processChild(DirHandle parent, const std::string& rel_path,
                      std::uint32_t depth, const std::string& name) {
        const std::string child_path = joinPath(rel_path, name);

        if (!isSafeComponent(name, config_.max_name_bytes)) {
            ++report_.boundary_skip_count;
            audit(AuditCode::NameTooLong, ScanStatus::NameTooLong, child_path,
                  "component is empty, contains '/', '..', or exceeds " +
                      std::to_string(config_.max_name_bytes) + " bytes (actual " +
                      std::to_string(name.size()) + ")",
                  ENAMETOOLONG);
            return;
        }
        if (child_path.size() > config_.max_path_bytes) {
            ++report_.boundary_skip_count;
            audit(AuditCode::PathTooLong, ScanStatus::PathTooLong, child_path,
                  "logical path length " + std::to_string(child_path.size()) +
                      " exceeds limit " + std::to_string(config_.max_path_bytes),
                  ENAMETOOLONG);
            return;
        }

        FileStat stat;
        int errno_value = 0;
        const ScanStatus stat_status =
            vfs_.statChild(parent, name, stat, errno_value);
        if (stat_status != ScanStatus::Ok) {
            ++report_.error_count;
            audit(AuditCode::StatFailed, stat_status, child_path,
                  std::string("no-follow stat failed: ") +
                      toString(stat_status),
                  errno_value);
            return;
        }

        const EntryKind kind = kindFromMode(stat.mode);
        FileEntry entry;
        entry.path = child_path;
        entry.name = name;
        entry.kind = kind;
        entry.stat = stat;

        if (kind == EntryKind::Symlink) {
            std::string target;
            int link_errno = 0;
            const ScanStatus link_status =
                vfs_.readSymlink(parent, name, target, link_errno);
            if (link_status == ScanStatus::Ok) {
                entry.symlink_target = std::move(target);
            } else {
                ++report_.error_count;
                audit(AuditCode::ReadLinkFailed, link_status, child_path,
                      std::string("readlink failed: ") + toString(link_status),
                      link_errno);
            }
            if (config_.audit_symlinks) {
                audit(AuditCode::SymlinkNotTraversed, ScanStatus::Ok, child_path,
                      "symlink indexed as leaf; traversal refused; target=" +
                          entry.symlink_target,
                      0);
            }
            appendEntry(std::move(entry));
            return;
        }

        if (kind == EntryKind::Directory) {
            if (config_.one_file_system && stat.dev != root_dev_) {
                entry.descent_blocked = true;
                appendEntry(std::move(entry));
                ++report_.boundary_skip_count;
                audit(AuditCode::CrossDeviceBoundary,
                      ScanStatus::CrossDeviceBoundary, child_path,
                      "st_dev mutation root=" + std::to_string(root_dev_) +
                          " child=" + std::to_string(stat.dev) +
                          " (external mount / proc / sysfs / bind boundary); "
                          "descent truncated",
                      0);
                return;
            }

            if (config_.mount_policy != nullptr &&
                config_.mount_policy->isMountBoundary(root_arg_, child_path)) {
                entry.descent_blocked = true;
                appendEntry(std::move(entry));
                ++report_.boundary_skip_count;
                audit(AuditCode::MountPointBoundary,
                      ScanStatus::MountPointBoundary, child_path,
                      "path matched mount boundary policy; descent truncated",
                      0);
                return;
            }

            if (depth + 1U > config_.max_depth) {
                entry.descent_blocked = true;
                appendEntry(std::move(entry));
                ++report_.boundary_skip_count;
                audit(AuditCode::PathTooDeep, ScanStatus::PathTooDeep, child_path,
                      "directory depth " + std::to_string(depth + 1U) +
                          " exceeds max_depth " +
                          std::to_string(config_.max_depth),
                      0);
                return;
            }

            DirHandle child = DirHandle::invalid();
            FileStat opened_stat;
            int open_errno = 0;
            const ScanStatus open_status = vfs_.openChildDir(
                parent, name, child, opened_stat, open_errno);
            if (open_status != ScanStatus::Ok || !child.valid()) {
                if (open_status == ScanStatus::SymlinkLoop ||
                    open_errno == ELOOP) {
                    ++report_.race_rejection_count;
                    audit(AuditCode::RaceSymlinkHijack,
                          ScanStatus::RaceRejected, child_path,
                          "anchored directory open refused with ELOOP/"
                          "O_NOFOLLOW: child was swapped to a symlink during "
                          "the stat->open window; skip recorded",
                          open_errno);
                } else {
                    ++report_.error_count;
                    audit(AuditCode::OpenDirectoryFailed, open_status,
                          child_path,
                          std::string("anchored directory open failed: ") +
                              toString(open_status),
                          open_errno);
                }
                return;
            }
            DirHandleGuard child_guard(vfs_, child);

            if (opened_stat.dev != stat.dev || opened_stat.ino != stat.ino) {
                ++report_.race_mismatch_count;
                audit(AuditCode::RaceInodeMismatch, ScanStatus::InodeMismatch,
                      child_path,
                      "lstat identity dev=" + std::to_string(stat.dev) +
                          " ino=" + std::to_string(stat.ino) +
                          " differs from anchored handle dev=" +
                          std::to_string(opened_stat.dev) + " ino=" +
                          std::to_string(opened_stat.ino) +
                          "; indexing the anchored inode",
                      0);
            }
            entry.stat = opened_stat;
            appendEntry(std::move(entry));

            scanDirectory(child, child_path, depth + 1U);
            return;
        }

        if (kind == EntryKind::Regular) {
            if (config_.hash_regular_files) {
                std::vector<std::uint8_t> content;
                FileStat opened_stat;
                int read_errno = 0;
                const ScanStatus read_status = vfs_.readRegularFile(
                    parent, name, content, opened_stat, read_errno);
                if (read_status == ScanStatus::Ok) {
                    if (opened_stat.dev != stat.dev ||
                        opened_stat.ino != stat.ino) {
                        ++report_.race_mismatch_count;
                        audit(AuditCode::RaceInodeMismatch,
                              ScanStatus::InodeMismatch, child_path,
                              "regular identity changed between stat and open; "
                              "digest computed from anchored handle",
                              0);
                        entry.stat = opened_stat;
                    }
                    entry.digest_hex = Sha256::hex(content);
                    entry.content_digest_available = true;
                } else {
                    ++report_.error_count;
                    audit(AuditCode::ReadContentFailed, read_status, child_path,
                          std::string("regular content read failed: ") +
                              toString(read_status),
                          read_errno);
                }
            }
            appendEntry(std::move(entry));
            return;
        }

        appendEntry(std::move(entry));
    }

    IVfs& vfs_;
    ScanConfig config_;
    std::string root_arg_;
    DevId root_dev_ = 0;
    std::vector<FileEntry> entries_;
    std::vector<AuditEvent> audits_;
    ScanReport report_;
};

} // namespace

ScanResult scanTree(IVfs& vfs, std::string_view root_arg,
                    const ScanConfig& config) {
    ScannerEngine engine(vfs, config, std::string(root_arg));
    return engine.run();
}

std::string formatReport(const Snapshot& snapshot) {
    std::ostringstream out;
    const ScanReport& report = snapshot.report;
    out << "root=" << snapshot.root_label << " root_dev=" << snapshot.root_dev
        << '\n';
    out << "status=" << toString(report.terminal_status)
        << " completed=" << (report.completed ? "yes" : "no") << '\n';
    out << "entries=" << report.entry_count
        << " (dirs=" << report.directory_count
        << ", regular=" << report.regular_count
        << ", symlinks=" << report.symlink_count
        << ", other=" << report.other_count << ")\n";
    out << "inode_classes=" << report.inode_class_count
        << " hardlink_sets=" << report.hardlink_set_count
        << " extra_links=" << report.hardlink_extra_link_count << '\n';
    out << "audit_events=" << report.audit_count
        << " boundary_skips=" << report.boundary_skip_count
        << " race_rejections=" << report.race_rejection_count
        << " race_mismatches=" << report.race_mismatch_count
        << " errors=" << report.error_count << '\n';
    return out.str();
}

} // namespace ss
