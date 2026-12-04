package mip6rrp

import (
	"crypto/rand"
	"encoding/binary"
	"fmt"
	"io"
	"sort"
	"time"
)

const (
	defaultNonceLifetime = 10 * time.Minute
	defaultNonceRotation = time.Minute
	defaultNonceHistory  = 3
	nonceValueBytes      = 16
)

type nonceEntry struct {
	index   uint16
	value   []byte
	created time.Time
	expires time.Time
}

type nonceTable struct {
	rng        io.Reader
	now        func() time.Time
	lifetime   time.Duration
	rotation   time.Duration
	history    int
	current    uint16
	entries    map[uint16]*nonceEntry
	lastCreate time.Time
}

func newNonceTable(
	rng io.Reader,
	now func() time.Time,
	lifetime, rotation time.Duration,
	history int,
) (*nonceTable, error) {
	if rng == nil {
		rng = rand.Reader
	}
	if now == nil {
		now = time.Now
	}
	if lifetime <= 0 {
		lifetime = defaultNonceLifetime
	}
	if rotation <= 0 {
		rotation = defaultNonceRotation
	}
	if history <= 0 {
		history = defaultNonceHistory
	}
	if history > 64 {
		history = 64
	}

	index, err := randomUint16(rng)
	if err != nil {
		return nil, err
	}
	value, err := randomBytes(rng, nonceValueBytes)
	if err != nil {
		return nil, err
	}
	created := now()
	t := &nonceTable{
		rng:        rng,
		now:        now,
		lifetime:   lifetime,
		rotation:   rotation,
		history:    history,
		current:    index,
		entries:    make(map[uint16]*nonceEntry),
		lastCreate: created,
	}
	t.entries[index] = &nonceEntry{
		index:   index,
		value:   value,
		created: created,
		expires: created.Add(lifetime),
	}
	return t, nil
}

func randomBytes(rng io.Reader, n int) ([]byte, error) {
	b := make([]byte, n)
	if _, err := io.ReadFull(rng, b); err != nil {
		return nil, fmt.Errorf("mip6: nonce randomness: %w", err)
	}
	return b, nil
}

func randomUint16(rng io.Reader) (uint16, error) {
	b, err := randomBytes(rng, 2)
	if err != nil {
		return 0, err
	}
	return binary.BigEndian.Uint16(b), nil
}

func (t *nonceTable) purge(now time.Time) int {
	removed := 0
	for index, entry := range t.entries {
		if !now.Before(entry.expires) {
			delete(t.entries, index)
			removed++
		}
	}
	return removed
}

// currentNonce rolls the table if necessary and returns the current index and
// a defensive copy of the nonce value.
func (t *nonceTable) currentNonce() (uint16, []byte, error) {
	now := t.now()
	t.purge(now)
	if _, ok := t.entries[t.current]; !ok || now.Sub(t.lastCreate) >= t.rotation {
		if _, err := t.rotate(); err != nil {
			return 0, nil, err
		}
	}
	entry := t.entries[t.current]
	return entry.index, append([]byte(nil), entry.value...), nil
}

func (t *nonceTable) rotate() (uint16, error) {
	value, err := randomBytes(t.rng, nonceValueBytes)
	if err != nil {
		return 0, err
	}
	created := t.now()
	next := t.current + 1
	// If a 16-bit wrap lands on a still-retained index, replace it. Any old
	// test record for that incarnation is invalidated by the changed nonce.
	delete(t.entries, next)
	t.entries[next] = &nonceEntry{
		index:   next,
		value:   value,
		created: created,
		expires: created.Add(t.lifetime),
	}
	t.current = next
	t.lastCreate = created
	t.trimHistory()
	return next, nil
}

func (t *nonceTable) trimHistory() {
	if t.history < 0 {
		return
	}
	var old []*nonceEntry
	for index, entry := range t.entries {
		if index == t.current {
			continue
		}
		old = append(old, entry)
	}
	if len(old) <= t.history {
		return
	}
	sort.Slice(old, func(i, j int) bool {
		return old[i].created.After(old[j].created)
	})
	for i := t.history; i < len(old); i++ {
		delete(t.entries, old[i].index)
	}
}

func (t *nonceTable) lookup(index uint16) ([]byte, error) {
	now := t.now()
	t.purge(now)
	entry, ok := t.entries[index]
	if !ok {
		return nil, fmt.Errorf("%w: %d", ErrStaleNonceIndex, index)
	}
	if !now.Before(entry.expires) {
		delete(t.entries, index)
		return nil, fmt.Errorf("%w: %d", ErrStaleNonceIndex, index)
	}
	return append([]byte(nil), entry.value...), nil
}

func (t *nonceTable) info(index uint16) (NonceInfo, bool) {
	t.purge(t.now())
	entry, ok := t.entries[index]
	if !ok {
		return NonceInfo{}, false
	}
	return NonceInfo{
		Index:   entry.index,
		Created: entry.created,
		Expires: entry.expires,
	}, true
}

// NonceInfo describes the lifetime of an indexed CN nonce.
type NonceInfo struct {
	Index   uint16
	Created time.Time
	Expires time.Time
}
