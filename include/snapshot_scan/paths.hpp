#pragma once

#include <string>
#include <string_view>
#include <vector>

namespace ss {

// Split a POSIX path into non-empty components (ignoring repeated '/').
// Leading '/' is reported via `absolute`; components never contain '/'.
struct PathParts {
    std::vector<std::string> components;
    bool absolute = false;
};

PathParts splitPath(std::string_view path);

// Lexically normalize a root-relative logical path: resolve '.' and '..'
// purely at the component level. Returns false (and leaves `out` untouched)
// if a '..' would escape the root.
bool normalizeLogicalPath(std::string_view path, std::string& out);

// True when `name` is a single safe path component (no slash, not "."/"..",
// within the configured byte length).
bool isSafeComponent(std::string_view name, std::size_t max_name_bytes);

// Decode octal escapes used by /proc/self/mountinfo (e.g. '\040' -> ' ').
std::string decodeMountInfoEscapes(std::string_view raw);

} // namespace ss
