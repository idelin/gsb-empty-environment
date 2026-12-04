#include "snapshot_scan/status.hpp"

#include <cerrno>

namespace ss {

const char* toString(ScanStatus status) {
    switch (status) {
    case ScanStatus::Ok: return "ok";
    case ScanStatus::NotFound: return "not_found";
    case ScanStatus::PermissionDenied: return "permission_denied";
    case ScanStatus::NotDirectory: return "not_directory";
    case ScanStatus::SymlinkLoop: return "symlink_loop";
    case ScanStatus::NameTooLong: return "name_too_long";
    case ScanStatus::PathTooLong: return "path_too_long";
    case ScanStatus::PathTooDeep: return "path_too_deep";
    case ScanStatus::CrossDeviceBoundary: return "cross_device_boundary";
    case ScanStatus::MountPointBoundary: return "mount_point_boundary";
    case ScanStatus::SymlinkEscape: return "symlink_escape";
    case ScanStatus::RaceRejected: return "race_rejected";
    case ScanStatus::InodeMismatch: return "inode_mismatch";
    case ScanStatus::IoError: return "io_error";
    case ScanStatus::InvalidArgument: return "invalid_argument";
    case ScanStatus::NotSupported: return "not_supported";
    case ScanStatus::Fatal: return "fatal";
    }
    return "unknown";
}

ScanStatus statusFromErrno(int errno_value) {
    switch (errno_value) {
    case 0: return ScanStatus::Ok;
    case ENOENT: return ScanStatus::NotFound;
    case EACCES:
    case EPERM: return ScanStatus::PermissionDenied;
    case ENOTDIR: return ScanStatus::NotDirectory;
    case ELOOP: return ScanStatus::SymlinkLoop;
    case ENAMETOOLONG: return ScanStatus::NameTooLong;
    case ENOSPC:
    case EIO: return ScanStatus::IoError;
    case EINVAL: return ScanStatus::InvalidArgument;
    case EXDEV: return ScanStatus::CrossDeviceBoundary;
    case EMLINK: return ScanStatus::IoError;
    default: return ScanStatus::IoError;
    }
}

const char* toString(AuditCode code) {
    switch (code) {
    case AuditCode::Info: return "info";
    case AuditCode::ScanStarted: return "scan_started";
    case AuditCode::ScanFinished: return "scan_finished";
    case AuditCode::RootOpened: return "root_opened";
    case AuditCode::CrossDeviceBoundary: return "cross_device_boundary";
    case AuditCode::MountPointBoundary: return "mount_point_boundary";
    case AuditCode::SymlinkNotTraversed: return "symlink_not_traversed";
    case AuditCode::SymlinkLoopDetected: return "symlink_loop_detected";
    case AuditCode::SymlinkEscapeRejected: return "symlink_escape_rejected";
    case AuditCode::NameTooLong: return "name_too_long";
    case AuditCode::PathTooLong: return "path_too_long";
    case AuditCode::PathTooDeep: return "path_too_deep";
    case AuditCode::RaceSymlinkHijack: return "race_symlink_hijack";
    case AuditCode::RaceInodeMismatch: return "race_inode_mismatch";
    case AuditCode::OpenDirectoryFailed: return "open_directory_failed";
    case AuditCode::StatFailed: return "stat_failed";
    case AuditCode::ComponentNotDirectory: return "component_not_directory";
    case AuditCode::ListDirectoryFailed: return "list_directory_failed";
    case AuditCode::ReadLinkFailed: return "read_link_failed";
    case AuditCode::ReadContentFailed: return "read_content_failed";
    case AuditCode::ResolverHopLimit: return "resolver_hop_limit";
    }
    return "unknown";
}

} // namespace ss
