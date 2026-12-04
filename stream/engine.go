package stream

import (
	"sync"
	"time"
)

// Engine is an embeddable in-memory service hosting many named streams. It is
// safe for concurrent use; each individual stream additionally carries its
// own lock so operations on different streams never contend.
type Engine struct {
	mu      sync.RWMutex
	streams map[string]*Stream
	clock   func() time.Time
}

// NewEngine creates an empty engine using time.Now as the clock.
func NewEngine() *Engine {
	return NewEngineWithClock(time.Now)
}

// NewEngineWithClock creates an empty engine whose streams are driven by the
// supplied clock.
func NewEngineWithClock(clock func() time.Time) *Engine {
	if clock == nil {
		clock = time.Now
	}
	return &Engine{
		streams: make(map[string]*Stream),
		clock:   clock,
	}
}

// Stream returns the named stream, or nil when it does not exist.
func (e *Engine) Stream(name string) *Stream {
	e.mu.RLock()
	defer e.mu.RUnlock()
	return e.streams[name]
}

// CreateStream creates and registers an empty stream. It returns
// ErrStreamNotFound-free existence semantics: an existing stream is returned
// as-is.
func (e *Engine) CreateStream(name string) *Stream {
	e.mu.Lock()
	defer e.mu.Unlock()
	if s, ok := e.streams[name]; ok {
		return s
	}
	s := NewStreamWithClock(e.clock)
	s.name = name
	e.streams[name] = s
	return s
}

// DropStream removes a stream and all of its groups.
func (e *Engine) DropStream(name string) bool {
	e.mu.Lock()
	defer e.mu.Unlock()
	if _, ok := e.streams[name]; !ok {
		return false
	}
	delete(e.streams, name)
	return true
}

// StreamNames returns all registered stream names, unsorted.
func (e *Engine) StreamNames() []string {
	e.mu.RLock()
	defer e.mu.RUnlock()
	names := make([]string, 0, len(e.streams))
	for name := range e.streams {
		names = append(names, name)
	}
	return names
}

// getOrCreate resolves a stream, creating it when create is true.
func (e *Engine) getOrCreate(name string, create bool) (*Stream, error) {
	e.mu.RLock()
	s, ok := e.streams[name]
	e.mu.RUnlock()
	if ok {
		return s, nil
	}
	if !create {
		return nil, ErrStreamNotFound
	}

	e.mu.Lock()
	defer e.mu.Unlock()
	if s, ok := e.streams[name]; ok {
		return s, nil
	}
	s = NewStreamWithClock(e.clock)
	s.name = name
	e.streams[name] = s
	return s, nil
}

// XAdd creates the stream implicitly (unless opts.NoMKStream is set) and
// appends an entry. See Stream.XAdd for the ID rules.
func (e *Engine) XAdd(name, idArg string, vals []string, opts AddOptions) (ID, error) {
	s, err := e.getOrCreate(name, !opts.NoMKStream)
	if err != nil {
		return ID{}, err
	}
	return s.XAdd(idArg, vals, opts)
}

// XTrim trims an existing stream.
func (e *Engine) XTrim(name string, spec TrimSpec) (int64, error) {
	s, err := e.getOrCreate(name, false)
	if err != nil {
		return 0, err
	}
	return s.XTrim(spec)
}

// XDel deletes entries from an existing stream.
func (e *Engine) XDel(name string, ids ...ID) (int64, error) {
	s, err := e.getOrCreate(name, false)
	if err != nil {
		return 0, err
	}
	return s.XDel(ids...)
}

// XRange reads an inclusive ID range from an existing stream.
func (e *Engine) XRange(name string, min, max ID, count int64) ([]Entry, error) {
	s, err := e.getOrCreate(name, false)
	if err != nil {
		return nil, err
	}
	return s.XRange(min, max, count)
}

// XRevRange reads an inclusive ID range in reverse from an existing stream.
func (e *Engine) XRevRange(name string, max, min ID, count int64) ([]Entry, error) {
	s, err := e.getOrCreate(name, false)
	if err != nil {
		return nil, err
	}
	return s.XRevRange(max, min, count)
}

// XGroupCreate creates a consumer group. With mkStream true the stream is
// created implicitly when missing.
func (e *Engine) XGroupCreate(name, group, startID string, mkStream bool) error {
	s, err := e.getOrCreate(name, mkStream)
	if err != nil {
		return err
	}
	return s.XGroupCreate(group, startID, mkStream)
}

// XDestroyGroup removes a consumer group.
func (e *Engine) XDestroyGroup(name, group string) error {
	s, err := e.getOrCreate(name, false)
	if err != nil {
		return err
	}
	return s.XDestroyGroup(group)
}

// XGroupDelConsumer deletes a consumer inside a group.
func (e *Engine) XGroupDelConsumer(name, group, consumer string) (int64, error) {
	s, err := e.getOrCreate(name, false)
	if err != nil {
		return 0, err
	}
	return s.XGroupDelConsumer(group, consumer)
}

// XReadGroup reads through a consumer group. See Stream.XReadGroup.
func (e *Engine) XReadGroup(name, group, consumer, idArg string, opts ReadGroupOptions) ([]Entry, error) {
	s, err := e.getOrCreate(name, false)
	if err != nil {
		return nil, err
	}
	return s.XReadGroup(group, consumer, idArg, opts)
}

// XAck acknowledges entries of a group.
func (e *Engine) XAck(name, group string, ids ...ID) (int64, error) {
	s, err := e.getOrCreate(name, false)
	if err != nil {
		return 0, err
	}
	return s.XAck(group, ids...)
}

// XClaim claims specific pending entries.
func (e *Engine) XClaim(name, group, consumer string, ids []ID, opts ClaimOptions) (ClaimResult, error) {
	s, err := e.getOrCreate(name, false)
	if err != nil {
		return ClaimResult{}, err
	}
	return s.XClaim(group, consumer, ids, opts)
}

// XAutoClaim scans and claims idle pending entries.
func (e *Engine) XAutoClaim(name, group, consumer, cursor string, opts AutoClaimOptions) (AutoClaimResult, error) {
	s, err := e.getOrCreate(name, false)
	if err != nil {
		return AutoClaimResult{}, err
	}
	return s.XAutoClaim(group, consumer, cursor, opts)
}

// XPendingSummary returns the aggregate PEL view.
func (e *Engine) XPendingSummary(name, group string) (PendingSummary, error) {
	s, err := e.getOrCreate(name, false)
	if err != nil {
		return PendingSummary{}, err
	}
	return s.XPendingSummary(group)
}

// XPendingDetail returns the detailed PEL view.
func (e *Engine) XPendingDetail(name, group string, min, max ID, count int64) ([]PendingDetail, error) {
	s, err := e.getOrCreate(name, false)
	if err != nil {
		return nil, err
	}
	return s.XPendingDetail(group, min, max, count)
}

// XInfoGroups returns the XINFO GROUPS snapshot.
func (e *Engine) XInfoGroups(name string) ([]GroupInfo, error) {
	s, err := e.getOrCreate(name, false)
	if err != nil {
		return nil, err
	}
	return s.XInfoGroups()
}

// XInfoConsumers returns the XINFO CONSUMERS snapshot.
func (e *Engine) XInfoConsumers(name, group string) ([]ConsumerInfo, error) {
	s, err := e.getOrCreate(name, false)
	if err != nil {
		return nil, err
	}
	return s.XInfoConsumers(group)
}

// Lag computes the exact lag of a group.
func (e *Engine) Lag(name, group string) (int64, bool, error) {
	s, err := e.getOrCreate(name, false)
	if err != nil {
		return 0, false, err
	}
	return s.Lag(group)
}
