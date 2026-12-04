#pragma once

#include <cstdint>
#include <string>

namespace ss {

// Explicit, stable result codes for every scan / resolution operation.
// The scanner never relies on exceptions for expected filesystem conditions.
enum class ScanStatus : std::uint8_t {
    Ok = 0,
    NotFound,
    PermissionDenied,
    NotDirectory,
    SymlinkLoop,
    NameTooLong,
    PathTooLong,
    PathTooDeep,
    CrossDeviceBoundary,
    MountPointBoundary,
    SymlinkEscape,
    RaceRejected,
    InodeMismatch,
    IoError,
    InvalidArgument,
    NotSupported,
    Fatal
};

const char* toString(ScanStatus status);

// Map a POSIX errno value to the library status vocabulary.
ScanStatus statusFromErrno(int errno_value);

// Audit codes describe exactly why a path was skipped, truncated or flagged.
enum class AuditCode : std::uint16_t {
    Info = 0,
    ScanStarted,
    ScanFinished,
    RootOpened,
    CrossDeviceBoundary,
    MountPointBoundary,
    SymlinkNotTraversed,
    SymlinkLoopDetected,
    SymlinkEscapeRejected,
    NameTooLong,
    PathTooLong,
    PathTooDeep,
    RaceSymlinkHijack,
    RaceInodeMismatch,
    OpenDirectoryFailed,
    StatFailed,
    ComponentNotDirectory,
    ListDirectoryFailed,
    ReadLinkFailed,
    ReadContentFailed,
    ResolverHopLimit
};

const char* toString(AuditCode code);

// One precise skip / security / diagnostics record. Every event carries the
// logical (root-relative, POSIX-separated) path so audit trails are actionable
// even when the underlying VFS is a deterministic simulation.
struct AuditEvent {
    std::uint64_t seq = 0;
    AuditCode code = AuditCode::Info;
    ScanStatus status = ScanStatus::Ok;
    std::string path;
    std::string detail;
    int errno_value = 0;
};

} // namespace ss
