#include "snapshot_scan/path_guard.hpp"

#include "snapshot_scan/paths.hpp"

#include <algorithm>
#include <cerrno>
#include <deque>
#include <utility>

namespace ss {

namespace {

struct Frame {
    DirHandle handle;
    std::string logical;
    FileStat stat;
    bool owned = false;
};

} // namespace

bool isPathContained(std::string_view normalized_relative_path) {
    const PathParts parts = splitPath(normalized_relative_path);
    if (parts.absolute) {
        return false;
    }
    std::string normalized;
    return normalizeLogicalPath(normalized_relative_path, normalized);
}

ResolveOutcome resolveJailed(IVfs& vfs, DirHandle root, std::string_view path,
                             const ResolveOptions& options) {
    ResolveOutcome outcome;
    std::deque<std::string> queue;
    const PathParts input_parts = splitPath(path);
    for (const std::string& component : input_parts.components) {
        queue.push_back(component);
    }

    std::vector<Frame> stack;
    stack.push_back(Frame{root, std::string{}, FileStat{}, false});
    std::vector<std::pair<DevId, InoId>> seen_symlinks;
    std::uint64_t event_seq = 0;

    auto add_event = [&](AuditCode code, ScanStatus status, std::string event_path,
                        std::string detail, int errno_value) {
        AuditEvent event;
        event.seq = ++event_seq;
        event.code = code;
        event.status = status;
        event.path = std::move(event_path);
        event.detail = std::move(detail);
        event.errno_value = errno_value;
        outcome.trace.events.push_back(std::move(event));
    };

    // Close every handle owned by the resolver. When transfer_top is true the
    // final directory frame is handed to the caller instead of closed.
    auto close_owned_frames = [&](bool transfer_top) -> DirHandle {
        DirHandle transferred = DirHandle::invalid();
        for (std::size_t index = 0; index < stack.size(); ++index) {
            Frame& frame = stack[index];
            if (!frame.owned) {
                continue;
            }
            const bool is_top = (index + 1U == stack.size());
            if (transfer_top && is_top) {
                transferred = frame.handle;
                frame.owned = false; // ownership moved to outcome
                continue;
            }
            vfs.closeDir(frame.handle);
            frame.handle = DirHandle::invalid();
        }
        return transferred;
    };

    auto fail = [&](ScanStatus status) -> ResolveOutcome {
        close_owned_frames(false);
        outcome.status = status;
        return outcome;
    };

    while (!queue.empty()) {
        const std::string component = queue.front();
        queue.pop_front();

        if (component == ".") {
            continue;
        }

        if (component == "..") {
            if (stack.size() == 1U) {
                add_event(AuditCode::SymlinkEscapeRejected,
                          ScanStatus::SymlinkEscape, stack.back().logical,
                          "component '..' would escape the anchored root", EXDEV);
                return fail(ScanStatus::SymlinkEscape);
            }
            vfs.closeDir(stack.back().handle);
            stack.pop_back();
            continue;
        }

        if (component.size() > options.max_name_bytes) {
            const std::string candidate = joinPath(stack.back().logical, component);
            add_event(AuditCode::NameTooLong, ScanStatus::NameTooLong, candidate,
                      "component length " + std::to_string(component.size()) +
                          " exceeds limit " + std::to_string(options.max_name_bytes),
                      ENAMETOOLONG);
            return fail(ScanStatus::NameTooLong);
        }

        const DirHandle current_handle = stack.back().handle;
        const std::string current_logical = stack.back().logical;
        const std::string candidate = joinPath(current_logical, component);
        if (candidate.size() > options.max_path_bytes) {
            add_event(AuditCode::PathTooLong, ScanStatus::PathTooLong, candidate,
                      "total path length " + std::to_string(candidate.size()) +
                          " exceeds limit " + std::to_string(options.max_path_bytes),
                      ENAMETOOLONG);
            return fail(ScanStatus::PathTooLong);
        }

        FileStat stat;
        int errno_value = 0;
        const ScanStatus stat_status =
            vfs.statChild(current_handle, component, stat, errno_value);
        if (stat_status != ScanStatus::Ok) {
            add_event(AuditCode::StatFailed, stat_status, candidate,
                      std::string("stat failed: ") + toString(stat_status), errno_value);
            return fail(stat_status);
        }
        outcome.trace.visited_components.push_back(candidate);

        if (stat.isSymlink()) {
            ++outcome.trace.symlink_hops;
            const std::pair<DevId, InoId> key{stat.dev, stat.ino};
            const bool cycle =
                std::find(seen_symlinks.begin(), seen_symlinks.end(), key) !=
                seen_symlinks.end();
            const bool hop_exceeded = outcome.trace.symlink_hops > options.max_symlink_hops;
            if (cycle || hop_exceeded) {
                const AuditCode code = cycle ? AuditCode::SymlinkLoopDetected
                                             : AuditCode::ResolverHopLimit;
                const std::string detail = cycle
                    ? "symlink cycle detected at " + makeClassId(stat.dev, stat.ino)
                    : "symlink hop budget exceeded (" +
                          std::to_string(outcome.trace.symlink_hops) + " > " +
                          std::to_string(options.max_symlink_hops) + ")";
                add_event(code, ScanStatus::SymlinkLoop, candidate, detail, ELOOP);
                return fail(ScanStatus::SymlinkLoop);
            }
            seen_symlinks.push_back(key);

            std::string target;
            int link_errno = 0;
            const ScanStatus link_status =
                vfs.readSymlink(current_handle, component, target, link_errno);
            if (link_status != ScanStatus::Ok) {
                add_event(AuditCode::ReadLinkFailed, link_status, candidate,
                          std::string("readlink failed: ") + toString(link_status),
                          link_errno);
                return fail(link_status);
            }

            const PathParts target_parts = splitPath(target);
            if (target_parts.absolute && options.jail_absolute) {
                // Jail semantics: an absolute target restarts from the anchored
                // root rather than the host filesystem root.
                while (stack.size() > 1U) {
                    if (stack.back().owned) {
                        vfs.closeDir(stack.back().handle);
                    }
                    stack.pop_back();
                }
            }
            for (auto it = target_parts.components.rbegin();
                 it != target_parts.components.rend(); ++it) {
                queue.push_front(*it);
            }
            continue;
        }

        if (stat.isDirectory()) {
            DirHandle child_handle = DirHandle::invalid();
            FileStat opened_stat;
            int open_errno = 0;
            const ScanStatus open_status = vfs.openChildDir(
                current_handle, component, child_handle, opened_stat, open_errno);
            if (open_status != ScanStatus::Ok) {
                add_event(AuditCode::OpenDirectoryFailed, open_status, candidate,
                          std::string("anchored directory open failed: ") +
                              toString(open_status),
                          open_errno);
                return fail(open_status);
            }
            stack.push_back(Frame{child_handle, candidate, opened_stat, true});
            continue;
        }

        // Final component is a non-directory, non-symlink node.
        if (!queue.empty()) {
            add_event(AuditCode::ComponentNotDirectory, ScanStatus::NotDirectory,
                      candidate, "path component is not a directory", ENOTDIR);
            return fail(ScanStatus::NotDirectory);
        }
        outcome.final_stat = stat;
        outcome.final_is_directory = false;
        outcome.normalized_path = candidate;
        close_owned_frames(false);
        outcome.status = ScanStatus::Ok;
        return outcome;
    }

    // Queue exhausted: the resolved node is the current directory frame.
    Frame& top = stack.back();
    outcome.final_stat = top.stat;
    outcome.final_is_directory = true;
    outcome.normalized_path = top.logical;
    if (top.owned) {
        outcome.final_directory = close_owned_frames(true);
    }
    outcome.status = ScanStatus::Ok;
    return outcome;
}

} // namespace ss
