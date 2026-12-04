#include "te_integrity/file_inspector.hpp"

#include "te_integrity/sha256.hpp"

#include <filesystem>
#include <string>
#include <system_error>
#include <utility>

namespace te_integrity {
namespace {

namespace fs = std::filesystem;

std::uint16_t portable_mode(fs::perms permissions) {
    std::uint16_t mode = 0;
    if ((permissions & fs::perms::owner_read) != fs::perms::none) {
        mode |= 0400u;
    }
    if ((permissions & fs::perms::owner_write) != fs::perms::none) {
        mode |= 0200u;
    }
    if ((permissions & fs::perms::owner_exec) != fs::perms::none) {
        mode |= 0100u;
    }
    if ((permissions & fs::perms::group_read) != fs::perms::none) {
        mode |= 0040u;
    }
    if ((permissions & fs::perms::group_write) != fs::perms::none) {
        mode |= 0020u;
    }
    if ((permissions & fs::perms::group_exec) != fs::perms::none) {
        mode |= 0010u;
    }
    if ((permissions & fs::perms::others_read) != fs::perms::none) {
        mode |= 0004u;
    }
    if ((permissions & fs::perms::others_write) != fs::perms::none) {
        mode |= 0002u;
    }
    if ((permissions & fs::perms::others_exec) != fs::perms::none) {
        mode |= 0001u;
    }
    return mode;
}

}

FileInspector make_standard_file_inspector(MetadataSupplement supplement) {
    return [supplement = std::move(supplement)](const std::string& canonical_path,
                                                FileSnapshot& snapshot) -> Status {
        snapshot = FileSnapshot{};
        std::error_code error;
        fs::file_status symlink_status;
        try {
            symlink_status = fs::symlink_status(fs::path(canonical_path), error);
        } catch (const fs::filesystem_error& filesystem_error) {
            return Status(ErrorCode::FileNotFound, filesystem_error.what());
        }
        if (error) {
            return Status(ErrorCode::FileNotFound,
                          "unable to inspect file: " + canonical_path + ": " +
                              error.message());
        }
        if (!fs::exists(symlink_status)) {
            return Status(ErrorCode::FileNotFound,
                          "file does not exist: " + canonical_path);
        }
        if (fs::is_symlink(symlink_status)) {
            return Status(ErrorCode::SymlinkDetected,
                          "symbolic link rejected: " + canonical_path);
        }

        fs::file_status target_status;
        try {
            target_status = fs::status(fs::path(canonical_path), error);
        } catch (const fs::filesystem_error& filesystem_error) {
            return Status(ErrorCode::FileNotFound, filesystem_error.what());
        }
        if (error) {
            return Status(ErrorCode::FileNotFound,
                          "unable to stat file: " + canonical_path + ": " +
                              error.message());
        }
        if (!fs::is_regular_file(target_status)) {
            return Status(ErrorCode::NotRegularFile,
                          "path is not a regular file: " + canonical_path);
        }

        snapshot.regular_file = true;
        snapshot.mode = portable_mode(target_status.permissions());
        snapshot.special_bits_known = false;
        snapshot.owner_known = false;
        snapshot.group_known = false;
        snapshot.size = fs::file_size(fs::path(canonical_path), error);
        if (error) {
            return Status(ErrorCode::IoError,
                          "unable to read file size: " + canonical_path + ": " +
                              error.message());
        }

        std::string hash_error;
        snapshot.sha256 = sha256_file_hex(canonical_path, &hash_error);
        if (snapshot.sha256.empty()) {
            return Status(ErrorCode::IoError,
                          hash_error.empty() ? "unable to hash file" : hash_error);
        }

        if (supplement) {
            return supplement(canonical_path, snapshot);
        }
        return Status::success();
    };
}

}
