package chaos

import (
	"crypto/sha256"
	"encoding/hex"
	"encoding/json"
	"fmt"
	"io"
	"sort"
	"sync"
	"time"
)

// Audit event types written to every run ledger.
const (
	EvtRunStarted          = "run_started"
	EvtTargetsResolved     = "targets_resolved"
	EvtResolveFailed       = "resolve_failed"
	EvtGuardrailRejected   = "guardrail_rejected"
	EvtGuardrailsPassed    = "guardrails_passed"
	EvtMutexConflict       = "mutex_conflict"
	EvtLeaseAcquired       = "lease_acquired"
	EvtLeaseReleased       = "lease_released"
	EvtInjectionStart      = "injection_start"
	EvtInjected            = "injected"
	EvtInjectionFailed     = "injection_failed"
	EvtInjectionComplete   = "injection_complete"
	EvtProbeEvaluated      = "probe_evaluated"
	EvtSteadyStateBreach   = "steady_state_breach"
	EvtKillSignal          = "kill_signal"
	EvtDurationElapsed     = "duration_elapsed"
	EvtRollbackStart       = "rollback_start"
	EvtRollbackAttempt     = "rollback_attempt"
	EvtRollbackAttemptFail = "rollback_attempt_failed"
	EvtRolledBack          = "rolled_back"
	EvtRollbackExhausted   = "rollback_exhausted"
	EvtRollbackDeadline    = "rollback_deadline"
	EvtDirtyResidual       = "dirty_residual"
	EvtRollbackComplete    = "rollback_complete"
	EvtRunFinished         = "run_finished"
)

// Event is one immutable state-transition record in the audit ledger.
// Events are hash-chained: each event commits to the previous event hash so
// tampering with any entry breaks [Ledger.Verify].
type Event struct {
	Seq      int64             `json:"seq"`
	Time     time.Time         `json:"time"`
	RunID    string            `json:"run_id"`
	Type     string            `json:"type"`
	Message  string            `json:"message,omitempty"`
	Fields   map[string]string `json:"fields,omitempty"`
	PrevHash string            `json:"prev_hash"`
	Hash     string            `json:"hash"`
}

// Ledger is a concurrency-safe, append-only, hash-chained audit log for one
// experiment run.
type Ledger struct {
	mu      sync.Mutex
	runID   string
	events  []Event
	prev    string
	sink    io.Writer
	sinkErr error
}

// NewLedger creates a ledger for runID. When sink is non-nil every appended
// event is additionally encoded as one JSON line (JSONL audit export).
func NewLedger(runID string, sink io.Writer) *Ledger {
	return &Ledger{
		runID: runID,
		prev:  stringsRepeatZeroHash(),
		sink:  sink,
	}
}

func stringsRepeatZeroHash() string {
	return fmt.Sprintf("%064x", 0)
}

// Append records one state transition and returns the stored event.
func (l *Ledger) Append(eventType, message string, fields map[string]string) Event {
	l.mu.Lock()
	defer l.mu.Unlock()
	event := Event{
		Seq:      int64(len(l.events) + 1),
		Time:     time.Now().UTC(),
		RunID:    l.runID,
		Type:     eventType,
		Message:  message,
		Fields:   cloneStringMap(fields),
		PrevHash: l.prev,
	}
	event.Hash = hashEvent(event)
	l.events = append(l.events, event)
	l.prev = event.Hash
	if l.sink != nil {
		if err := json.NewEncoder(l.sink).Encode(event); err != nil && l.sinkErr == nil {
			l.sinkErr = err
		}
	}
	return event
}

// Events returns a defensive copy of all ledger events in append order.
func (l *Ledger) Events() []Event {
	l.mu.Lock()
	defer l.mu.Unlock()
	return append([]Event(nil), l.events...)
}

// SinkError reports the first JSONL sink write error, if any.
func (l *Ledger) SinkError() error {
	l.mu.Lock()
	defer l.mu.Unlock()
	return l.sinkErr
}

// Verify recomputes the hash chain and reports any gap, mutation or broken
// head linkage.
func (l *Ledger) Verify() error {
	l.mu.Lock()
	events := append([]Event(nil), l.events...)
	head := l.prev
	l.mu.Unlock()

	previous := stringsRepeatZeroHash()
	for _, event := range events {
		if event.PrevHash != previous {
			return fmt.Errorf("chaos: ledger event %d (%s) prev-hash mismatch", event.Seq, event.Type)
		}
		candidate := event
		candidate.Hash = ""
		if hashEvent(candidate) != event.Hash {
			return fmt.Errorf("chaos: ledger event %d (%s) hash mismatch", event.Seq, event.Type)
		}
		previous = event.Hash
	}
	if previous != head {
		return fmt.Errorf("chaos: ledger chain head mismatch")
	}
	return nil
}

// WriteJSONL encodes every event to w as newline-delimited JSON.
func (l *Ledger) WriteJSONL(w io.Writer) error {
	for _, event := range l.Events() {
		if err := json.NewEncoder(w).Encode(event); err != nil {
			return err
		}
	}
	return nil
}

func hashEvent(event Event) string {
	h := sha256.New()
	fmt.Fprintf(h, "%d|%s|%s|%s|%s|",
		event.Seq,
		event.Time.Format(time.RFC3339Nano),
		event.RunID,
		event.Type,
		event.Message,
	)
	keys := make([]string, 0, len(event.Fields))
	for key := range event.Fields {
		keys = append(keys, key)
	}
	sort.Strings(keys)
	for _, key := range keys {
		fmt.Fprintf(h, "%s=%s;", key, event.Fields[key])
	}
	fmt.Fprintf(h, "|%s", event.PrevHash)
	return hex.EncodeToString(h.Sum(nil))
}

func cloneStringMap(in map[string]string) map[string]string {
	if len(in) == 0 {
		return nil
	}
	out := make(map[string]string, len(in))
	for key, value := range in {
		out[key] = value
	}
	return out
}
