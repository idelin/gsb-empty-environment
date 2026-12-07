package xarscan

import (
	"path"
	"strings"
)

// inspectName validates one raw TOC <name> component.
//
// XAR names are single path components separated by "/", but untrusted TOCs
// may embed separators, absolute prefixes or ".." segments directly. Both "/"
// and "\" are treated as separators for conservative traversal analysis: a
// macOS extractor treats "\" as an ordinary filename byte, but a gateway that
// shares tooling with other platforms must not be fooled by it.
func inspectName(name string) (hasNUL bool, absolute bool, traversal bool) {
	if strings.IndexByte(name, 0) >= 0 {
		hasNUL = true
	}
	if isAbsolutePathName(name) {
		absolute = true
	}
	for _, segment := range splitPathSegments(name) {
		if segment == ".." {
			traversal = true
			break
		}
	}
	return hasNUL, absolute, traversal
}

// isAbsolutePathName reports whether name looks like an absolute path on
// POSIX or Windows (drive-letter) conventions.
func isAbsolutePathName(name string) bool {
	if strings.HasPrefix(name, "/") || strings.HasPrefix(name, "\\") {
		return true
	}
	if len(name) >= 3 && isASCIILetter(name[0]) && name[1] == ':' &&
		(name[2] == '/' || name[2] == '\\') {
		return true
	}
	return false
}

func isASCIILetter(b byte) bool {
	return (b >= 'a' && b <= 'z') || (b >= 'A' && b <= 'Z')
}

// splitPathSegments splits a path on both POSIX and Windows separators.
func splitPathSegments(p string) []string {
	return strings.Split(strings.ReplaceAll(p, "\\", "/"), "/")
}

// joinLogicalPath joins ancestor name components and the node's own name with
// the POSIX separator used in XAR logical paths.
func joinLogicalPath(ancestors []string, name string) string {
	parts := make([]string, 0, len(ancestors)+1)
	parts = append(parts, ancestors...)
	parts = append(parts, name)
	return strings.Join(parts, "/")
}

// resolveLinkTarget resolves a symlink target relative to the logical directory
// containing the link node.
//
// It returns the cleaned virtual path, whether the target is absolute or
// resolves above the archive root, and the absolute flag separately.
func resolveLinkTarget(parentDir, target string) (cleaned string, escapes bool, absolute bool) {
	normalized := strings.ReplaceAll(target, "\\", "/")
	if path.IsAbs(normalized) {
		return path.Clean(normalized), true, true
	}
	cleaned = path.Clean(path.Join(parentDir, normalized))
	if cleaned == ".." || strings.HasPrefix(cleaned, "../") {
		return cleaned, true, false
	}
	return cleaned, false, false
}
