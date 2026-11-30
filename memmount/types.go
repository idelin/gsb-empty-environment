// Package memmount reconstructs and verifies layered in-memory mount views
// described exclusively by in-memory manifests and a recovery log.
//
// The package never touches the kernel, the file system or the network: a
// "world" is a purely in-memory map of relative paths to immutable content
// object bindings. It supports:
//
//   - deterministic replay of concrete log operations (mounts, moves,
//     symlinks, hardlinks, sub-range re-slicing, mask changes, propagation
//     domain inheritance);
//   - disjoint signed checkpoint gaps whose missing operation windows are
//     bounded by the primitive sets they allow;
//   - a full enumeration reference semantics over every gap completion
//     compatible with the signed boundary checkpoints;
//   - a sound three-valued abstract analysis engine that never confuses an
//     alias re-pointing that could have happened inside a gap with safe
//     inheritance;
//   - fine-grained (object, sub-range) credential revocation without
//     invalidating unrelated branches.
package memmount

import (
	"errors"
)

// Sentinel errors returned by the package.
var (
	ErrInvalidPath    = errors.New("memmount: invalid relative path")
	ErrNotFound       = errors.New("memmount: path not found")
	ErrNotDirectory   = errors.New("memmount: intermediate path is not a directory")
	ErrSymlinkLoop    = errors.New("memmount: symbolic link loop or too many links")
	ErrBoundaryEscape = errors.New("memmount: resolution escaped the declared boundary")
	ErrInvalidOp      = errors.New("memmount: invalid operation for current world")
	ErrInvalidNode    = errors.New("memmount: invalid node descriptor")
	ErrVariant        = errors.New("memmount: value is not uniquely determined across histories")
	ErrSignature      = errors.New("memmount: signature verification failed")
	ErrDigest         = errors.New("memmount: manifest digest mismatch")
	ErrParentDigest   = errors.New("memmount: parent manifest digest mismatch")
	ErrPolicy         = errors.New("memmount: credential exceeds tightened policy")
	ErrEnumerationCap = errors.New("memmount: enumeration branch cap exceeded")
	ErrRevoked        = errors.New("memmount: credential has been revoked")
)

// Mask is a read/write/execute protection mask.
type Mask uint8

const (
	// MaskRead permits reading the bound sub-range.
	MaskRead Mask = 1 << iota
	// MaskWrite permits writing the bound sub-range.
	MaskWrite
	// MaskExecute permits executing the bound sub-range.
	MaskExecute
)

// Contains reports whether all bits of other are present in m.
func (m Mask) Contains(other Mask) bool { return m&other == other }

// SubsetOf reports whether no bit of m is absent from other.
func (m Mask) SubsetOf(other Mask) bool { return m&^other == 0 }

func (m Mask) String() string {
	out := make([]byte, 0, 3)
	if m&MaskRead != 0 {
		out = append(out, 'r')
	}
	if m&MaskWrite != 0 {
		out = append(out, 'w')
	}
	if m&MaskExecute != 0 {
		out = append(out, 'x')
	}
	if len(out) == 0 {
		return "-"
	}
	return string(out)
}

// Range is a precise half-open byte sub-range [Offset, Offset+Len) of an
// immutable content object.
type Range struct {
	Offset uint64
	Len    uint64
}

// End returns the exclusive end offset.
func (r Range) End() uint64 { return r.Offset + r.Len }

// Overlaps reports whether two sub-ranges share at least one byte.
func (r Range) Overlaps(other Range) bool {
	return r.Offset < other.End() && other.Offset < r.End()
}

// Propagation is the relative mount propagation attribute.
type Propagation uint8

const (
	// PropShared propagates events both ways inside the shared domain.
	PropShared Propagation = iota
	// PropSlave receives propagation from its master but never propagates back.
	PropSlave
	// PropPrivate isolates the mount subtree from all propagation.
	PropPrivate
)

// String implements fmt.Stringer.
func (p Propagation) String() string {
	switch p {
	case PropShared:
		return "shared"
	case PropSlave:
		return "slave"
	case PropPrivate:
		return "private"
	default:
		return "unknown"
	}
}

// ObjectID identifies an immutable underlying content object. Object IDs are
// content-defined and never change: replacing content necessarily changes the
// ID.
type ObjectID string

// NodeKind discriminates regular bindings from symbolic links.
type NodeKind uint8

const (
	// KindRegular binds an immutable object sub-range.
	KindRegular NodeKind = iota
	// KindSymlink is a symbolic link with a relative target.
	KindSymlink
)

// Node is a single mount-view entry.
type Node struct {
	Kind        NodeKind
	Object      ObjectID    // KindRegular only
	Range       Range       // KindRegular only
	Mask        Mask        // KindRegular only
	Propagation Propagation // entry-level propagation attribute
	SymlinkTo   string      // KindSymlink only; relative target, may use ".."
}

// OpKind enumerates the recovery log operation primitives.
type OpKind string

const (
	OpMount    OpKind = "mount"
	OpRemove   OpKind = "remove"
	OpMove     OpKind = "move"
	OpSymlink  OpKind = "symlink"
	OpHardlink OpKind = "hardlink"
	OpReslice  OpKind = "reslice"
	OpChmod    OpKind = "chmod"
	OpSetProp  OpKind = "setprop"
)

// Op is one concrete recovery log operation.
//
// Field reuse per kind:
//
//   - mount:    Path + Node(KindRegular)
//   - remove:   Path
//   - move:     From -> Path, optional Boundary
//   - symlink:  Path + Node(KindSymlink, SymlinkTo), optional Boundary
//   - hardlink: Target -> Path (Node.Propagation carries the link attribute),
//     optional Boundary
//   - reslice:  Path + NewRange
//   - chmod:    Path + Mask
//   - setprop:  Path + Prop
type Op struct {
	Kind     OpKind
	Path     string
	From     string
	Target   string
	Node     Node
	NewRange Range
	Mask     Mask
	Prop     Propagation
	Boundary string
}

// ResolveOptions constrains path resolution.
type ResolveOptions struct {
	// MaxLinks caps symbolic link traversals; zero defaults to 8.
	MaxLinks int
	// Boundary, when non-empty, restricts resolution to the subtree rooted at
	// this relative path (the boundary itself is allowed).
	Boundary string
}

// Verdict classifies a recovery decision.
type Verdict uint8

const (
	// VerdictUnknown means at least one checkpoint-compatible history yields a
	// different object, sub-range, mask or propagation, or fails to resolve.
	VerdictUnknown Verdict = iota
	// VerdictRecoverable means every compatible history yields the exact same
	// binding and it satisfies the tightened policy.
	VerdictRecoverable
	// VerdictDenied means every compatible history yields the same binding but
	// that binding carries permissions beyond the tightened policy.
	VerdictDenied
)

// defaultMaxGapOps is the reference enumeration's default per-window depth.
const defaultMaxGapOps = 2

// String implements fmt.Stringer.
func (v Verdict) String() string {
	switch v {
	case VerdictRecoverable:
		return "Recoverable"
	case VerdictDenied:
		return "Denied"
	default:
		return "Unknown"
	}
}
