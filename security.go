package nar

import (
	"path"
	"strings"
)

// validateEntryName enforces the hard rules for a single directory entry
// name. Names are raw byte strings and are compared later in byte order;
// the only forbidden content is what can confuse path resolution or
// extraction: empty names, NUL bytes, path separators and the "." / ".."
// relative jump segments.
func validateEntryName(name string, offset int64, dirPath string) error {
	switch {
	case name == "":
		return newViolation(CodeName, offset, dirPath,
			"directory entry name is empty")
	case strings.IndexByte(name, 0) >= 0:
		return newViolation(CodeName, offset, dirPath,
			"directory entry name %q contains a NUL byte", name)
	case strings.ContainsRune(name, '/'):
		return newViolation(CodeName, offset, dirPath,
			"directory entry name %q contains a path separator '/'", name)
	case name == "." || name == "..":
		return newViolation(CodeName, offset, dirPath,
			"directory entry name %q is a relative jump segment", name)
	default:
		return nil
	}
}

// validateTree performs the whole-archive semantic checks that require the
// complete tree: symlink target containment and reference-cycle detection.
// Sibling ordering and per-name legality are enforced during parsing.
func validateTree(root *Node, opts Options) error {
	index := make(map[string]*Node)
	links := make([]*Node, 0)

	var collect func(*Node)
	collect = func(node *Node) {
		index[node.Path] = node
		if node.Kind == KindSymlink {
			links = append(links, node)
		}
		for _, child := range node.Entries {
			collect(child)
		}
	}
	collect(root)

	// Direct symlink dependency edges: a link points at another symlink when
	// its lexically resolved target names a symlink node inside the archive.
	// Each symlink has exactly one target, so every node has out-degree <= 1.
	adjacency := make(map[string][]string, len(links))

	for _, link := range links {
		if strings.IndexByte(link.Target, 0) >= 0 {
			return newViolation(CodeSymlinkEscape, link.TargetOffset, link.Path,
				"symlink target contains a NUL byte and cannot be safely resolved")
		}

		base := parentArchivePath(link.Path)
		resolved, escaped := resolveTarget(base, link.Target, opts.AllowAbsoluteSymlinks)
		if escaped {
			return newViolation(CodeSymlinkEscape, link.TargetOffset, link.Path,
				"symlink target %q resolves outside the archive root (resolved %q)",
				link.Target, resolved)
		}

		if target, ok := index[resolved]; ok && target.Kind == KindSymlink {
			adjacency[link.Path] = append(adjacency[link.Path], resolved)
		}
	}

	return detectSymlinkCycles(links, index, adjacency)
}

// resolveTarget performs lexical path resolution of a symlink target against
// the directory that contains the link. It returns the cleaned archive-relative
// key ("" for the root directory) and escaped=true when the target is
// absolute or a ".." traversal climbs above the archive root.
func resolveTarget(base, target string, allowAbsolute bool) (string, bool) {
	if path.IsAbs(target) {
		if allowAbsolute {
			return path.Clean(target), false
		}
		return path.Clean(target), true
	}

	joined := target
	if base != "" {
		joined = base + "/" + target
	}
	cleaned := path.Clean(joined)
	if cleaned == "." {
		cleaned = ""
	}
	if cleaned == ".." || strings.HasPrefix(cleaned, "../") {
		return cleaned, true
	}
	return cleaned, false
}

func parentArchivePath(nodePath string) string {
	if nodePath == "" {
		return ""
	}
	parent := path.Dir(nodePath)
	if parent == "." {
		return ""
	}
	return parent
}

// detectSymlinkCycles runs a deterministic three-color DFS over the symlink
// dependency graph and reports the first cycle with a human-readable chain.
func detectSymlinkCycles(links []*Node, index map[string]*Node, adjacency map[string][]string) error {
	const (
		unvisited = 0
		active    = 1
		done      = 2
	)
	color := make(map[string]int, len(links))
	stack := make([]string, 0, len(links))

	var visit func(string) *Violation
	visit = func(from string) *Violation {
		color[from] = active
		stack = append(stack, from)

		for _, to := range adjacency[from] {
			switch color[to] {
			case unvisited:
				if violation := visit(to); violation != nil {
					return violation
				}
			case active:
				cycleStart := indexOfPath(stack, to)
				cycle := append(append([]string{}, stack[cycleStart:]...), to)
				offset := int64(-1)
				if node, ok := index[from]; ok {
					offset = node.TargetOffset
				}
				return newViolation(CodeSymlinkCycle, offset, from,
					"symlink reference cycle detected: %s", strings.Join(cycle, " -> "))
			}
		}

		stack = stack[:len(stack)-1]
		color[from] = done
		return nil
	}

	for _, link := range links {
		if color[link.Path] == unvisited {
			if violation := visit(link.Path); violation != nil {
				return violation
			}
		}
	}
	return nil
}

func indexOfPath(stack []string, target string) int {
	for i, candidate := range stack {
		if candidate == target {
			return i
		}
	}
	return 0
}
