package llbsolver

import (
	"context"
	"crypto/sha256"
	"encoding/hex"
)

// ExecFunc produces the output of a vertex once every input has resolved.
// ctx is cancelled only when all waiters on the vertex have withdrawn.
type ExecFunc func(ctx context.Context, inputs []*Result) (*Output, error)

// SlowChecksum computes the slow-path content checksum of a vertex, for
// example a checksum of a source directory after applying ignore masks.
// It is invoked lazily and asynchronously, only after a fast-digest miss.
type SlowChecksum func(ctx context.Context) (string, error)

// Op is one instruction node in the unresolved LLB graph. An Op is
// content-addressed by Meta together with the recursive content of Inputs;
// the ID field is a human-readable label and never participates in identity.
type Op struct {
	// ID is a caller-assigned label used in errors and diagnostics.
	ID string
	// Meta identifies the instruction (command, mounts, filter masks, ...).
	Meta string
	// Inputs are the upstream output ports connected to this op.
	Inputs []*Output
	// Exec builds the vertex output. It must be non-nil.
	Exec ExecFunc
	// Slow optionally provides the slow content checksum used by the second
	// cache stage.
	Slow SlowChecksum
}

// Output is a connection port: the output produced by Op.
type Output struct {
	// Op is the op that produced the port, when known.
	Op *Op
	// Payload is the arbitrary vertex output handed to downstream vertices.
	Payload any
}

// Out returns the output port of op.
func (op *Op) Out() *Output {
	return &Output{Op: op}
}

// digest returns the recursive content digest of the op. The digest folds in
// the op's own Meta and the digest of every input op, so two structurally
// identical sub-graphs hash identically even when their labels differ.
func (op *Op) digest() string {
	h := sha256.New()
	h.Write([]byte(op.Meta))
	h.Write([]byte{0})
	for _, in := range op.Inputs {
		h.Write([]byte(in.Op.digest()))
		h.Write([]byte{0})
	}
	return hex.EncodeToString(h.Sum(nil))
}
