package nar

// NodeKind is the kind of a NAR filesystem node.
type NodeKind string

const (
	// KindDirectory is a directory node containing ordered entries.
	KindDirectory NodeKind = "directory"
	// KindRegular is a regular file node, optionally executable.
	KindRegular NodeKind = "regular"
	// KindSymlink is a symbolic link node with a raw target string.
	KindSymlink NodeKind = "symlink"
)

// Options controls the strictness and resource limits of ValidateWithOptions.
// The zero value is ready to use and applies secure defaults.
type Options struct {
	// MaxMetaString caps the decoded length of every syntactic string
	// (magic, keywords, entry names and symlink targets). File contents are
	// streamed and are not buffered, so they are not subject to this limit.
	// A value <= 0 selects the default of 1 MiB.
	MaxMetaString int64

	// MaxArchiveBytes caps the total number of bytes consumed from the
	// stream. A value <= 0 means no limit. This guards against absurdly
	// large declared records on gateways that pipe untrusted archives.
	MaxArchiveBytes int64

	// AllowAbsoluteSymlinks permits symlink targets beginning with '/'.
	// The secure default (false) rejects them because an absolute target
	// names a location outside the extraction root and would escape it
	// when the archive is materialized. Enable only when the downstream
	// extractor isolates absolute links (e.g. a chroot or explicit mapping).
	AllowAbsoluteSymlinks bool
}

const defaultMaxMetaString int64 = 1 << 20 // 1 MiB

func (o Options) withDefaults() Options {
	if o.MaxMetaString <= 0 {
		o.MaxMetaString = defaultMaxMetaString
	}
	return o
}

// Node is the parsed, security-checked representation of one NAR node.
// File contents are intentionally not retained: the validator consumes
// them only to verify exact framing and padding.
type Node struct {
	// Name is the raw entry name within the parent directory. It is empty
	// for the archive root node.
	Name string
	// Path is the archive-relative, slash-separated path from the root
	// (for example "bin/tool"). The root has Path == "".
	Path string
	// Kind is the node type.
	Kind NodeKind
	// Executable reports the regular-file executable marker.
	Executable bool
	// Size is the declared contents length in bytes for regular nodes.
	Size int64
	// Target is the raw symlink target string for symlink nodes.
	Target string
	// TargetOffset is the stream offset of the symlink target length prefix.
	TargetOffset int64
	// Offset is the stream offset of this node's opening "(" marker record.
	Offset int64
	// Entries are the directory children in wire order, which the validator
	// has already proven to be strictly byte-sorted and unique.
	Entries []*Node
}

// Walk visits n and every descendant in depth-first wire order, invoking fn
// for each node. If fn returns an error, Walk stops and returns that error.
func (n *Node) Walk(fn func(*Node) error) error {
	if n == nil {
		return nil
	}
	if err := fn(n); err != nil {
		return err
	}
	for _, child := range n.Entries {
		if err := child.Walk(fn); err != nil {
			return err
		}
	}
	return nil
}

// Find returns the descendant node at the given archive-relative
// slash-separated path, or nil when no such node exists. An empty path
// returns n itself.
func (n *Node) Find(path string) *Node {
	if n == nil {
		return nil
	}
	current := n
	if path == "" {
		return current
	}
	for _, component := range splitPath(path) {
		next := (*Node)(nil)
		for _, child := range current.Entries {
			if child.Name == component {
				next = child
				break
			}
		}
		if next == nil {
			return nil
		}
		current = next
	}
	return current
}

func splitPath(path string) []string {
	components := make([]string, 0, 1)
	start := 0
	for i := 0; i < len(path); i++ {
		if path[i] == '/' {
			components = append(components, path[start:i])
			start = i + 1
		}
	}
	components = append(components, path[start:])
	return components
}

// Report is the result of a successful validation.
type Report struct {
	// Root is the parsed root node (usually a directory).
	Root *Node
	// Consumed is the number of stream bytes consumed, which equals the
	// complete archive length for ValidateBytes.
	Consumed int64
	// DirectoryCount counts directory nodes including the root.
	DirectoryCount int
	// RegularCount counts regular file nodes.
	RegularCount int
	// SymlinkCount counts symlink nodes.
	SymlinkCount int
	// MaxDepth is the maximum directory nesting depth (root depth is 0).
	MaxDepth int
}

// Find is a convenience wrapper around Report.Root.Find.
func (r *Report) Find(path string) *Node {
	if r == nil || r.Root == nil {
		return nil
	}
	return r.Root.Find(path)
}

func buildReport(root *Node, consumed int64) *Report {
	report := &Report{Root: root, Consumed: consumed}
	_ = root.Walk(func(node *Node) error {
		switch node.Kind {
		case KindDirectory:
			report.DirectoryCount++
			if depth := pathDepth(node.Path); depth > report.MaxDepth {
				report.MaxDepth = depth
			}
		case KindRegular:
			report.RegularCount++
		case KindSymlink:
			report.SymlinkCount++
		}
		return nil
	})
	return report
}

func pathDepth(path string) int {
	if path == "" {
		return 0
	}
	depth := 1
	for i := 0; i < len(path); i++ {
		if path[i] == '/' {
			depth++
		}
	}
	return depth
}
