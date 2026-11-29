package jetstream

import (
	"fmt"
	"sort"
	"sync"
	"time"
)

// RetentionPolicy controls when a stream may remove messages.
type RetentionPolicy uint8

const (
	// LimitsPolicy removes messages only when a configured limit is exceeded.
	LimitsPolicy RetentionPolicy = iota
	// InterestPolicy removes a message once every matching consumer has
	// acknowledged or terminated it.
	InterestPolicy
	// WorkQueuePolicy removes a message as soon as one consumer acknowledges
	// or terminates it.
	WorkQueuePolicy
)

// DiscardPolicy determines what happens when a limit is reached.
type DiscardPolicy uint8

const (
	// DiscardOld removes the oldest message to make room.
	DiscardOld DiscardPolicy = iota
	// DiscardNew rejects a message that would exceed a limit.
	DiscardNew
)

// StreamConfig configures a Stream.
type StreamConfig struct {
	Name       string
	Subjects   []string
	Retention  RetentionPolicy
	MaxMsgs    int64
	MaxBytes   int64
	MaxAge     time.Duration
	MaxMsgSize int32
	Discard    DiscardPolicy
}

// StoredMessage is an immutable snapshot of a message in a stream.
type StoredMessage struct {
	Subject    string
	Data       []byte
	Header     map[string]string
	Timestamp  time.Time
	Sequence   uint64
	StreamName string
}

// Size returns the approximate encoded size used for MaxBytes accounting.
func (m *StoredMessage) Size() int {
	size := len(m.Subject) + len(m.Data)
	for key, value := range m.Header {
		size += len(key) + len(value)
	}
	return size
}

// StreamState is a point-in-time view of a stream.
type StreamState struct {
	Messages uint64
	Bytes    uint64
	FirstSeq uint64
	LastSeq  uint64
	NextSeq  uint64
	Deleted  uint64
}

// Stream is an in-memory, concurrent, persistent-sequence message store.
// Sequence numbers are never reused, even after Delete, Truncate, or Purge.
type Stream struct {
	mu          sync.Mutex
	cfg         StreamConfig
	clock       Clock
	msgs        map[uint64]*StoredMessage
	order       []uint64
	nextSeq     uint64
	bytes       int64
	deleted     uint64
	consumers   map[*Consumer]struct{}
	consumerNum uint64
	interest    map[uint64]map[*Consumer]struct{}
	closed      bool
}

// NewStream creates a stream using a real clock.
func NewStream(cfg StreamConfig) (*Stream, error) {
	return NewStreamWithClock(cfg, RealClock{})
}

// NewStreamWithClock creates a stream using clock.
func NewStreamWithClock(cfg StreamConfig, clock Clock) (*Stream, error) {
	if clock == nil {
		return nil, fmt.Errorf("%w: nil clock", ErrInvalidConfig)
	}
	if cfg.Name == "" {
		return nil, fmt.Errorf("%w: stream name is required", ErrInvalidConfig)
	}
	if cfg.MaxMsgs < 0 || cfg.MaxBytes < 0 || cfg.MaxAge < 0 || cfg.MaxMsgSize < 0 {
		return nil, fmt.Errorf("%w: limits cannot be negative", ErrInvalidConfig)
	}
	for _, filter := range cfg.Subjects {
		if !IsValidSubjectFilter(filter) {
			return nil, fmt.Errorf("%w: stream subject %q", ErrInvalidSubject, filter)
		}
	}
	cfg.Subjects = append([]string(nil), cfg.Subjects...)
	return &Stream{
		cfg:       cfg,
		clock:     clock,
		msgs:      make(map[uint64]*StoredMessage),
		nextSeq:   1,
		consumers: make(map[*Consumer]struct{}),
		interest:  make(map[uint64]map[*Consumer]struct{}),
	}, nil
}

// Config returns a copy of the stream configuration.
func (s *Stream) Config() StreamConfig {
	s.mu.Lock()
	defer s.mu.Unlock()
	cfg := s.cfg
	cfg.Subjects = append([]string(nil), cfg.Subjects...)
	return cfg
}

// AddMsg stores a message with no headers.
func (s *Stream) AddMsg(subject string, data []byte) (*StoredMessage, error) {
	return s.Add(subject, data)
}

// Publish is an alias for Add.
func (s *Stream) Publish(subject string, data []byte, headers ...map[string]string) (*StoredMessage, error) {
	return s.Add(subject, data, headers...)
}

// Add stores a message. An optional header map may be supplied.
func (s *Stream) Add(subject string, data []byte, headers ...map[string]string) (*StoredMessage, error) {
	if !IsValidSubject(subject) {
		return nil, fmt.Errorf("%w: %q", ErrInvalidSubject, subject)
	}
	var header map[string]string
	if len(headers) > 0 && headers[0] != nil {
		header = make(map[string]string, len(headers[0]))
		for key, value := range headers[0] {
			header[key] = value
		}
	}

	s.mu.Lock()
	if s.closed {
		s.mu.Unlock()
		return nil, ErrStreamClosed
	}
	if !matchesAny(s.cfg.Subjects, subject) {
		s.mu.Unlock()
		return nil, fmt.Errorf("%w: subject %q is not in stream", ErrInvalidSubject, subject)
	}
	now := s.clock.Now()
	s.expireLocked(now)

	msg := &StoredMessage{
		Subject:    subject,
		Data:       append([]byte(nil), data...),
		Header:     header,
		Timestamp:  now,
		StreamName: s.cfg.Name,
	}
	size := int64(msg.Size())
	if s.cfg.MaxMsgSize > 0 && size > int64(s.cfg.MaxMsgSize) {
		s.mu.Unlock()
		return nil, ErrMaxMsgSize
	}
	if s.cfg.Discard == DiscardNew {
		if s.cfg.MaxMsgs > 0 && int64(len(s.order)+1) > s.cfg.MaxMsgs {
			s.mu.Unlock()
			return nil, ErrDiscardNew
		}
		if s.cfg.MaxBytes > 0 && s.bytes+size > s.cfg.MaxBytes {
			s.mu.Unlock()
			return nil, ErrDiscardNew
		}
	}

	msg.Sequence = s.nextSeq
	s.nextSeq++
	s.msgs[msg.Sequence] = msg
	s.order = append(s.order, msg.Sequence)
	s.bytes += size
	s.enforceLimitsLocked()
	consumers := s.consumerSnapshotLocked()
	s.mu.Unlock()

	notifyConsumers(consumers)
	return cloneStored(msg), nil
}

// Get returns a message by stream sequence.
func (s *Stream) Get(seq uint64) (*StoredMessage, error) {
	s.mu.Lock()
	defer s.mu.Unlock()
	if s.closed {
		return nil, ErrStreamClosed
	}
	s.expireLocked(s.clock.Now())
	msg, ok := s.msgs[seq]
	if !ok {
		return nil, ErrNotFound
	}
	return cloneStored(msg), nil
}

// Messages returns matching messages in stream order.
func (s *Stream) Messages(filter string) ([]*StoredMessage, error) {
	s.mu.Lock()
	defer s.mu.Unlock()
	if s.closed {
		return nil, ErrStreamClosed
	}
	s.expireLocked(s.clock.Now())
	out := make([]*StoredMessage, 0, len(s.order))
	for _, seq := range s.order {
		msg := s.msgs[seq]
		if filter == "" || SubjectMatches(filter, msg.Subject) {
			out = append(out, cloneStored(msg))
		}
	}
	return out, nil
}

// Delete removes one message while preserving its sequence gap.
func (s *Stream) Delete(seq uint64) bool {
	s.mu.Lock()
	if s.closed {
		s.mu.Unlock()
		return false
	}
	removed := s.deleteLocked(seq)
	consumers := s.consumerSnapshotLocked()
	s.mu.Unlock()
	if removed {
		notifyConsumers(consumers)
	}
	return removed
}

// DeleteMsg is an alias for Delete.
func (s *Stream) DeleteMsg(seq uint64) bool { return s.Delete(seq) }

// TruncateBefore removes every message with a sequence lower than seq.
func (s *Stream) TruncateBefore(seq uint64) int {
	s.mu.Lock()
	if s.closed {
		s.mu.Unlock()
		return 0
	}
	var remove []uint64
	for _, current := range s.order {
		if current < seq {
			remove = append(remove, current)
		}
	}
	for _, current := range remove {
		s.deleteLocked(current)
	}
	consumers := s.consumerSnapshotLocked()
	s.mu.Unlock()
	if len(remove) > 0 {
		notifyConsumers(consumers)
	}
	return len(remove)
}

// Purge removes all currently stored messages. It does not reset NextSeq.
func (s *Stream) Purge() int {
	s.mu.Lock()
	if s.closed {
		s.mu.Unlock()
		return 0
	}
	count := len(s.order)
	s.msgs = make(map[uint64]*StoredMessage)
	s.interest = make(map[uint64]map[*Consumer]struct{})
	s.order = nil
	s.bytes = 0
	consumers := s.consumerSnapshotLocked()
	s.mu.Unlock()
	if count > 0 {
		notifyConsumers(consumers)
	}
	return count
}

// Expire removes all messages older than MaxAge and returns the count.
func (s *Stream) Expire() int {
	s.mu.Lock()
	if s.closed {
		s.mu.Unlock()
		return 0
	}
	removed := s.expireLocked(s.clock.Now())
	consumers := s.consumerSnapshotLocked()
	s.mu.Unlock()
	if removed > 0 {
		notifyConsumers(consumers)
	}
	return removed
}

// State returns the current stream state.
func (s *Stream) State() StreamState {
	s.mu.Lock()
	defer s.mu.Unlock()
	if !s.closed {
		s.expireLocked(s.clock.Now())
	}
	state := StreamState{
		Messages: uint64(len(s.order)),
		Bytes:    uint64(maxInt64(0, s.bytes)),
		NextSeq:  s.nextSeq,
		Deleted:  s.deleted,
	}
	if len(s.order) > 0 {
		state.FirstSeq = s.order[0]
		state.LastSeq = s.order[len(s.order)-1]
	}
	return state
}

// FirstSequence returns the lowest available sequence, or NextSeq when empty.
func (s *Stream) FirstSequence() uint64 {
	state := s.State()
	if state.Messages == 0 {
		return state.NextSeq
	}
	return state.FirstSeq
}

// LastSequence returns the highest available sequence, or zero when empty.
func (s *Stream) LastSequence() uint64 { return s.State().LastSeq }

// NextSequence returns the sequence that the next publish will receive.
func (s *Stream) NextSequence() uint64 { return s.State().NextSeq }

// AddConsumer creates and registers a consumer on this stream.
func (s *Stream) AddConsumer(cfg ConsumerConfig) (*Consumer, error) {
	return NewConsumer(s, cfg)
}

// Consumer creates and registers a consumer on this stream.
func (s *Stream) Consumer(cfg ConsumerConfig) (*Consumer, error) {
	return NewConsumer(s, cfg)
}

// ConsumerNames returns the registered consumer names.
func (s *Stream) ConsumerNames() []string {
	s.mu.Lock()
	defer s.mu.Unlock()
	names := make([]string, 0, len(s.consumers))
	for consumer := range s.consumers {
		names = append(names, consumer.Name())
	}
	sort.Strings(names)
	return names
}

// Close closes the stream and its consumers.
func (s *Stream) Close() error {
	s.mu.Lock()
	if s.closed {
		s.mu.Unlock()
		return nil
	}
	s.closed = true
	consumers := s.consumerSnapshotLocked()
	s.consumers = make(map[*Consumer]struct{})
	s.mu.Unlock()
	for _, consumer := range consumers {
		consumer.closeFromStream()
	}
	return nil
}

func (s *Stream) registerConsumer(consumer *Consumer) error {
	s.mu.Lock()
	defer s.mu.Unlock()
	if s.closed {
		return ErrStreamClosed
	}
	for existing := range s.consumers {
		if existing.Name() == consumer.Name() {
			return ErrDuplicateConsumer
		}
	}
	s.consumers[consumer] = struct{}{}
	return nil
}

func (s *Stream) allocateConsumerName() string {
	s.mu.Lock()
	defer s.mu.Unlock()
	for {
		s.consumerNum++
		name := fmt.Sprintf("consumer-%d", s.consumerNum)
		used := false
		for consumer := range s.consumers {
			if consumer.Name() == name {
				used = true
				break
			}
		}
		if !used {
			return name
		}
	}
}

func (s *Stream) unregisterConsumer(consumer *Consumer) {
	s.mu.Lock()
	delete(s.consumers, consumer)
	s.mu.Unlock()
}

func (s *Stream) consumerSnapshotLocked() []*Consumer {
	consumers := make([]*Consumer, 0, len(s.consumers))
	for consumer := range s.consumers {
		consumers = append(consumers, consumer)
	}
	return consumers
}

func notifyConsumers(consumers []*Consumer) {
	for _, consumer := range consumers {
		consumer.wakeup()
	}
}

func (s *Stream) deleteLocked(seq uint64) bool {
	msg, ok := s.msgs[seq]
	if !ok {
		return false
	}
	delete(s.msgs, seq)
	s.bytes -= int64(msg.Size())
	for i, current := range s.order {
		if current == seq {
			s.order = append(s.order[:i], s.order[i+1:]...)
			break
		}
	}
	s.deleted++
	delete(s.interest, seq)
	return true
}

func (s *Stream) expireLocked(now time.Time) int {
	if s.cfg.MaxAge <= 0 {
		return 0
	}
	cutoff := now.Add(-s.cfg.MaxAge)
	removed := 0
	for _, seq := range append([]uint64(nil), s.order...) {
		msg := s.msgs[seq]
		if !msg.Timestamp.After(cutoff) {
			if s.deleteLocked(seq) {
				removed++
			}
		}
	}
	return removed
}

func (s *Stream) enforceLimitsLocked() {
	if s.cfg.Discard == DiscardNew {
		return
	}
	for s.cfg.MaxMsgs > 0 && int64(len(s.order)) > s.cfg.MaxMsgs {
		s.deleteLocked(s.order[0])
	}
	for s.cfg.MaxBytes > 0 && s.bytes > s.cfg.MaxBytes && len(s.order) > 0 {
		s.deleteLocked(s.order[0])
	}
}

// findLocked returns the first visible sequence at or after seq that matches
// filter. next is the stream's next publish sequence.
func (s *Stream) findLocked(from uint64, filter string) (seq uint64, found bool) {
	s.expireLocked(s.clock.Now())
	for _, current := range s.order {
		if current < from {
			continue
		}
		msg := s.msgs[current]
		if filter == "" || SubjectMatches(filter, msg.Subject) {
			return current, true
		}
	}
	return s.nextSeq, false
}

func (s *Stream) countPendingLocked(from uint64, filter string) uint64 {
	s.expireLocked(s.clock.Now())
	var count uint64
	for _, seq := range s.order {
		if seq < from {
			continue
		}
		if filter == "" || SubjectMatches(filter, s.msgs[seq].Subject) {
			count++
		}
	}
	return count
}

// pendingCount is the locked public wrapper used by Consumer.Info.
func (s *Stream) pendingCount(from uint64, filter string) uint64 {
	s.mu.Lock()
	defer s.mu.Unlock()
	if s.closed {
		return 0
	}
	return s.countPendingLocked(from, filter)
}

// firstAtOrAfter returns the first matching stream sequence at or after from.
func (s *Stream) firstAtOrAfter(from uint64, filter string) (uint64, bool) {
	s.mu.Lock()
	defer s.mu.Unlock()
	if s.closed {
		return 0, false
	}
	return s.findLocked(from, filter)
}

// streamSnapshotLocked is used when a consumer initializes its cursor.
func (s *Stream) streamSnapshotLocked() ([]*StoredMessage, uint64, uint64) {
	s.expireLocked(s.clock.Now())
	messages := make([]*StoredMessage, 0, len(s.order))
	for _, seq := range s.order {
		messages = append(messages, cloneStored(s.msgs[seq]))
	}
	first := s.nextSeq
	if len(s.order) > 0 {
		first = s.order[0]
	}
	return messages, first, s.nextSeq
}

func (s *Stream) acknowledgeMany(seqs []uint64, consumer *Consumer) {
	if len(seqs) == 0 {
		return
	}
	s.mu.Lock()
	var remove []uint64
	if !s.closed && s.cfg.Retention != LimitsPolicy {
		for _, seq := range seqs {
			msg, ok := s.msgs[seq]
			if !ok {
				continue
			}
			switch s.cfg.Retention {
			case WorkQueuePolicy:
				remove = append(remove, seq)
			case InterestPolicy:
				acked := s.interest[seq]
				if acked == nil {
					acked = make(map[*Consumer]struct{})
					s.interest[seq] = acked
				}
				acked[consumer] = struct{}{}
				interested := 0
				allAcked := true
				for candidate := range s.consumers {
					if candidate.matchesSubject(msg.Subject) {
						interested++
						if _, ok := acked[candidate]; !ok {
							allAcked = false
						}
					}
				}
				if interested == 0 || allAcked {
					remove = append(remove, seq)
				}
			}
		}
		for _, seq := range remove {
			s.deleteLocked(seq)
		}
	}
	consumers := s.consumerSnapshotLocked()
	s.mu.Unlock()
	if len(remove) > 0 {
		notifyConsumers(consumers)
	}
}

func cloneStored(msg *StoredMessage) *StoredMessage {
	if msg == nil {
		return nil
	}
	out := *msg
	out.Data = append([]byte(nil), msg.Data...)
	if msg.Header != nil {
		out.Header = make(map[string]string, len(msg.Header))
		for key, value := range msg.Header {
			out.Header[key] = value
		}
	}
	return &out
}

func maxInt64(a, b int64) int64 {
	if a > b {
		return a
	}
	return b
}

func minDuration(a, b time.Duration) time.Duration {
	if a <= 0 {
		return b
	}
	if b <= 0 || a < b {
		return a
	}
	return b
}
