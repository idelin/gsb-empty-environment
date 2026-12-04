#include "snapshot_scan/mountinfo.hpp"

#include <fstream>
#include <iterator>
#include <sstream>

namespace ss {

namespace {

std::string normalizeAbsolute(const std::string& path) {
    const PathParts parts = splitPath(path);
    std::vector<std::string> stack;
    for (const std::string& component : parts.components) {
        if (component == ".") {
            continue;
        }
        if (component == "..") {
            if (!stack.empty()) {
                stack.pop_back();
            }
            continue;
        }
        stack.push_back(component);
    }
    std::string result;
    if (parts.absolute) {
        result.push_back('/');
    }
    for (std::size_t i = 0; i < stack.size(); ++i) {
        if (i != 0U) {
            result.push_back('/');
        }
        result.append(stack[i]);
    }
    return result;
}

std::vector<std::string> tokenizeLine(const std::string& line) {
    std::vector<std::string> tokens;
    std::istringstream stream(line);
    std::string token;
    while (stream >> token) {
        tokens.push_back(token);
    }
    return tokens;
}

} // namespace

std::optional<ProcMountBoundary> ProcMountBoundary::parse(std::string_view content) {
    std::vector<MountInfoEntry> mounts;
    const std::string content_copy(content);
    std::istringstream stream{content_copy};
    std::string line;
    while (std::getline(stream, line)) {
        if (line.empty()) {
            continue;
        }
        const std::vector<std::string> tokens = tokenizeLine(line);
        if (tokens.size() < 6U) {
            continue;
        }
        std::size_t separator = tokens.size();
        for (std::size_t i = 0; i < tokens.size(); ++i) {
            if (tokens[i] == "-") {
                separator = i;
                break;
            }
        }
        if (separator + 2U >= tokens.size() || separator < 5U) {
            continue;
        }

        MountInfoEntry entry;
        entry.mount_point = normalizeAbsolute(decodeMountInfoEscapes(tokens[4]));
        const std::string& device = tokens[2];
        const std::size_t colon = device.find(':');
        if (colon != std::string::npos) {
            entry.major = static_cast<std::uint64_t>(
                std::stoull(device.substr(0, colon)));
            entry.minor = static_cast<std::uint64_t>(
                std::stoull(device.substr(colon + 1U)));
        }
        entry.fstype = tokens[separator + 1U];
        entry.source = tokens[separator + 2U];
        mounts.push_back(std::move(entry));
    }
    return ProcMountBoundary(std::move(mounts));
}

ProcMountBoundary ProcMountBoundary::loadFromProcSelf() {
    std::ifstream file("/proc/self/mountinfo");
    if (!file.good()) {
        return ProcMountBoundary({});
    }
    const std::string content((std::istreambuf_iterator<char>(file)),
                              std::istreambuf_iterator<char>());
    std::optional<ProcMountBoundary> parsed = parse(content);
    if (parsed.has_value()) {
        return std::move(*parsed);
    }
    return ProcMountBoundary({});
}

bool ProcMountBoundary::isMountBoundary(std::string_view root_abs,
                                        std::string_view logical_rel) const {
    std::string candidate;
    if (root_abs.empty()) {
        candidate = normalizeAbsolute(std::string("/") + std::string(logical_rel));
    } else {
        candidate = normalizeAbsolute(joinPath(root_abs, logical_rel));
    }
    for (const MountInfoEntry& mount : mounts_) {
        if (mount.mount_point == candidate) {
            return true;
        }
    }
    return false;
}

} // namespace ss
