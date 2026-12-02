package pcp

import (
	"sync"
	"time"
)

// InternalKey identifies an internal endpoint independent of the client
// selected Mapping Nonce.
type InternalKey struct {
	Address      Address
	Protocol     uint8
	InternalPort uint16
}

// ExternalKey identifies a translated external endpoint.
type ExternalKey struct {
	Address  Address
	Protocol uint8
	Port     uint16
}

// Key is the strict ownership tuple required by this implementation.
type Key struct {
	InternalAddr Address
	Protocol     uint8
	InternalPort uint16
	Nonce        Nonce
}

// InternalKey returns the non-nonce internal identity.
func (k Key) InternalKey() InternalKey {
	return InternalKey{
		Address:      k.InternalAddr,
		Protocol:     k.Protocol,
		InternalPort: k.InternalPort,
	}
}

// Mapping is one active MAP or PEER pinhole.
type Mapping struct {
	Key          Key
	Opcode       Opcode
	ExternalAddr Address
	ExternalPort uint16
	RemoteAddr   Address
	RemotePort   uint16
	Filters      []Filter

	PreferFailure     bool
	RequestedLifetime uint32
	Lifetime          uint32
	CreatedAt         time.Time
	UpdatedAt         time.Time
	ExpiresAt         time.Time
}

// Active reports whether the mapping has not expired at now. A zero
// ExpiresAt means that no time-based expiry is recorded.
func (m Mapping) Active(now time.Time) bool {
	return m.ExpiresAt.IsZero() || m.ExpiresAt.After(now)
}

// RemainingLifetime returns the number of whole seconds remaining.
func (m Mapping) RemainingLifetime(now time.Time) uint32 {
	if !m.Active(now) {
		return 0
	}
	remaining := m.ExpiresAt.Sub(now)
	if remaining <= 0 {
		return 0
	}
	seconds := uint64(remaining / time.Second)
	if seconds > uint64(^uint32(0)) {
		return ^uint32(0)
	}
	return uint32(seconds)
}

// AllowsRemote applies MAP FILTER entries or the implicit PEER endpoint
// restriction. A MAP mapping without FILTER options permits every remote
// endpoint.
func (m Mapping) AllowsRemote(remoteAddr Address, remotePort uint16) bool {
	if m.Opcode == OpPeer {
		return endpointMatches(m.RemoteAddr, m.RemotePort, remoteAddr, remotePort)
	}
	if len(m.Filters) == 0 {
		return true
	}
	for _, filter := range m.Filters {
		if filter.Matches(remoteAddr, remotePort) {
			return true
		}
	}
	return false
}

func endpointMatches(wantAddr Address, wantPort uint16, gotAddr Address, gotPort uint16) bool {
	if wantPort != 0 && wantPort != gotPort {
		return false
	}
	if !wantAddr.IsWildcard() && wantAddr != gotAddr {
		return false
	}
	return true
}

// Table is a concurrency-safe mapping table. The primary key is the full
// ownership tuple; secondary indexes detect nonce reuse and external
// port contention without exposing another client's mapping.
type Table struct {
	mu       sync.RWMutex
	now      func() time.Time
	mappings map[Key]*Mapping
	internal map[InternalKey]Key
	external map[ExternalKey]Key
	clients  map[Address]map[Key]struct{}
}

// NewTable creates an empty table using time.Now.
func NewTable() *Table {
	return NewTableWithClock(time.Now)
}

// NewTableWithClock creates an empty table with an injectable clock.
func NewTableWithClock(now func() time.Time) *Table {
	if now == nil {
		now = time.Now
	}
	return &Table{
		now:      now,
		mappings: make(map[Key]*Mapping),
		internal: make(map[InternalKey]Key),
		external: make(map[ExternalKey]Key),
		clients:  make(map[Address]map[Key]struct{}),
	}
}

// SetClock replaces the clock used for expiry checks.
func (t *Table) SetClock(now func() time.Time) {
	t.mu.Lock()
	defer t.mu.Unlock()
	if now != nil {
		t.now = now
	}
}

// Len returns the number of mappings.
func (t *Table) Len() int {
	t.mu.RLock()
	defer t.mu.RUnlock()
	return len(t.mappings)
}

// Clear removes every mapping and all indexes. It is used by server
// restart/epoch reset handling.
func (t *Table) Clear() int {
	t.mu.Lock()
	defer t.mu.Unlock()
	count := len(t.mappings)
	t.mappings = make(map[Key]*Mapping)
	t.internal = make(map[InternalKey]Key)
	t.external = make(map[ExternalKey]Key)
	t.clients = make(map[Address]map[Key]struct{})
	return count
}

// Get returns a copy of the mapping for the exact ownership tuple.
func (t *Table) Get(key Key) (Mapping, bool) {
	t.mu.RLock()
	defer t.mu.RUnlock()
	mapping, ok := t.mappings[key]
	if !ok {
		return Mapping{}, false
	}
	return cloneMapping(mapping), true
}

// FindInternal returns the mapping owning an internal endpoint identity.
func (t *Table) FindInternal(id InternalKey) (Mapping, bool) {
	t.mu.RLock()
	defer t.mu.RUnlock()
	key, ok := t.internal[id]
	if !ok {
		return Mapping{}, false
	}
	mapping, ok := t.mappings[key]
	if !ok {
		return Mapping{}, false
	}
	return cloneMapping(mapping), true
}

// FindExternal returns the mapping occupying an external endpoint.
func (t *Table) FindExternal(id ExternalKey) (Mapping, bool) {
	t.mu.RLock()
	defer t.mu.RUnlock()
	key, ok := t.external[id]
	if !ok {
		return Mapping{}, false
	}
	mapping, ok := t.mappings[key]
	if !ok {
		return Mapping{}, false
	}
	return cloneMapping(mapping), true
}

// Snapshot returns copies of all mappings.
func (t *Table) Snapshot() []Mapping {
	t.mu.RLock()
	defer t.mu.RUnlock()
	result := make([]Mapping, 0, len(t.mappings))
	for _, mapping := range t.mappings {
		result = append(result, cloneMapping(mapping))
	}
	return result
}

// Upsert inserts or replaces a mapping and maintains all indexes.
func (t *Table) Upsert(mapping *Mapping) {
	if mapping == nil {
		return
	}
	t.mu.Lock()
	defer t.mu.Unlock()
	if old, exists := t.mappings[mapping.Key]; exists {
		t.removeIndexesLocked(old)
	}
	stored := cloneMapping(mapping)
	t.mappings[mapping.Key] = &stored
	t.internal[mapping.Key.InternalKey()] = mapping.Key
	externalID := ExternalKey{
		Address:  mapping.ExternalAddr,
		Protocol: mapping.Key.Protocol,
		Port:     mapping.ExternalPort,
	}
	t.external[externalID] = mapping.Key
	clientMappings, ok := t.clients[mapping.Key.InternalAddr]
	if !ok {
		clientMappings = make(map[Key]struct{})
		t.clients[mapping.Key.InternalAddr] = clientMappings
	}
	clientMappings[mapping.Key] = struct{}{}
}

// Delete removes the exact ownership tuple.
func (t *Table) Delete(key Key) (Mapping, bool) {
	t.mu.Lock()
	defer t.mu.Unlock()
	mapping, ok := t.mappings[key]
	if !ok {
		return Mapping{}, false
	}
	copied := cloneMapping(mapping)
	t.removeIndexesLocked(mapping)
	delete(t.mappings, key)
	return copied, true
}

// DeleteInternal removes the mapping indexed by internal identity. The
// caller must compare Mapping.Nonce before calling for ownership checks.
func (t *Table) DeleteInternal(id InternalKey) (Mapping, bool) {
	t.mu.Lock()
	key, ok := t.internal[id]
	t.mu.Unlock()
	if !ok {
		return Mapping{}, false
	}
	return t.Delete(key)
}

// DeleteClient removes every mapping owned by an internal address.
func (t *Table) DeleteClient(internalAddr Address) int {
	t.mu.RLock()
	keys := make([]Key, 0, len(t.clients[internalAddr]))
	for key := range t.clients[internalAddr] {
		keys = append(keys, key)
	}
	t.mu.RUnlock()

	count := 0
	for _, key := range keys {
		if _, ok := t.Delete(key); ok {
			count++
		}
	}
	return count
}

// Expire removes mappings whose ExpiresAt has passed and returns copies
// of the removed mappings.
func (t *Table) Expire(now time.Time) []Mapping {
	if now.IsZero() {
		now = t.now()
	}
	t.mu.Lock()
	defer t.mu.Unlock()
	var expired []Mapping
	for key, mapping := range t.mappings {
		if mapping.Active(now) {
			continue
		}
		expired = append(expired, cloneMapping(mapping))
		t.removeIndexesLocked(mapping)
		delete(t.mappings, key)
	}
	return expired
}

// LookupTraffic finds an active mapping for an inbound packet and applies
// its FILTER/PEER allowlist. It returns false when no authorized mapping
// permits the remote endpoint.
func (t *Table) LookupTraffic(internalAddr Address, protocol uint8, internalPort uint16, remoteAddr Address, remotePort uint16) (Mapping, bool) {
	t.Expire(time.Time{})
	id := InternalKey{Address: internalAddr, Protocol: protocol, InternalPort: internalPort}
	mapping, ok := t.FindInternal(id)
	if !ok || !mapping.Active(t.now()) {
		return Mapping{}, false
	}
	if !mapping.AllowsRemote(remoteAddr, remotePort) {
		return Mapping{}, false
	}
	return mapping, true
}

func (t *Table) removeIndexesLocked(mapping *Mapping) {
	delete(t.internal, mapping.Key.InternalKey())
	delete(t.external, ExternalKey{
		Address:  mapping.ExternalAddr,
		Protocol: mapping.Key.Protocol,
		Port:     mapping.ExternalPort,
	})
	if clientMappings, ok := t.clients[mapping.Key.InternalAddr]; ok {
		delete(clientMappings, mapping.Key)
		if len(clientMappings) == 0 {
			delete(t.clients, mapping.Key.InternalAddr)
		}
	}
}

func cloneMapping(mapping *Mapping) Mapping {
	copied := *mapping
	if mapping.Filters != nil {
		copied.Filters = append([]Filter(nil), mapping.Filters...)
	}
	return copied
}
