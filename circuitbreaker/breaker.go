package circuitbreaker

import (
	"fmt"
	"sync"
	"sync/atomic"

	"prescreen.local/ps-465d7679b9/leaparray"
)

// Breaker is a single rule-bound, goroutine-safe circuit breaker.
type Breaker struct {
	rule Rule
	la   *leaparray.LeapArray

	mu sync.Mutex

	state atomic.Int32

	// openStartMs records when the breaker most recently entered Open.
	openStartMs int64
	// halfOpenStartMs records when the current HalfOpen round began.
	halfOpenStartMs int64

	// HalfOpen bookkeeping.
	probesAdmitted int
	probesFinished int
	probeFailed    bool

	// errorStreak counts consecutive failed calls for StrategyErrorCount.
	errorStreak int64

	clock leaparray.Clock
}

// New creates a breaker driven by the wall clock.
func New(rule Rule) (*Breaker, error) {
	return NewWithClock(rule, leaparray.SystemClock{})
}

// NewWithClock creates a breaker driven by clock, enabling deterministic
// time travel in tests.
func NewWithClock(rule Rule, clock leaparray.Clock) (*Breaker, error) {
	if err := validate(rule); err != nil {
		return nil, err
	}
	if clock == nil {
		return nil, fmt.Errorf("%w: clock must not be nil", ErrInvalidRule)
	}
	if rule.SampleCount == 0 {
		rule.SampleCount = 1
	}
	intervalMs := rule.StatIntervalMs / int64(rule.SampleCount)
	la, err := leaparray.NewWithClock(rule.SampleCount, intervalMs, clock)
	if err != nil {
		return nil, fmt.Errorf("%w: %v", ErrInvalidRule, err)
	}
	b := &Breaker{rule: rule, la: la, clock: clock}
	b.state.Store(int32(StateClosed))
	return b, nil
}

// Rule returns a copy of the breaker's rule.
func (b *Breaker) Rule() Rule { return b.rule }

// State returns the current breaker state.
func (b *Breaker) State() State { return State(b.state.Load()) }

func (b *Breaker) nowMs() int64 { return b.clock.Now().UnixMilli() }

func (b *Breaker) setState(s State) { b.state.Store(int32(s)) }

// Token represents an admitted call. Its completion methods record the call
// outcome and may transition the breaker.
type Token struct {
	breaker *Breaker
	probe   bool
	startMs int64
	done    atomic.Bool
}

// Allow checks whether a new call may proceed. On success the returned Token
// must be completed exactly once via Success, Error, or Complete. A non-nil
// error means the call is rejected and must not be completed.
func (b *Breaker) Allow() (*Token, error) {
	b.mu.Lock()
	defer b.mu.Unlock()

	now := b.nowMs()

	switch b.State() {
	case StateClosed:
		b.la.AddPass()
		b.la.IncreaseInFlight()
		return &Token{breaker: b, startMs: now}, nil

	case StateOpen:
		if now-b.openStartMs >= b.rule.RetryTimeoutMs {
			b.enterHalfOpenLocked(now)
			return b.admitProbeLocked(now)
		}
		b.la.AddBlock()
		return nil, ErrOpen

	case StateHalfOpen:
		// An abandoned round (probes never completed) reopens the breaker.
		if b.rule.HalfOpenTimeoutMs > 0 && now-b.halfOpenStartMs >= b.rule.HalfOpenTimeoutMs {
			b.enterOpenLocked(now)
			b.la.AddBlock()
			return nil, ErrOpen
		}
		return b.admitProbeLocked(now)

	default:
		return nil, fmt.Errorf("circuitbreaker: unknown state %d", b.State())
	}
}

func (b *Breaker) admitProbeLocked(now int64) (*Token, error) {
	maxProbes := b.rule.HalfOpenMaxProbes
	if maxProbes == 0 {
		maxProbes = 1
	}
	if b.probesAdmitted >= maxProbes {
		b.la.AddBlock()
		return nil, ErrOpen
	}
	b.probesAdmitted++
	b.la.AddPass()
	b.la.IncreaseInFlight()
	return &Token{breaker: b, probe: true, startMs: now}, nil
}

func (b *Breaker) enterOpenLocked(now int64) {
	b.setState(StateOpen)
	b.openStartMs = now
	b.probesAdmitted = 0
	b.probesFinished = 0
	b.probeFailed = false
	// Start a fresh observation period so stale window data can never seed
	// the next Closed evaluation.
	b.la.Reset()
}

func (b *Breaker) enterHalfOpenLocked(now int64) {
	b.setState(StateHalfOpen)
	b.halfOpenStartMs = now
	b.probesAdmitted = 0
	b.probesFinished = 0
	b.probeFailed = false
}

// Success records a successful call with its response time in milliseconds.
func (t *Token) Success(rtMs int64) { t.complete(rtMs, false) }

// Error records a failed call with its response time in milliseconds.
func (t *Token) Error(rtMs int64) { t.complete(rtMs, true) }

// Complete records a call, marking it failed when err is non-nil. Response
// time is measured from token admission to completion.
func (t *Token) Complete(err error) {
	rtMs := t.breaker.nowMs() - t.startMs
	t.complete(rtMs, err != nil)
}

func (t *Token) complete(rtMs int64, callErr bool) {
	if !t.done.CompareAndSwap(false, true) {
		return
	}
	b := t.breaker
	if rtMs < 0 {
		rtMs = 0
	}

	// Window updates happen outside the state lock; every counter is atomic.
	b.la.DecreaseInFlight()
	if callErr {
		b.la.AddError(rtMs)
	} else {
		b.la.AddSuccess(rtMs)
	}
	if rtMs > b.rule.MaxAllowedRtMs {
		b.la.AddSlow()
	}

	b.mu.Lock()
	defer b.mu.Unlock()

	if t.probe {
		b.finishProbeLocked(b.nowMs(), callErr)
		return
	}

	// A non-probe call admitted while Closed but completed after a trip cannot
	// alter the new state.
	if b.State() != StateClosed {
		return
	}

	if callErr {
		b.errorStreak++
	} else {
		b.errorStreak = 0
	}

	if b.checkTripLocked() {
		b.enterOpenLocked(b.nowMs())
	}
}

// checkTripLocked evaluates the configured strategy against the current
// sliding-window snapshot.
func (b *Breaker) checkTripLocked() bool {
	switch b.rule.Strategy {
	case StrategyErrorCount:
		return b.errorStreak >= int64(b.rule.Threshold)

	case StrategyErrorRatio:
		snap := b.la.SnapshotNow()
		if snap.Completed() < b.rule.MinRequestAmount {
			return false
		}
		return snap.ErrorRatio() > b.rule.Threshold

	case StrategySlowRequestRatio:
		snap := b.la.SnapshotNow()
		if snap.Completed() < b.rule.MinRequestAmount {
			return false
		}
		return snap.SlowRatio() > b.rule.Threshold

	default:
		return false
	}
}

func (b *Breaker) finishProbeLocked(now int64, callErr bool) {
	// A HalfOpen round can only be resolved while HalfOpen.
	if b.State() != StateHalfOpen {
		return
	}
	b.probesFinished++
	if callErr {
		b.probeFailed = true
	}

	maxProbes := b.rule.HalfOpenMaxProbes
	if maxProbes == 0 {
		maxProbes = 1
	}

	switch {
	case b.probeFailed:
		// Any probe failure immediately reopens the breaker and restarts the
		// sleep timer.
		b.enterOpenLocked(now)
	case b.probesFinished >= maxProbes:
		// Every admitted probe succeeded: close and start a clean period.
		b.errorStreak = 0
		b.la.Reset()
		b.setState(StateClosed)
	}
}

// Stats exposes the current sliding-window snapshot and concurrency.
type Stats struct {
	Snapshot        leaparray.Snapshot
	CurrentInFlight int64
	ErrorStreak     int64
}

// StatsNow returns the metrics visible at the current instant.
func (b *Breaker) StatsNow() Stats {
	b.mu.Lock()
	streak := b.errorStreak
	b.mu.Unlock()
	return Stats{
		Snapshot:        b.la.SnapshotNow(),
		CurrentInFlight: b.la.CurrentInFlight(),
		ErrorStreak:     streak,
	}
}
