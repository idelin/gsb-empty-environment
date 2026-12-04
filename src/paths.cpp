#include "snapshot_scan/paths.hpp"

#include <array>
#include <cctype>

namespace ss {

PathParts splitPath(std::string_view path) {
    PathParts result;
    result.absolute = (!path.empty() && path.front() == '/');
    std::string current;
    for (char ch : path) {
        if (ch == '/') {
            if (!current.empty()) {
                result.components.push_back(current);
                current.clear();
            }
        } else {
            current.push_back(ch);
        }
    }
    if (!current.empty()) {
        result.components.push_back(current);
    }
    return result;
}

bool normalizeLogicalPath(std::string_view path, std::string& out) {
    const PathParts parts = splitPath(path);
    std::vector<std::string> stack;
    for (const std::string& component : parts.components) {
        if (component == ".") {
            continue;
        }
        if (component == "..") {
            if (stack.empty()) {
                return false;
            }
            stack.pop_back();
            continue;
        }
        stack.push_back(component);
    }
    out.clear();
    for (std::size_t i = 0; i < stack.size(); ++i) {
        if (i != 0U) {
            out.push_back('/');
        }
        out.append(stack[i]);
    }
    return true;
}

bool isSafeComponent(std::string_view name, std::size_t max_name_bytes) {
    if (name.empty() || name.size() > max_name_bytes) {
        return false;
    }
    if (name == "." || name == "..") {
        return false;
    }
    if (name.find('/') != std::string_view::npos) {
        return false;
    }
    return true;
}

namespace {

int octalValue(char ch) {
    if (ch >= '0' && ch <= '7') {
        return ch - '0';
    }
    return -1;
}

} // namespace

std::string decodeMountInfoEscapes(std::string_view raw) {
    std::string decoded;
    decoded.reserve(raw.size());
    for (std::size_t i = 0; i < raw.size();) {
        if (raw[i] == '\\' && i + 3U < raw.size()) {
            const int d1 = octalValue(raw[i + 1U]);
            const int d2 = octalValue(raw[i + 2U]);
            const int d3 = octalValue(raw[i + 3U]);
            if (d1 >= 0 && d2 >= 0 && d3 >= 0) {
                const int value = (d1 << 6) | (d2 << 3) | d3;
                decoded.push_back(static_cast<char>(value));
                i += 4U;
                continue;
            }
        }
        decoded.push_back(raw[i]);
        ++i;
    }
    return decoded;
}

} // namespace ss
