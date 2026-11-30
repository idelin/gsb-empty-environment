package memmount

import (
	"bytes"
	"crypto/hmac"
	"crypto/sha256"
	"encoding/base64"
	"fmt"
	"sort"
)

// Digest is a SHA-256 content digest over the canonical manifest encoding.
type Digest [sha256.Size]byte

// String returns the base64 representation.
func (d Digest) String() string { return base64.StdEncoding.EncodeToString(d[:]) }

// Manifest binds one directory level of the mount view to immutable content
// objects, protection masks, precise sub-ranges, propagation attributes and
// the cryptographic digest of its parent manifest.
type Manifest struct {
	// Level is the directory depth this manifest certifies (root is 0).
	Level int
	// PathPrefix is the relative directory whose entries Bindings certify.
	PathPrefix string
	// Bindings are the exact nodes attested at this level.
	Bindings []Attested
	// ParentDigest chains the manifest hierarchy; the root manifest uses the
	// zero digest.
	ParentDigest Digest
	// Digest is filled by ComputeDigest over the canonical encoding.
	Digest Digest
	// Signature is produced and checked by a host Verifier.
	Signature []byte
}

// canonical renders the signable/digestable bytes. The encoding is
// length-prefixed and fully deterministic, and deliberately covers every
// security-relevant field.
func (m *Manifest) canonical() []byte {
	var b bytes.Buffer
	writeField := func(s string) {
		b.Write(uint64Bytes(uint64(len(s))))
		b.WriteString(s)
	}
	writeField(fmt.Sprintf("%d", m.Level))
	writeField(m.PathPrefix)
	writeField(digestBytes(m.ParentDigest))

	bindings := append([]Attested(nil), m.Bindings...)
	sort.SliceStable(bindings, func(i, j int) bool { return bindings[i].Path < bindings[j].Path })
	for _, e := range bindings {
		writeField(e.Path)
		if e.Missing {
			b.WriteByte(1)
			continue
		}
		b.WriteByte(0)
		n := e.Node
		writeField(fmt.Sprintf("%d", n.Kind))
		writeField(string(n.Object))
		writeField(fmt.Sprintf("%d:%d", n.Range.Offset, n.Range.Len))
		writeField(fmt.Sprintf("%d", n.Mask))
		writeField(fmt.Sprintf("%d", n.Propagation))
		writeField(n.SymlinkTo)
	}
	return b.Bytes()
}

// ComputeDigest returns the digest of the canonical encoding.
func (m *Manifest) ComputeDigest() Digest {
	return sha256.Sum256(m.canonical())
}

// Sign computes the digest and asks the host verifier for a signature over
// it, keeping the whole flow on in-memory bytes.
func (m *Manifest) Sign(v Signer) error {
	m.Digest = m.ComputeDigest()
	sig, err := v.Sign(m.Digest[:])
	if err != nil {
		return err
	}
	m.Signature = sig
	return nil
}

// Verify checks the digest self-consistency, the parent-chain digest and the
// host signature. parent is nil for a root manifest.
func (m *Manifest) Verify(v Verifier, parent *Manifest) error {
	if m.ComputeDigest() != m.Digest {
		return ErrDigest
	}
	if parent == nil {
		var zero Digest
		if m.ParentDigest != zero {
			return ErrParentDigest
		}
	} else {
		if parent.ComputeDigest() != m.ParentDigest {
			return ErrParentDigest
		}
	}
	ok, err := v.Verify(m.Digest[:], m.Signature)
	if err != nil {
		return err
	}
	if !ok {
		return ErrSignature
	}
	return nil
}

// VerifyChain validates an ordered root-to-leaf manifest hierarchy.
func VerifyChain(v Verifier, manifests []Manifest) error {
	var parent *Manifest
	for i := range manifests {
		m := &manifests[i]
		if err := m.Verify(v, parent); err != nil {
			return fmt.Errorf("manifest level %d: %w", m.Level, err)
		}
		parent = m
	}
	return nil
}

func digestBytes(d Digest) string {
	return base64.StdEncoding.EncodeToString(d[:])
}

// Signer is the host-side in-memory signing interface.
type Signer interface {
	Sign(digest []byte) ([]byte, error)
}

// Verifier checks a host signature over in-memory digest bytes.
type Verifier interface {
	Verify(digest, signature []byte) (bool, error)
}

// HMACSigner is a self-contained HMAC-SHA256 host signer/verifier operating
// purely on in-memory keys.
type HMACSigner struct {
	key []byte
}

// NewHMACSigner constructs an HMAC signer from an in-memory key.
func NewHMACSigner(key []byte) *HMACSigner {
	cp := append([]byte(nil), key...)
	return &HMACSigner{key: cp}
}

// Sign implements Signer.
func (h *HMACSigner) Sign(digest []byte) ([]byte, error) {
	mac := hmac.New(sha256.New, h.key)
	mac.Write(digest)
	return mac.Sum(nil), nil
}

// Verify implements Verifier in constant time.
func (h *HMACSigner) Verify(digest, signature []byte) (bool, error) {
	mac := hmac.New(sha256.New, h.key)
	mac.Write(digest)
	return constantTimeEqual(mac.Sum(nil), signature), nil
}

// SignedCheckpoint pairs a partial checkpoint with a host signature over its
// canonical digest. Gap entry/exit boundaries are validated through it before
// any recovery decision trusts them.
type SignedCheckpoint struct {
	Checkpoint Checkpoint
	Digest     Digest
	Signature  []byte
}

// CanonicalDigest computes the digest of a checkpoint's attestations.
func (c Checkpoint) CanonicalDigest() Digest {
	var b bytes.Buffer
	entries := append([]Attested(nil), c.Entries...)
	sort.SliceStable(entries, func(i, j int) bool { return entries[i].Path < entries[j].Path })
	for _, e := range entries {
		b.Write(uint64Bytes(uint64(len(e.Path))))
		b.WriteString(e.Path)
		if e.Missing {
			b.WriteByte(1)
			continue
		}
		b.WriteByte(0)
		n := e.Node
		b.WriteString(fmt.Sprintf("%d|%s|%d:%d|%d|%d|%s",
			n.Kind, n.Object, n.Range.Offset, n.Range.Len, n.Mask, n.Propagation, n.SymlinkTo))
	}
	return sha256.Sum256(b.Bytes())
}

// SignCheckpoint produces a signed in-memory checkpoint.
func SignCheckpoint(v Signer, c Checkpoint) (SignedCheckpoint, error) {
	sc := SignedCheckpoint{Checkpoint: c, Digest: c.CanonicalDigest()}
	sig, err := v.Sign(sc.Digest[:])
	if err != nil {
		return SignedCheckpoint{}, err
	}
	sc.Signature = sig
	return sc, nil
}

// Verify validates the checkpoint digest and host signature.
func (sc SignedCheckpoint) Verify(v Verifier) error {
	if sc.Checkpoint.CanonicalDigest() != sc.Digest {
		return ErrDigest
	}
	ok, err := v.Verify(sc.Digest[:], sc.Signature)
	if err != nil {
		return err
	}
	if !ok {
		return ErrSignature
	}
	return nil
}
