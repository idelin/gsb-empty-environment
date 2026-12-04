package stepup

import (
	"crypto/rand"
	"encoding/hex"
	"fmt"
	"sync"
	"time"
)

// ChallengeStore retains issued challenges across HTTP requests so that the
// post-step-up verification can be bound to the original challenge baseline
// and session. It is safe for concurrent use.
//
// For a single-process deployment this in-memory store is sufficient. A
// multi-replica deployment should implement equivalent persistence (for
// example Redis) and use StepUpVerifier with a custom lookup, or call
// VerifyStepUp directly with the challenge context carried by the flow.
type ChallengeStore struct {
	mu      sync.RWMutex
	records map[string]challengeRecord
	ttl     time.Duration
	now     func() time.Time
}

type challengeRecord struct {
	challenge Challenge
	subject   string
	expiresAt time.Time
	consumed  bool
}

// NewChallengeStore creates a store with the given ticket TTL. A non-positive
// ttl defaults to 10 minutes.
func NewChallengeStore(ttl time.Duration) *ChallengeStore {
	return NewChallengeStoreWithClock(ttl, time.Now)
}

// NewChallengeStoreWithClock creates a store with an injected clock, mainly
// for deterministic tests.
func NewChallengeStoreWithClock(ttl time.Duration, now func() time.Time) *ChallengeStore {
	if ttl <= 0 {
		ttl = 10 * time.Minute
	}
	if now == nil {
		now = time.Now
	}
	return &ChallengeStore{
		records: make(map[string]challengeRecord),
		ttl:     ttl,
		now:     now,
	}
}

// Save persists challenge and returns its opaque ticket identifier. The
// challenge ID is populated on the stored copy.
func (s *ChallengeStore) Save(challenge Challenge, subject string) (string, error) {
	id, err := newTicketID()
	if err != nil {
		return "", err
	}
	now := s.now()
	if challenge.IssuedAt.IsZero() {
		challenge.IssuedAt = now
	}
	if subject != "" {
		challenge.Subject = subject
	}
	challenge.ID = id

	s.mu.Lock()
	defer s.mu.Unlock()
	s.pruneExpiredLocked(now)
	s.records[id] = challengeRecord{
		challenge: challenge,
		subject:   challenge.Subject,
		expiresAt: now.Add(s.ttl),
	}
	return id, nil
}

// Get returns the stored challenge for id. Expired or consumed tickets are
// rejected with ErrChallengeExpired / ErrTicketConsumed.
func (s *ChallengeStore) Get(id string) (Challenge, error) {
	s.mu.RLock()
	record, ok := s.records[id]
	s.mu.RUnlock()
	if !ok {
		return Challenge{}, ErrTicketNotFound
	}
	if record.consumed {
		return Challenge{}, ErrTicketConsumed
	}
	if s.now().After(record.expiresAt) {
		return Challenge{}, ErrChallengeExpired
	}
	return record.challenge, nil
}

// Consume marks a ticket as single-use.
func (s *ChallengeStore) Consume(id string) error {
	s.mu.Lock()
	defer s.mu.Unlock()
	record, ok := s.records[id]
	if !ok {
		return ErrTicketNotFound
	}
	if record.consumed {
		return ErrTicketConsumed
	}
	record.consumed = true
	s.records[id] = record
	return nil
}

func (s *ChallengeStore) pruneExpiredLocked(now time.Time) {
	for id, record := range s.records {
		if now.After(record.expiresAt) {
			delete(s.records, id)
		}
	}
}

func newTicketID() (string, error) {
	raw := make([]byte, 16)
	if _, err := rand.Read(raw); err != nil {
		return "", fmt.Errorf("stepup: generate challenge ticket id: %w", err)
	}
	return hex.EncodeToString(raw), nil
}

// StepUpVerifier validates post-step-up credentials against tickets held by a
// ChallengeStore.
type StepUpVerifier struct {
	// Policy is the interface policy the fresh credential must satisfy.
	Policy Policy
	// Store holds the issued challenge tickets.
	Store *ChallengeStore
	// Now is the verification clock; defaults to time.Now.
	Now func() time.Time
	// ConsumeOnSuccess makes a successfully verified ticket single-use.
	ConsumeOnSuccess bool
}

// NewStepUpVerifier returns a verifier backed by store with single-use tickets
// enabled.
func NewStepUpVerifier(policy Policy, store *ChallengeStore) *StepUpVerifier {
	return &StepUpVerifier{
		Policy:           policy,
		Store:            store,
		Now:              time.Now,
		ConsumeOnSuccess: true,
	}
}

// VerifyTicket loads ticketID and verifies fresh claims against the bound
// challenge. On success the ticket is consumed when ConsumeOnSuccess is set.
func (v *StepUpVerifier) VerifyTicket(ticketID string, fresh Claims) error {
	if v.Store == nil {
		return ErrTicketNotFound
	}
	challenge, err := v.Store.Get(ticketID)
	if err != nil {
		return err
	}
	now := v.Now
	if now == nil {
		now = time.Now
	}
	if err := VerifyStepUp(v.Policy, challenge, fresh, now()); err != nil {
		return err
	}
	if v.ConsumeOnSuccess {
		if err := v.Store.Consume(ticketID); err != nil {
			return err
		}
	}
	return nil
}
