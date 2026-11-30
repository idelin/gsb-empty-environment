package memmount

import (
	"path"
	"strings"
)

// cleanRel canonicalises a relative path. Absolute paths, empty paths, ".",
// paths escaping the root ("..") and paths containing empty segments are
// rejected. The returned form never has a leading or trailing slash.
func cleanRel(p string) (string, error) {
	if p == "" {
		return "", ErrInvalidPath
	}
	if path.IsAbs(p) {
		return "", ErrInvalidPath
	}
	c := path.Clean(p)
	// path.Clean keeps leading ".." segments it cannot collapse; any such
	// upward traversal escapes the relative mount view.
	if c == "." || c == ".." || strings.HasPrefix(c, "../") {
		return "", ErrInvalidPath
	}
	return c, nil
}

// parentOf returns the clean parent directory and the base name. The root
// pseudo-directory is reported as the empty string.
func parentOf(p string) (dir, base string) {
	dir = path.Dir(p)
	if dir == "." {
		dir = ""
	}
	return dir, path.Base(p)
}

// joinRel resolves a possibly ".."-laden target against base. The result is
// only accepted while it stays inside the relative mount view: any escape is
// reported as ErrBoundaryEscape.
func joinRel(base, target string) (string, error) {
	if target == "" {
		return "", ErrInvalidPath
	}
	if path.IsAbs(target) {
		return "", ErrInvalidPath
	}
	joined := path.Clean(path.Join(base, target))
	if joined == ".." || len(joined) >= 3 && joined[:3] == "../" {
		return "", ErrBoundaryEscape
	}
	return joined, nil
}

// within reports whether p is the subtree rooted at boundary (an empty
// boundary means the whole view).
func within(boundary, p string) bool {
	if boundary == "" {
		return true
	}
	if p == boundary {
		return true
	}
	prefix := boundary + "/"
	return len(p) > len(prefix) && p[:len(prefix)] == prefix
}
