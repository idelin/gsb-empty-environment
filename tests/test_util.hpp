#pragma once

#include "snapshot_scan/status.hpp"
#include "snapshot_scan/types.hpp"

#include <cstdlib>
#include <chrono>
#include <filesystem>
#include <random>
#include <string>
#include <unistd.h>

namespace ss_test {

namespace fs = std::filesystem;

// Create a unique working directory under the harness TMPDIR (never the shared
// system /tmp). Returns its path.
inline std::string makeTempDir(const std::string& prefix) {
    fs::path base;
    if (const char* tmpdir = std::getenv("TMPDIR"); tmpdir != nullptr && *tmpdir != '\0') {
        base = fs::path(tmpdir);
    } else {
        base = fs::temp_directory_path();
    }
    std::error_code ec;
    fs::create_directories(base, ec);

    static std::mt19937_64 rng(
        static_cast<std::uint64_t>(
            std::chrono::steady_clock::now().time_since_epoch().count()) ^
        static_cast<std::uint64_t>(::getpid()));

    for (int attempt = 0; attempt < 64; ++attempt) {
        const std::string name =
            prefix + "_" + std::to_string(rng() & 0xffffffffULL);
        fs::path candidate = base / name;
        std::error_code create_ec;
        if (fs::create_directory(candidate, create_ec)) {
            return candidate.string();
        }
    }
    return (base / (prefix + "_failed")).string();
}

inline void removeTempDir(const std::string& path) {
    std::error_code ec;
    fs::remove_all(path, ec);
}

// Find the first audit event matching a code (or nullptr).
inline const ss::AuditEvent* findAudit(const ss::Snapshot& snapshot,
                                       ss::AuditCode code,
                                       const std::string& path = std::string()) {
    for (const ss::AuditEvent& event : snapshot.audit) {
        if (event.code != code) {
            continue;
        }
        if (!path.empty() && event.path != path) {
            continue;
        }
        return &event;
    }
    return nullptr;
}

inline std::size_t countAudit(const ss::Snapshot& snapshot, ss::AuditCode code) {
    std::size_t count = 0;
    for (const ss::AuditEvent& event : snapshot.audit) {
        if (event.code == code) {
            ++count;
        }
    }
    return count;
}

} // namespace ss_test
