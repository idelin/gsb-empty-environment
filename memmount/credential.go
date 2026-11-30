package memmount

import (
	"crypto/subtle"
	"encoding/binary"
	"fmt"
)

// Credential is a recoverable credential for one logical sub-range handle.
// It is bound to the immutable object ID, the exact logical sub-range and
// the effective protection bits observed across every compatible history.
type Credential struct {
	ID          uint64
	Path        string
	Resolved    string
	Object      ObjectID
	Range       Range
	Mask        Mask
	Propagation Propagation
	// Revoked is flipped only by fine-grained invalidation; unrelated
	// credentials keep serving.
	Revoked bool
}

// CredentialStore is an in-memory credential registry supporting
// (object, sub-range) targeted invalidation without tree-wide clears.
type CredentialStore struct {
	next  uint64
	items map[uint64]*Credential
}

// NewCredentialStore returns an empty store.
func NewCredentialStore() *CredentialStore {
	return &CredentialStore{next: 1, items: map[uint64]*Credential{}}
}

// Issue mints a credential from a fully determined RecoveryResult. Unknown or
// denied results never produce credentials.
func (s *CredentialStore) Issue(r RecoveryResult) (*Credential, error) {
	if r.Verdict != VerdictRecoverable {
		return nil, fmt.Errorf("%w: verdict %s", ErrPolicy, r.Verdict)
	}
	id := s.next
	s.next++
	c := &Credential{
		ID:          id,
		Path:        r.Path,
		Resolved:    r.Resolved,
		Object:      r.Object,
		Range:       r.Range,
		Mask:        r.Mask,
		Propagation: r.Propagation,
	}
	s.items[id] = c
	return c, nil
}

// Get returns the stored credential.
func (s *CredentialStore) Get(id uint64) (*Credential, bool) {
	c, ok := s.items[id]
	return c, ok
}

// Validate reports whether the credential is live and still matches the
// presented binding.
func (s *CredentialStore) Validate(id uint64, obj ObjectID, r Range, mask Mask) error {
	c, ok := s.items[id]
	if !ok {
		return ErrNotFound
	}
	if c.Revoked {
		return ErrRevoked
	}
	if c.Object != obj || c.Range != r || c.Mask != mask {
		return ErrInvalidNode
	}
	return nil
}

// RevokeRange invalidates precisely the live credentials bound to object obj
// whose sub-range overlaps [offset, offset+len). Credentials on other
// objects, disjoint ranges or other mount branches remain untouched. It
// returns the number of credentials invalidated.
func (s *CredentialStore) RevokeRange(obj ObjectID, r Range) int {
	revoked := 0
	for _, c := range s.items {
		if c.Revoked || c.Object != obj {
			continue
		}
		if c.Range.Overlaps(r) {
			c.Revoked = true
			revoked++
		}
	}
	return revoked
}

// RevokeObject invalidates every live credential bound to object obj while
// leaving all other objects' credentials intact.
func (s *CredentialStore) RevokeObject(obj ObjectID) int {
	revoked := 0
	for _, c := range s.items {
		if c.Revoked || c.Object != obj {
			continue
		}
		c.Revoked = true
		revoked++
	}
	return revoked
}

// Len reports the number of stored credentials, revoked or live.
func (s *CredentialStore) Len() int { return len(s.items) }

// LiveCount reports the number of non-revoked credentials.
func (s *CredentialStore) LiveCount() int {
	n := 0
	for _, c := range s.items {
		if !c.Revoked {
			n++
		}
	}
	return n
}

func constantTimeEqual(a, b []byte) bool {
	return subtle.ConstantTimeCompare(a, b) == 1
}

func uint64Bytes(v uint64) []byte {
	buf := make([]byte, 8)
	binary.BigEndian.PutUint64(buf, v)
	return buf
}
