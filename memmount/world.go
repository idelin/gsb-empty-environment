package memmount

import (
	"fmt"
	"sort"
	"strings"
)

// World is a purely in-memory mount view: a map of clean relative paths to
// nodes. Directory hierarchy is implicit in the path strings, while a
// node's propagation attribute participates in domain-root computation.
type World struct {
	nodes map[string]Node
}

// NewWorld returns an empty in-memory view.
func NewWorld() *World {
	return &World{nodes: map[string]Node{}}
}

// Clone returns a deep copy.
func (w *World) Clone() *World {
	cp := NewWorld()
	for k, v := range w.nodes {
		cp.nodes[k] = v
	}
	return cp
}

// Lookup returns the node bound at an exact clean path without following
// symbolic links.
func (w *World) Lookup(p string) (Node, bool) {
	n, ok := w.nodes[p]
	return n, ok
}

// Paths lists all bound paths in lexical order.
func (w *World) Paths() []string {
	out := make([]string, 0, len(w.nodes))
	for p := range w.nodes {
		out = append(out, p)
	}
	sort.Strings(out)
	return out
}

// Len reports the number of bound nodes.
func (w *World) Len() int { return len(w.nodes) }

// DomainRoot returns the domain root governing p: the nearest private
// ancestor (including p itself), otherwise the mount root "".
func (w *World) DomainRoot(p string) string {
	root := ""
	for cur := p; cur != ""; {
		if n, ok := w.nodes[cur]; ok && n.Propagation == PropPrivate {
			root = cur
		}
		dir, _ := parentOf(cur)
		cur = dir
	}
	return root
}

// InheritProp returns the propagation attribute a new or moved binding at
// dst receives when its own descriptor does not state one: the nearest
// ancestor's attribute, defaulting to PropShared at the mount root.
func (w *World) InheritProp(dst string) Propagation {
	for cur, _ := parentOf(dst); cur != ""; {
		if n, ok := w.nodes[cur]; ok {
			return n.Propagation
		}
		dir, _ := parentOf(cur)
		cur = dir
	}
	return PropShared
}

// Resolve follows the relative path while traversing symbolic links,
// enforcing the optional boundary and a link traversal cap. It returns the
// final regular node.
func (w *World) Resolve(p string, opts ResolveOptions) (string, Node, error) {
	maxLinks := opts.MaxLinks
	if maxLinks <= 0 {
		maxLinks = 8
	}
	boundary, err := cleanBoundary(opts.Boundary)
	if err != nil {
		return "", Node{}, err
	}
	cur, err := cleanRel(p)
	if err != nil {
		return "", Node{}, err
	}
	links := 0
	visited := map[string]struct{}{}
	for {
		if !within(boundary, cur) {
			return "", Node{}, ErrBoundaryEscape
		}
		node, ok := w.nodes[cur]
		if !ok {
			return "", Node{}, ErrNotFound
		}
		if node.Kind == KindRegular {
			return cur, node, nil
		}
		links++
		if links > maxLinks {
			return "", Node{}, ErrSymlinkLoop
		}
		if _, seen := visited[cur]; seen {
			return "", Node{}, ErrSymlinkLoop
		}
		visited[cur] = struct{}{}
		next, err := joinRel(parentDir(cur), node.SymlinkTo)
		if err != nil {
			return "", Node{}, err
		}
		cur = next
	}
}

func parentDir(p string) string {
	dir, _ := parentOf(p)
	return dir
}

func cleanBoundary(b string) (string, error) {
	if b == "" {
		return "", nil
	}
	return cleanRel(b)
}

// Apply executes a concrete operation against the world, mutating it in
// place. Operations whose preconditions do not hold fail and leave the world
// unchanged.
func (w *World) Apply(op Op) error {
	if err := op.check(); err != nil {
		return err
	}
	switch op.Kind {
	case OpMount:
		return w.applyMount(op)
	case OpRemove:
		return w.applyRemove(op)
	case OpMove:
		return w.applyMove(op)
	case OpSymlink:
		return w.applySymlink(op)
	case OpHardlink:
		return w.applyHardlink(op)
	case OpReslice:
		return w.applyReslice(op)
	case OpChmod:
		return w.applyChmod(op)
	case OpSetProp:
		return w.applySetProp(op)
	default:
		return fmt.Errorf("%w: unknown kind %q", ErrInvalidOp, op.Kind)
	}
}

func (w *World) applyMount(op Op) error {
	p, err := cleanRel(op.Path)
	if err != nil {
		return err
	}
	node := op.Node
	if node.Kind != KindRegular || node.Object == "" {
		return fmt.Errorf("%w: mount requires a regular binding", ErrInvalidNode)
	}
	if _, exists := w.nodes[p]; exists {
		return fmt.Errorf("%w: %s already bound", ErrInvalidOp, p)
	}
	node = withInheritedProp(w, p, node)
	w.nodes[p] = node
	return nil
}

func (w *World) applyRemove(op Op) error {
	p, err := cleanRel(op.Path)
	if err != nil {
		return err
	}
	if _, ok := w.nodes[p]; !ok {
		return fmt.Errorf("%w: %s", ErrNotFound, p)
	}
	delete(w.nodes, p)
	return nil
}

func (w *World) applyMove(op Op) error {
	from, err := cleanRel(op.From)
	if err != nil {
		return err
	}
	dst, err := cleanRel(op.Path)
	if err != nil {
		return err
	}
	if err := checkBoundary(op.Boundary, from, dst); err != nil {
		return err
	}
	node, ok := w.nodes[from]
	if !ok {
		return fmt.Errorf("%w: %s", ErrNotFound, from)
	}
	if _, exists := w.nodes[dst]; exists {
		return fmt.Errorf("%w: destination %s already bound", ErrInvalidOp, dst)
	}
	delete(w.nodes, from)
	node = withInheritedProp(w, dst, node)
	w.nodes[dst] = node
	return nil
}

func (w *World) applySymlink(op Op) error {
	p, err := cleanRel(op.Path)
	if err != nil {
		return err
	}
	node := op.Node
	if node.Kind != KindSymlink || node.SymlinkTo == "" {
		return fmt.Errorf("%w: symlink requires a relative target", ErrInvalidNode)
	}
	if err := checkBoundary(op.Boundary, p); err != nil {
		return err
	}
	if _, exists := w.nodes[p]; exists {
		return fmt.Errorf("%w: %s already bound", ErrInvalidOp, p)
	}
	// Validate the target syntactically; it need not exist yet.
	if _, err := joinRel(parentDir(p), node.SymlinkTo); err != nil {
		return err
	}
	node = withInheritedProp(w, p, node)
	w.nodes[p] = node
	return nil
}

func (w *World) applyHardlink(op Op) error {
	dst, err := cleanRel(op.Path)
	if err != nil {
		return err
	}
	target, err := cleanRel(op.Target)
	if err != nil {
		return err
	}
	if err := checkBoundary(op.Boundary, dst, target); err != nil {
		return err
	}
	_, resolved, err := w.Resolve(target, ResolveOptions{Boundary: op.Boundary})
	if err != nil {
		return err
	}
	if resolved.Kind != KindRegular {
		return fmt.Errorf("%w: hardlink target is not regular", ErrInvalidNode)
	}
	if _, exists := w.nodes[dst]; exists {
		return fmt.Errorf("%w: %s already bound", ErrInvalidOp, dst)
	}
	link := Node{
		Kind:        KindRegular,
		Object:      resolved.Object,
		Range:       resolved.Range,
		Mask:        resolved.Mask,
		Propagation: op.Node.Propagation,
	}
	link = withInheritedProp(w, dst, link)
	w.nodes[dst] = link
	return nil
}

func (w *World) applyReslice(op Op) error {
	p, err := cleanRel(op.Path)
	if err != nil {
		return err
	}
	node, ok := w.nodes[p]
	if !ok {
		return fmt.Errorf("%w: %s", ErrNotFound, p)
	}
	if node.Kind != KindRegular {
		return fmt.Errorf("%w: cannot reslice a symlink", ErrInvalidNode)
	}
	node.Range = op.NewRange
	w.nodes[p] = node
	return nil
}

func (w *World) applyChmod(op Op) error {
	p, err := cleanRel(op.Path)
	if err != nil {
		return err
	}
	node, ok := w.nodes[p]
	if !ok {
		return fmt.Errorf("%w: %s", ErrNotFound, p)
	}
	if node.Kind != KindRegular {
		return fmt.Errorf("%w: cannot chmod a symlink", ErrInvalidNode)
	}
	node.Mask = op.Mask
	w.nodes[p] = node
	return nil
}

func (w *World) applySetProp(op Op) error {
	p, err := cleanRel(op.Path)
	if err != nil {
		return err
	}
	node, ok := w.nodes[p]
	if !ok {
		return fmt.Errorf("%w: %s", ErrNotFound, p)
	}
	node.Propagation = op.Prop
	w.nodes[p] = node
	return nil
}

func withInheritedProp(w *World, dst string, node Node) Node {
	if node.Propagation == 0 {
		node.Propagation = w.InheritProp(dst)
	}
	return node
}

func checkBoundary(boundary string, paths ...string) error {
	if boundary == "" {
		return nil
	}
	b, err := cleanBoundary(boundary)
	if err != nil {
		return err
	}
	for _, p := range paths {
		c, err := cleanRel(p)
		if err != nil {
			return err
		}
		if !within(b, c) {
			return fmt.Errorf("%w: %s outside %s", ErrBoundaryEscape, c, b)
		}
	}
	return nil
}

func (op Op) check() error {
	if op.Kind == "" {
		return fmt.Errorf("%w: empty kind", ErrInvalidOp)
	}
	switch op.Kind {
	case OpMount, OpRemove, OpMove, OpSymlink, OpHardlink, OpReslice, OpChmod, OpSetProp:
		return nil
	}
	return fmt.Errorf("%w: unknown kind %q", ErrInvalidOp, op.Kind)
}

// CanonicalKey renders the world as a stable string used for set
// de-duplication during enumeration and for equality checks.
func (w *World) CanonicalKey() string {
	paths := w.Paths()
	var b strings.Builder
	for _, p := range paths {
		n := w.nodes[p]
		fmt.Fprintf(&b, "%s\x00%v\x00", p, nodeKey(n))
	}
	return b.String()
}

func nodeKey(n Node) string {
	if n.Kind == KindSymlink {
		return fmt.Sprintf("L|%s|%s|%d", n.SymlinkTo, n.Propagation, n.Kind)
	}
	return fmt.Sprintf("R|%s|%d:%d|%s|%s",
		n.Object, n.Range.Offset, n.Range.Len, n.Mask, n.Propagation)
}

// Equal reports whether two worlds bind identical nodes at identical paths.
func (w *World) Equal(other *World) bool {
	if len(w.nodes) != len(other.nodes) {
		return false
	}
	for k, v := range w.nodes {
		ov, ok := other.nodes[k]
		if !ok || ov != v {
			return false
		}
	}
	return true
}
