package msrp

import (
	"fmt"
	"sort"
	"sync"
	"time"
)

// MessageKey isolates message buffers by the four tuple mandated by the
// relay security model: authorized connection id, To-Path session id,
// From-Path session id and Message-ID.
type MessageKey struct {
	ConnID    string
	ToPath    string
	FromPath  string
	MessageID string
}

// String renders the key for logs and error messages.
func (k MessageKey) String() string {
	return fmt.Sprintf("conn=%q to=%q from=%q mid=%q", k.ConnID, k.ToPath, k.FromPath, k.MessageID)
}

// Message is a fully reassembled, verified message.
type Message struct {
	Key         MessageKey
	Data        []byte
	Total       int64
	ChunkCount  int
	CompletedAt time.Time
}

// Config configures reassembly quotas and limits. Zero values are replaced
// by DefaultConfig.
type Config struct {
	// MaxMessageBytes is the maximum reassembled message size. It is enforced
	// against numeric total and against the highest declared end for total=*.
	MaxMessageBytes int64
	// MaxConcurrentMessages caps the number of incomplete message buffers.
	MaxConcurrentMessages int
	// TerminalRetention is how long terminal blacklist entries are retained
	// before PruneTerminal may remove them. Zero keeps them for the process
	// lifetime (safe default for a security blacklist).
	TerminalRetention time.Duration
	// Now is injected for testing; defaults to time.Now.
	Now func() time.Time
}

// DefaultConfig returns conservative quotas.
func DefaultConfig() Config {
	return Config{
		MaxMessageBytes:       64 << 20,
		MaxConcurrentMessages: 128,
	}
}

func (c *Config) normalize() {
	d := DefaultConfig()
	if c.MaxMessageBytes <= 0 {
		c.MaxMessageBytes = d.MaxMessageBytes
	}
	if c.MaxConcurrentMessages <= 0 {
		c.MaxConcurrentMessages = d.MaxConcurrentMessages
	}
	if c.Now == nil {
		c.Now = time.Now
	}
}

type chunk struct {
	start int64
	end   int64
	data  []byte
}

type messageState struct {
	key           MessageKey
	total         int64
	totalKnown    bool
	finalReceived bool
	finalEnd      int64
	chunks        []chunk
	createdAt     time.Time
	lastAt        time.Time
}

type terminalEntry struct {
	reason TerminalReason
	at     time.Time
}

// Reassembler is the chunk reassembly and verification state machine. It is
// safe for concurrent use; a single relay connection normally drives it from
// one decoder goroutine.
type Reassembler struct {
	mu       sync.Mutex
	cfg      Config
	registry *SessionRegistry
	active   map[MessageKey]*messageState
	terminal map[MessageKey]terminalEntry
}

// NewReassembler creates a reassembler with the given config (zero values are
// defaulted).
func NewReassembler(cfg Config) *Reassembler {
	cfg.normalize()
	return &Reassembler{
		cfg:      cfg,
		active:   make(map[MessageKey]*messageState),
		terminal: make(map[MessageKey]terminalEntry),
	}
}

// SetRegistry plugs the session authorization table used by Accept.
func (r *Reassembler) SetRegistry(reg *SessionRegistry) {
	r.mu.Lock()
	r.registry = reg
	r.mu.Unlock()
}

// Registry returns the configured authorization table, if any.
func (r *Reassembler) Registry() *SessionRegistry {
	r.mu.Lock()
	defer r.mu.Unlock()
	return r.registry
}

// Accept feeds one decoded frame into the state machine attributed to
// connID. It returns:
//
//   - a non-nil *Message when the frame completes reassembly;
//   - (nil, nil) when the chunk was accepted but the message is incomplete;
//   - a non-nil error for authorization, quota, conflict, abort or
//     blacklist events.
//
// Conflict and '#' events move the key into the terminal blacklist; every
// later chunk for that key is rejected.
func (r *Reassembler) Accept(connID string, frame *Frame) (*Message, error) {
	if frame == nil {
		return nil, fmt.Errorf("%w: nil frame", ErrInvalidFrame)
	}
	if frame.Method != "SEND" {
		return nil, fmt.Errorf("%w: method %s does not carry message chunks", ErrInvalidFrame, frame.Method)
	}
	if frame.ToPath == nil || frame.FromPath == nil {
		return nil, fmt.Errorf("%w: frame missing validated path URIs", ErrInvalidFrame)
	}
	if frame.MessageID == "" {
		return nil, fmt.Errorf("%w: frame missing Message-ID", ErrInvalidFrame)
	}
	key := MessageKey{
		ConnID:    connID,
		ToPath:    frame.ToPath.SessionID,
		FromPath:  frame.FromPath.SessionID,
		MessageID: frame.MessageID,
	}

	r.mu.Lock()
	defer r.mu.Unlock()
	if r.registry != nil {
		if err := r.registry.VerifyPaths(connID, key.ToPath, key.FromPath); err != nil {
			return nil, err
		}
	}

	if entry, ok := r.terminal[key]; ok {
		return nil, &TerminalError{Key: key, Reason: entry.reason}
	}

	now := r.cfg.Now()

	// '#' aborts the message and permanently blacklists the key.
	if frame.Flag == FlagAbort {
		r.terminal[key] = terminalEntry{reason: TerminalAborted, at: now}
		delete(r.active, key)
		return nil, &AbortError{Key: key}
	}

	// Range-less SEND: treat as an atomic single-chunk message.
	if frame.ByteRange == nil {
		if frame.Flag != FlagComplete {
			return nil, fmt.Errorf("%w: flag %q requires Byte-Range", ErrInvalidFrame, frame.Flag)
		}
		if int64(len(frame.Payload)) > r.cfg.MaxMessageBytes {
			r.terminal[key] = terminalEntry{reason: TerminalQuota, at: now}
			return nil, &QuotaError{Key: key, Limit: r.cfg.MaxMessageBytes, Requested: int64(len(frame.Payload))}
		}
		data := append([]byte(nil), frame.Payload...)
		r.terminal[key] = terminalEntry{reason: TerminalCompleted, at: now}
		return &Message{Key: key, Data: data, Total: int64(len(data)), ChunkCount: 1, CompletedAt: now}, nil
	}

	br := frame.ByteRange
	if int64(len(frame.Payload)) != br.Length() {
		return nil, fmt.Errorf("%w: payload length %d does not match Byte-Range length %d",
			ErrInvalidFrame, len(frame.Payload), br.Length())
	}

	// Quota enforcement for both known and wildcard totals.
	if !br.TotalWild && br.Total > r.cfg.MaxMessageBytes {
		r.terminal[key] = terminalEntry{reason: TerminalQuota, at: now}
		delete(r.active, key)
		return nil, &QuotaError{Key: key, Limit: r.cfg.MaxMessageBytes, Requested: br.Total}
	}
	if br.TotalWild && br.End > r.cfg.MaxMessageBytes {
		r.terminal[key] = terminalEntry{reason: TerminalQuota, at: now}
		delete(r.active, key)
		return nil, &QuotaError{Key: key, Limit: r.cfg.MaxMessageBytes, Requested: br.End}
	}

	state, exists := r.active[key]
	if !exists {
		if len(r.active) >= r.cfg.MaxConcurrentMessages {
			return nil, &limitError{key: key, limit: r.cfg.MaxConcurrentMessages}
		}
		state = &messageState{
			key:        key,
			total:      br.Total,
			totalKnown: !br.TotalWild,
			createdAt:  now,
			lastAt:     now,
		}
		r.active[key] = state
	} else {
		state.lastAt = now
		if state.totalKnown && !br.TotalWild && state.total != br.Total {
			r.terminal[key] = terminalEntry{reason: TerminalConflict, at: now}
			delete(r.active, key)
			return nil, fmt.Errorf("%w: Message-ID %q declares inconsistent total %d after %d",
				ErrTamperConflict, key.MessageID, br.Total, state.total)
		}
		if !state.totalKnown && !br.TotalWild {
			state.total = br.Total
			state.totalKnown = true
		}
	}

	// Overlap verification: every shared byte must be identical. A single
	// differing byte voids the message and blacklists the key.
	if err := state.checkOverlap(br, frame.Payload, key); err != nil {
		r.terminal[key] = terminalEntry{reason: TerminalConflict, at: now}
		delete(r.active, key)
		return nil, err
	}

	state.chunks = append(state.chunks, chunk{
		start: br.Start,
		end:   br.End,
		data:  append([]byte(nil), frame.Payload...),
	})
	if frame.Flag == FlagComplete {
		state.finalReceived = true
		state.finalEnd = br.End
	}

	message, complete, err := state.tryAssemble(now)
	if err != nil {
		r.terminal[key] = terminalEntry{reason: TerminalConflict, at: now}
		delete(r.active, key)
		return nil, err
	}
	if complete {
		delete(r.active, key)
		r.terminal[key] = terminalEntry{reason: TerminalCompleted, at: now}
		return message, nil
	}
	return nil, nil
}

// limitError implements error and unwraps ErrTooManyMessages.
type limitError struct {
	key   MessageKey
	limit int
}

func (e *limitError) Error() string {
	return fmt.Sprintf("msrp: concurrent incomplete message limit %d reached (key=%s)", e.limit, e.key)
}

// Unwrap returns ErrTooManyMessages.
func (e *limitError) Unwrap() error { return ErrTooManyMessages }

// TerminalError is returned for any frame targeting a terminal key.
type TerminalError struct {
	Key    MessageKey
	Reason TerminalReason
}

func (e *TerminalError) Error() string {
	return fmt.Sprintf("msrp: message %s rejected: terminal state %q", e.Key, e.Reason)
}

// Unwrap maps completed to ErrMessageFinalized and the rest to
// ErrMessageBlacklisted.
func (e *TerminalError) Unwrap() error {
	if e.Reason == TerminalCompleted {
		return ErrMessageFinalized
	}
	return ErrMessageBlacklisted
}

func (s *messageState) checkOverlap(br *ByteRange, payload []byte, key MessageKey) error {
	if br.EmptyMarker() {
		return nil
	}
	for _, existing := range s.chunks {
		if existing.end < br.Start || br.End < existing.start {
			continue
		}
		lo := br.Start
		if existing.start > lo {
			lo = existing.start
		}
		hi := br.End
		if existing.end < hi {
			hi = existing.end
		}
		for offset := lo; offset <= hi; offset++ {
			incomingByte := payload[offset-br.Start]
			existingByte := existing.data[offset-existing.start]
			if incomingByte != existingByte {
				return &ConflictError{
					Key:      key,
					Offset:   offset,
					Existing: existingByte,
					Incoming: incomingByte,
				}
			}
		}
	}
	return nil
}

type interval struct {
	start int64
	end   int64
}

// coverageComplete reports whether the stored chunks cover [1, total] with
// no gaps (overlaps are allowed after byte-conflict verification).
func (s *messageState) coverageComplete(total int64) bool {
	var intervals []interval
	for _, c := range s.chunks {
		if c.start > c.end { // empty marker
			continue
		}
		intervals = append(intervals, interval{start: c.start, end: c.end})
	}
	if total == 0 {
		return s.finalReceived
	}
	if len(intervals) == 0 {
		return false
	}
	sort.Slice(intervals, func(i, j int) bool {
		if intervals[i].start != intervals[j].start {
			return intervals[i].start < intervals[j].start
		}
		return intervals[i].end < intervals[j].end
	})
	merged := []interval{intervals[0]}
	for _, in := range intervals[1:] {
		last := &merged[len(merged)-1]
		if in.start <= last.end+1 {
			if in.end > last.end {
				last.end = in.end
			}
		} else {
			merged = append(merged, in)
		}
	}
	return len(merged) == 1 && merged[0].start == 1 && merged[0].end == total
}

// tryAssemble returns the message when the final flag has been seen and the
// byte coverage is complete.
func (s *messageState) tryAssemble(now time.Time) (*Message, bool, error) {
	var total int64
	haveTotal := false
	if s.totalKnown {
		total = s.total
		haveTotal = true
	} else if s.finalReceived {
		total = s.finalEnd
		haveTotal = true
	}
	if !haveTotal || !s.finalReceived {
		return nil, false, nil
	}
	if !s.coverageComplete(total) {
		return nil, false, nil
	}
	data := make([]byte, total)
	for _, c := range s.chunks {
		if c.start > c.end || len(c.data) == 0 {
			continue
		}
		copy(data[c.start-1:], c.data)
	}
	return &Message{
		Key:         s.key,
		Data:        data,
		Total:       total,
		ChunkCount:  len(s.chunks),
		CompletedAt: now,
	}, true, nil
}

// IsBlacklisted reports whether key is in the terminal security blacklist
// (aborted, conflicted or quota-rejected).
func (r *Reassembler) IsBlacklisted(key MessageKey) bool {
	r.mu.Lock()
	defer r.mu.Unlock()
	entry, ok := r.terminal[key]
	return ok && entry.reason != TerminalCompleted
}

// TerminalReason returns the terminal reason for key and whether it is terminal.
func (r *Reassembler) TerminalReason(key MessageKey) (TerminalReason, bool) {
	r.mu.Lock()
	defer r.mu.Unlock()
	entry, ok := r.terminal[key]
	return entry.reason, ok
}

// ActiveCount returns the number of incomplete message buffers.
func (r *Reassembler) ActiveCount() int {
	r.mu.Lock()
	defer r.mu.Unlock()
	return len(r.active)
}

// BlacklistedKeys returns a snapshot of all terminal blacklist keys.
func (r *Reassembler) BlacklistedKeys() []MessageKey {
	r.mu.Lock()
	defer r.mu.Unlock()
	keys := make([]MessageKey, 0, len(r.terminal))
	for key, entry := range r.terminal {
		if entry.reason != TerminalCompleted {
			keys = append(keys, key)
		}
	}
	sort.Slice(keys, func(i, j int) bool { return keys[i].String() < keys[j].String() })
	return keys
}

// PruneTerminal removes terminal entries older than maxAge. It is intended
// for long-running gateways; the security blacklist normally must not be
// pruned while a connection may still send late chunks.
func (r *Reassembler) PruneTerminal(maxAge time.Duration) int {
	if maxAge <= 0 {
		return 0
	}
	now := r.cfg.Now()
	removed := 0
	r.mu.Lock()
	defer r.mu.Unlock()
	for key, entry := range r.terminal {
		if now.Sub(entry.at) >= maxAge {
			delete(r.terminal, key)
			removed++
		}
	}
	return removed
}

// Reset drops all active buffers and terminal state. Test and maintenance use.
func (r *Reassembler) Reset() {
	r.mu.Lock()
	defer r.mu.Unlock()
	r.active = make(map[MessageKey]*messageState)
	r.terminal = make(map[MessageKey]terminalEntry)
}
