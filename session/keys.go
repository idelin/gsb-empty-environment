// Package session maintains the multi-generation session key ring used by the
// tunnel control plane for smooth rekeying.
//
// At any time three generations are tracked:
//
//   - Current: the active key generation used to issue and protect new
//     sessions.
//   - Next: a pre-generated generation waiting to be promoted on the next
//     rotation, so rotation never blocks on key generation.
//   - Previous: the generation demoted from Current at the last rotation; it
//     remains available for in-flight sessions until its overlap timeout,
//     after which its key material is zeroed and the slot dropped.
//
// Rotation is atomic under a mutex. Rotating again before the Previous
// generation's overlap deadline evicts (zeroes) the older generation, keeping
// the ring to three slots. All key material is zeroed in place on expiry,
// eviction, or explicit Zero.
package session

import (
	"crypto/rand"
	"errors"
	"sync"
	"time"
)

// KeySize is the session key material size in bytes (256 bits).
const KeySize = 32

var (
	// ErrUnknownGeneration is returned when no live generation has the id.
	ErrUnknownGeneration = errors.New("session: unknown key generation")
	// ErrGenerationExpired is returned when the generation timed out and its
	// key material was zeroed.
	ErrGenerationExpired = errors.New("session: key generation expired and zeroed")
)

// Generation is one key generation. Key is the raw session secret; callers
// may derive directional send/recv keys with their KDF of choice.
type Generation struct {
	// ID is the monotonically increasing generation number.
	ID uint64
	// Key is the 32-byte key material. Nil after zeroing.
	Key []byte
	// BornAt is when the generation was created.
	BornAt time.Time
	// ExpiresAt is the zeroing deadline for demoted generations. The zero
	// value means the generation is an active role (Current/Next) and does
	// not expire by timeout.
	ExpiresAt time.Time
}

// zero wipes the key bytes in place and drops the slice.
func (g *Generation) zero() {
	if g == nil {
		return
	}
	for i := range g.Key {
		g.Key[i] = 0
	}
	g.Key = nil
}

// clone returns a deep copy safe for callers to retain.
func (g *Generation) clone() *Generation {
	if g == nil {
		return nil
	}
	cp := &Generation{ID: g.ID, BornAt: g.BornAt, ExpiresAt: g.ExpiresAt}
	if len(g.Key) > 0 {
		cp.Key = append([]byte(nil), g.Key...)
	}
	return cp
}

// KeyRing holds the Previous/Current/Next generations. It is safe for
// concurrent use.
type KeyRing struct {
	mu sync.Mutex

	// overlapTTL is how long a demoted Current generation stays available
	// after rotation (the old-session drain window).
	overlapTTL time.Duration

	// randRead is indirection for deterministic tests if needed.
	randRead func([]byte) (int, error)

	sequence uint64
	previous *Generation
	current  *Generation
	next     *Generation
}

// NewKeyRing creates a ring with a fresh Current (ID 1) and Next (ID 2)
// generation. overlapTTL is the lifetime of a demoted Previous generation;
// use e.g. several minutes matching the session drain window.
func NewKeyRing(overlapTTL time.Duration) *KeyRing {
	r := &KeyRing{overlapTTL: overlapTTL, randRead: rand.Read}
	r.current = r.newGeneration(time.Now())
	r.next = r.newGeneration(time.Now())
	return r
}

// NewKeyRingWithRandomness allows injecting a key source (mainly tests).
func NewKeyRingWithRandomness(overlapTTL time.Duration, read func([]byte) (int, error), now time.Time) *KeyRing {
	r := &KeyRing{overlapTTL: overlapTTL, randRead: read}
	r.current = r.newGeneration(now)
	r.next = r.newGeneration(now)
	return r
}

func (r *KeyRing) newGeneration(born time.Time) *Generation {
	r.sequence++
	key := make([]byte, KeySize)
	if _, err := r.randRead(key); err != nil {
		panic("session: key generation failed: " + err.Error())
	}
	return &Generation{ID: r.sequence, Key: key, BornAt: born}
}

// Current returns a copy of the active generation (nil if Zero was called).
func (r *KeyRing) Current() *Generation {
	r.mu.Lock()
	defer r.mu.Unlock()
	return r.current.clone()
}

// Previous returns a copy of the retiring generation, or nil when absent or
// already purged.
func (r *KeyRing) Previous() *Generation {
	r.mu.Lock()
	defer r.mu.Unlock()
	return r.previous.clone()
}

// Next returns a copy of the pre-generated upcoming generation.
func (r *KeyRing) Next() *Generation {
	r.mu.Lock()
	defer r.mu.Unlock()
	return r.next.clone()
}

// CurrentKey returns a copy of the active key material.
func (r *KeyRing) CurrentKey() ([]byte, error) {
	r.mu.Lock()
	defer r.mu.Unlock()
	if r.current == nil || len(r.current.Key) == 0 {
		return nil, ErrUnknownGeneration
	}
	return append([]byte(nil), r.current.Key...), nil
}

// KeyForGeneration returns a copy of the live key for id. It resolves keys
// from all three roles so in-flight sessions under the Previous generation
// keep working during the overlap window. Expired/zeroed or unknown ids
// return an error.
func (r *KeyRing) KeyForGeneration(id uint64) ([]byte, error) {
	r.mu.Lock()
	defer r.mu.Unlock()
	for _, g := range []*Generation{r.previous, r.current, r.next} {
		if g != nil && g.ID == id {
			if len(g.Key) == 0 {
				return nil, ErrGenerationExpired
			}
			return append([]byte(nil), g.Key...), nil
		}
	}
	return nil, ErrUnknownGeneration
}

// Rotate performs one smooth transition at time now:
//
//	Purge expired Previous (zeroing it);
//	evict any unexpired Previous (two generations old) and zero it;
//	demote Current -> Previous with ExpiresAt = now + overlapTTL;
//	promote Next -> Current;
//	mint a fresh Next.
//
// It returns the ID of the new Current generation.
func (r *KeyRing) Rotate(now time.Time) uint64 {
	r.mu.Lock()
	defer r.mu.Unlock()
	r.purgeExpiredLocked(now)

	if r.previous != nil {
		// The ring keeps exactly one retiring generation. A second rotation
		// inside the overlap window supersedes the older one.
		r.previous.zero()
		r.previous = nil
	}

	oldCurrent := r.current
	oldCurrent.ExpiresAt = now.Add(r.overlapTTL)
	r.previous = oldCurrent

	r.current = r.next
	r.current.ExpiresAt = time.Time{}

	r.next = r.newGeneration(now)
	return r.current.ID
}

// PurgeExpired zeroes and drops the Previous generation once its deadline is
// reached (now >= ExpiresAt). It returns the purged generation IDs.
func (r *KeyRing) PurgeExpired(now time.Time) []uint64 {
	r.mu.Lock()
	defer r.mu.Unlock()
	return r.purgeExpiredLocked(now)
}

func (r *KeyRing) purgeExpiredLocked(now time.Time) []uint64 {
	if r.previous == nil || r.previous.ExpiresAt.IsZero() {
		return nil
	}
	if now.Before(r.previous.ExpiresAt) {
		return nil
	}
	id := r.previous.ID
	r.previous.zero()
	r.previous = nil
	return []uint64{id}
}

// Zero wipes every generation's key material and empties the ring. Called on
// shutdown or when the whole session must be invalidated.
func (r *KeyRing) Zero() {
	r.mu.Lock()
	defer r.mu.Unlock()
	r.previous.zero()
	r.current.zero()
	r.next.zero()
	r.previous = nil
	r.current = nil
	r.next = nil
}
