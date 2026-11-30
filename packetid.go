package qos2

import (
	"fmt"
	"sort"
	"sync"
)

const (
	// MinPacketID is the smallest valid MQTT Packet Identifier.
	MinPacketID uint16 = 1
	// MaxPacketID is the largest valid MQTT Packet Identifier.
	MaxPacketID uint16 = 65535
	// DefaultReceiveMaximum is the MQTT 5.0 default when the Receive Maximum
	// property is absent.
	DefaultReceiveMaximum uint16 = 65535
)

// PacketIDPoolState is the serialisable form of a PacketIDPool.
type PacketIDPoolState struct {
	Next  uint16   `json:"next"`
	InUse []uint16 `json:"in_use,omitempty"`
}

// PacketIDPool allocates the 16-bit Packet Identifiers used by QoS 1 and
// QoS 2. Allocation advances monotonically from the last allocated identifier
// and wraps at 65535, so a released identifier is not reused until the whole
// space has been traversed. This keeps stale acknowledgements from colliding
// with a newly allocated packet as long as possible while still making every
// identifier recyclable.
type PacketIDPool struct {
	mu   sync.Mutex
	next uint16
	used map[uint16]struct{}
}

// NewPacketIDPool returns an empty pool. The first acquired identifier is 1.
func NewPacketIDPool() *PacketIDPool {
	return &PacketIDPool{next: MinPacketID, used: make(map[uint16]struct{})}
}

// Acquire returns an unused Packet Identifier. It returns ErrPacketIDExhausted
// when all 65535 identifiers are in use.
func (p *PacketIDPool) Acquire() (uint16, error) {
	p.mu.Lock()
	defer p.mu.Unlock()
	return p.acquireLocked()
}

func (p *PacketIDPool) acquireLocked() (uint16, error) {
	if len(p.used) >= int(MaxPacketID) {
		return 0, ErrPacketIDExhausted
	}
	if p.used == nil {
		p.used = make(map[uint16]struct{})
	}
	id := normalizeID(p.next)
	for i := 0; i < int(MaxPacketID); i++ {
		if _, exists := p.used[id]; !exists {
			p.used[id] = struct{}{}
			p.next = nextID(id)
			return id, nil
		}
		id = nextID(id)
	}
	return 0, ErrPacketIDExhausted
}

// Release makes packetID available after the allocation cursor wraps around.
// Releasing a zero or currently-unused identifier is a no-op.
func (p *PacketIDPool) Release(packetID uint16) {
	p.mu.Lock()
	defer p.mu.Unlock()
	if packetID == 0 || p.used == nil {
		return
	}
	delete(p.used, packetID)
}

// InUse reports whether packetID is currently allocated.
func (p *PacketIDPool) InUse(packetID uint16) bool {
	p.mu.Lock()
	defer p.mu.Unlock()
	_, ok := p.used[packetID]
	return ok
}

// Len returns the number of allocated identifiers.
func (p *PacketIDPool) Len() int {
	p.mu.Lock()
	defer p.mu.Unlock()
	return len(p.used)
}

// Next returns the identifier the cursor will consider first on the next
// Acquire. It may still be in use; Acquire skips used identifiers.
func (p *PacketIDPool) Next() uint16 {
	p.mu.Lock()
	defer p.mu.Unlock()
	return normalizeID(p.next)
}

// Reset empties the pool and moves the allocation cursor back to 1.
func (p *PacketIDPool) Reset() {
	p.mu.Lock()
	defer p.mu.Unlock()
	p.next = MinPacketID
	p.used = make(map[uint16]struct{})
}

// Snapshot returns a stable copy of the pool state.
func (p *PacketIDPool) Snapshot() PacketIDPoolState {
	p.mu.Lock()
	defer p.mu.Unlock()
	state := PacketIDPoolState{Next: normalizeID(p.next), InUse: make([]uint16, 0, len(p.used))}
	for id := range p.used {
		state.InUse = append(state.InUse, id)
	}
	sort.Slice(state.InUse, func(i, j int) bool { return state.InUse[i] < state.InUse[j] })
	return state
}

// Restore replaces the pool contents from persisted state.
func (p *PacketIDPool) Restore(state PacketIDPoolState) error {
	next := state.Next
	if next == 0 {
		next = MinPacketID
	}
	used := make(map[uint16]struct{}, len(state.InUse))
	for _, id := range state.InUse {
		if id == 0 {
			return fmt.Errorf("%w: packet identifier zero", ErrInvalidSnapshot)
		}
		if _, duplicate := used[id]; duplicate {
			return fmt.Errorf("%w: duplicate packet identifier %d", ErrInvalidSnapshot, id)
		}
		used[id] = struct{}{}
	}

	p.mu.Lock()
	defer p.mu.Unlock()
	p.next = normalizeID(next)
	p.used = used
	return nil
}

func normalizeID(id uint16) uint16 {
	if id == 0 {
		return MinPacketID
	}
	return id
}

func nextID(id uint16) uint16 {
	if id >= MaxPacketID {
		return MinPacketID
	}
	return id + 1
}
