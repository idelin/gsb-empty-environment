#pragma once

#include "snapshot_scan/types.hpp"

#include <vector>

namespace ss {

// Merge path records into (dev, ino) equivalence classes and rewrite each
// FileEntry's graph fields. Election is deterministic: the bytewise smallest
// root-relative path becomes the primary that carries the full metadata and
// content reference; every other path is a link reference to it.
//
// The vector is sorted by path first so first-seen order also matches the
// elected primary in DFS preorder, but election itself is an explicit total
// order and does not depend on traversal order.
std::vector<HardlinkClass> buildHardlinkClasses(std::vector<FileEntry>& entries);

// Elect the primary path of a class from its observed paths.
std::string electPrimaryPath(const std::vector<std::string>& paths);

} // namespace ss
