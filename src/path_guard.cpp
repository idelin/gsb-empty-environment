#include "te_integrity/path_guard.hpp"

#include <filesystem>
#include <string>
#include <system_error>
#include <vector>

namespace te_integrity {
namespace {

namespace fs = std::filesystem;

bool has_control_character(const std::string& value) {
    for (const unsigned char character : value) {
        if (character < 0x20u || character == 0x7fu) {
            return true;
        }
    }
    return false;
}

Status validate_lexical_path(const std::string& input, std::string& normalized) {
    if (input.empty()) {
        return Status(ErrorCode::PathNotAbsolute, "path is empty");
    }
    if (input.front() != '/') {
        return Status(ErrorCode::PathNotAbsolute,
                      "path must be an absolute normalized UNIX path: " + input);
    }
    if (has_control_character(input) || input.find('\\') != std::string::npos) {
        return Status(ErrorCode::PathNotCanonical,
                      "path contains a control or backslash character: " + input);
    }
    if (input.size() > 1 && input.back() == '/') {
        return Status(ErrorCode::PathNotCanonical,
                      "path must not have a trailing slash: " + input);
    }
    if (input.find("//") != std::string::npos) {
        return Status(ErrorCode::PathNotCanonical,
                      "path contains repeated separators: " + input);
    }

    std::size_t start = 1;
    while (start <= input.size()) {
        const std::size_t end = input.find('/', start);
        const std::size_t stop = end == std::string::npos ? input.size() : end;
        const std::string component = input.substr(start, stop - start);
        if (component == "." || component == "..") {
            return Status(ErrorCode::PathNotCanonical,
                          "dot and dot-dot path components are not canonical: " + input);
        }
        if (stop == input.size()) {
            break;
        }
        start = stop + 1;
    }

    normalized = input;
    return Status::success();
}

std::vector<std::string> path_components(const std::string& path) {
    std::vector<std::string> components;
    std::size_t start = 1;
    while (start < path.size()) {
        const std::size_t end = path.find('/', start);
        const std::size_t stop = end == std::string::npos ? path.size() : end;
        components.push_back(path.substr(start, stop - start));
        if (end == std::string::npos) {
            break;
        }
        start = stop + 1;
    }
    return components;
}

std::string relative_component_path(const std::vector<std::string>& components,
                                    std::size_t begin) {
    std::string output;
    for (std::size_t index = begin; index < components.size(); ++index) {
        if (!output.empty()) {
            output.push_back('/');
        }
        output += components[index];
    }
    return output;
}

Status relative_to_root(const std::string& root,
                        const std::string& path,
                        std::string& relative) {
    const std::vector<std::string> root_components = path_components(root);
    const std::vector<std::string> path_components_value = path_components(path);
    if (path_components_value.size() < root_components.size()) {
        return Status(ErrorCode::PathEscape, "path escapes the trusted root: " + path);
    }
    for (std::size_t index = 0; index < root_components.size(); ++index) {
        if (path_components_value[index] != root_components[index]) {
            return Status(ErrorCode::PathEscape, "path escapes the trusted root: " + path);
        }
    }
    relative = relative_component_path(path_components_value, root_components.size());
    return Status::success();
}

}

PathGuard::PathGuard(std::string trusted_root) {
    if (trusted_root.empty()) {
        trusted_root = "/";
    }
    while (trusted_root.size() > 1 && trusted_root.back() == '/') {
        trusted_root.pop_back();
    }

    Status result = validate_lexical_path(trusted_root, lexical_root_);
    if (!result.ok()) {
        status_ = Status(ErrorCode::InvalidTrustedRoot, result.message);
        return;
    }

    std::error_code error;
    const fs::path root_path(lexical_root_);
    if (!fs::is_directory(root_path, error) || error) {
        status_ = Status(ErrorCode::InvalidTrustedRoot,
                         "trusted root must be an existing directory: " + lexical_root_);
        return;
    }

    fs::path canonical;
    try {
        canonical = fs::weakly_canonical(root_path, error);
    } catch (const fs::filesystem_error& filesystem_error) {
        status_ = Status(ErrorCode::InvalidTrustedRoot, filesystem_error.what());
        return;
    }
    if (error) {
        status_ = Status(ErrorCode::InvalidTrustedRoot,
                         "unable to resolve trusted root: " + error.message());
        return;
    }

    canonical_root_ = canonical.lexically_normal().string();
    if (canonical_root_.size() > 1 && canonical_root_.back() == '/') {
        canonical_root_.pop_back();
    }
    if (canonical_root_.empty() || canonical_root_.front() != '/') {
        status_ = Status(ErrorCode::InvalidTrustedRoot,
                         "resolved trusted root is not an absolute path");
        return;
    }
    status_ = Status::success();
}

Status PathGuard::resolve(std::string_view path_view,
                          bool require_existing_regular_file,
                          std::string& canonical_path) const {
    canonical_path.clear();
    if (!status_.ok()) {
        return status_;
    }

    const std::string path(path_view);
    std::string lexical_path;
    Status result = validate_lexical_path(path, lexical_path);
    if (!result.ok()) {
        return result;
    }

    std::string expected_relative;
    result = relative_to_root(lexical_root_, lexical_path, expected_relative);
    if (!result.ok()) {
        return result;
    }

    std::error_code error;
    fs::path canonical;
    try {
        canonical = fs::weakly_canonical(fs::path(lexical_path), error);
    } catch (const fs::filesystem_error& filesystem_error) {
        return Status(ErrorCode::PathNotCanonical, filesystem_error.what());
    }
    if (error) {
        return Status(ErrorCode::PathNotCanonical,
                      "unable to resolve path: " + path + ": " + error.message());
    }

    std::string canonical_value = canonical.lexically_normal().string();
    if (canonical_value.size() > 1 && canonical_value.back() == '/') {
        canonical_value.pop_back();
    }

    std::string canonical_relative;
    result = relative_to_root(canonical_root_, canonical_value, canonical_relative);
    if (!result.ok()) {
        return result;
    }
    if (canonical_relative != expected_relative) {
        return Status(ErrorCode::SymlinkDetected,
                      "symbolic-link traversal changes the canonical path: " + path);
    }

    if (require_existing_regular_file) {
        fs::file_status symlink_status;
        try {
            symlink_status = fs::symlink_status(fs::path(lexical_path), error);
        } catch (const fs::filesystem_error& filesystem_error) {
            return Status(ErrorCode::FileNotFound, filesystem_error.what());
        }
        if (error) {
            return Status(ErrorCode::FileNotFound,
                          "unable to inspect path: " + path + ": " + error.message());
        }
        if (!fs::exists(symlink_status)) {
            return Status(ErrorCode::FileNotFound, "path does not exist: " + path);
        }
        if (fs::is_symlink(symlink_status)) {
            return Status(ErrorCode::SymlinkDetected,
                          "symbolic links are not adjudicated as policy subjects: " + path);
        }

        fs::file_status target_status;
        try {
            target_status = fs::status(fs::path(lexical_path), error);
        } catch (const fs::filesystem_error& filesystem_error) {
            return Status(ErrorCode::FileNotFound, filesystem_error.what());
        }
        if (error) {
            return Status(ErrorCode::FileNotFound,
                          "unable to stat path: " + path + ": " + error.message());
        }
        if (!fs::is_regular_file(target_status)) {
            return Status(ErrorCode::NotRegularFile,
                          "path is not a regular file: " + path);
        }
    }

    canonical_path = canonical_value;
    return Status::success();
}

}
