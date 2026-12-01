package canary

import (
	"errors"
	"fmt"
	"sync"
	"time"
)

// Sentinel errors that callers can inspect with errors.Is.
var (
	// ErrLocked is returned after a rollback/abort has latched the
	// controller: the canary weight is zero and no further progress is
	// possible. The same path rejects stale window events after lock.
	ErrLocked = errors.New("canary: controller locked after rollback/abort")
	// ErrTerminal is returned for lifecycle calls in Aborted/Completed.
	ErrTerminal = errors.New("canary: controller is in a terminal state")
	// ErrInvalidState is returned when a transition is illegal now.
	ErrInvalidState = errors.New("canary: operation not valid in current state")
	// ErrWindowNotDue means CloseWindow was called before the window ends.
	ErrWindowNotDue = errors.New("canary: analysis window is not due yet")
	// ErrWindowClosed means the window has already been evaluated
	// (duplicate/stale promotion attempt).
	ErrWindowClosed = errors.New("canary: window already closed")
	// ErrStaleEvent means an event belongs to a superseded window or
	// arrived out of chronological order.
	ErrStaleEvent = errors.New("canary: stale or out-of-order event")
)

// EventType enumerates controller event-log entries.
type EventType string

const (
	EventStarted        EventType = "started"
	EventWarmupEnded    EventType = "warmup_ended"
	EventWindowOpened   EventType = "window_opened"
	EventWindowClosed   EventType = "window_closed"
	EventWindowExtended EventType = "window_extended"
	EventPromoted       EventType = "promoted"
	EventPaused         EventType = "paused"
	EventResumed        EventType = "resumed"
	EventRolledBack     EventType = "rolled_back"
	EventAborted        EventType = "aborted"
	EventCompleted      EventType = "completed"
)

// Event is one immutable controller lifecycle entry.
type Event struct {
	Seq        int
	Type       EventType
	At         time.Time
	Stage      int
	Window     int
	Generation int64
	Detail     string
}

// Snapshot is a point-in-time, lock-free view of the controller.
type Snapshot struct {
	State            State
	StageIndex       int
	WindowIndex      int
	Generation       int64
	CanaryWeight     int
	StageSamplesBase int
	StageSamplesCan  int
	AnalyzeElapsed   time.Duration
	LastReport       *AnalysisReport
	PausedReason     string
}

// Controller drives a canary rollout through its declarative stage table.
// All exported methods are safe for concurrent use and fully deterministic
// given the injected Clock.
type Controller struct {
	mu sync.Mutex

	cfg Config

	state      State
	stageIndex int
	windowIdx  int
	generation int64

	stageStart   time.Time
	warmupEnd    time.Time
	analyzeStart time.Time
	windowEnd    time.Time
	analyzeTotal time.Duration

	samples []Sample

	softConsecutive map[string]int
	compositeFails  int

	locked       bool
	pausedReason string
	lastReport   *AnalysisReport

	lastEventAt time.Time
	events      []Event
	seq         int
}

// NewController validates the config and starts the rollout in
// Initializing. The first Tick applies the initial stage weight and
// moves into Warming.
func NewController(cfg Config) (*Controller, error) {
	if err := cfg.Validate(); err != nil {
		return nil, err
	}
	for i := range cfg.Metrics {
		if cfg.Metrics[i].Weight <= 0 {
			cfg.Metrics[i].Weight = 1
		}
	}
	c := &Controller{
		cfg:             cfg,
		state:           Initializing,
		softConsecutive: map[string]int{},
	}
	c.log(EventStarted, "rollout initialized")
	return c, nil
}

func (c *Controller) log(t EventType, detail string) {
	c.seq++
	c.events = append(c.events, Event{
		Seq:        c.seq,
		Type:       t,
		At:         c.cfg.Clock.Now(),
		Stage:      c.stageIndex,
		Window:     c.windowIdx,
		Generation: c.generation,
		Detail:     detail,
	})
}

func (c *Controller) checkOrder(now time.Time) error {
	if !c.lastEventAt.IsZero() && now.Before(c.lastEventAt) {
		return ErrStaleEvent
	}
	return nil
}

// Tick advances the state machine using the injected clock. It is
// idempotent: calling it repeatedly without time moving never emits
// duplicate transitions.
func (c *Controller) Tick() (Snapshot, error) {
	c.mu.Lock()
	defer c.mu.Unlock()

	now := c.cfg.Clock.Now()
	if err := c.checkOrder(now); err != nil {
		return c.snapshotLocked(), err
	}
	if c.state == RollingBack {
		// The rollback latch has been applied; one more tick finalizes
		// the terminal Aborted state.
		c.state = Aborted
		c.locked = true
		c.lastEventAt = now
		c.log(EventAborted, "rollback latched, canary weight locked at zero")
		return c.snapshotLocked(), nil
	}
	if c.locked || c.state.Terminal() {
		return c.snapshotLocked(), ErrLocked
	}
	c.lastEventAt = now

	switch c.state {
	case Initializing:
		c.enterStageLocked(now)
	case Warming:
		if !now.Before(c.warmupEnd) {
			c.beginAnalyzingLocked(now)
		}
	case Analyzing:
		if !now.Before(c.windowEnd) {
			if err := c.closeWindowLocked(now); err != nil {
				return c.snapshotLocked(), err
			}
		}
	case Promoting:
		c.completePromotionLocked(now)
	case Paused:
		// Await explicit Resume; ticks are harmless no-ops.
	}
	return c.snapshotLocked(), nil
}

func (c *Controller) enterStageLocked(now time.Time) {
	st := c.cfg.Stages[c.stageIndex]
	c.generation++
	c.windowIdx = 0
	c.samples = nil
	c.softConsecutive = map[string]int{}
	c.compositeFails = 0
	c.analyzeTotal = 0
	c.pausedReason = ""

	if err := c.cfg.Applier.ApplyWeight(st.CanaryWeight, c.stageIndex, now); err != nil {
		// An applier failure latches an abort rather than silently
		// advancing the state machine.
		c.state = Aborted
		c.locked = true
		c.log(EventAborted, "weight applier failed: "+err.Error())
		return
	}

	c.state = Warming
	c.stageStart = now
	c.warmupEnd = now.Add(st.Warmup)
	name := st.Name
	if name == "" {
		name = fmt.Sprintf("stage-%d", c.stageIndex)
	}
	c.log(EventStarted, fmt.Sprintf("enter %s weight=%d%% warmup=%s", name, st.CanaryWeight, st.Warmup))
}

func (c *Controller) beginAnalyzingLocked(now time.Time) {
	c.state = Analyzing
	c.analyzeStart = now
	c.windowEnd = now.Add(c.cfg.Window)
	c.log(EventWarmupEnded, "warmup complete")
	c.log(EventWindowOpened, fmt.Sprintf("analysis window %d opened", c.windowIdx))
}

func (c *Controller) openNextWindowLocked(now time.Time) {
	c.windowIdx++
	c.analyzeStart = now
	c.windowEnd = now.Add(c.cfg.Window)
	c.log(EventWindowOpened, fmt.Sprintf("analysis window %d opened", c.windowIdx))
}

// Record ingests an observed request. Samples arriving during warmup are
// accepted but excluded from analysis. Recording after a rollback is
// rejected because the controller is locked.
func (c *Controller) Record(s Sample) error {
	c.mu.Lock()
	defer c.mu.Unlock()

	now := c.cfg.Clock.Now()
	if err := c.checkOrder(now); err != nil {
		return err
	}
	c.lastEventAt = now

	if c.locked || c.state.Terminal() {
		return ErrLocked
	}
	if c.state != Warming && c.state != Analyzing && c.state != Paused {
		return ErrInvalidState
	}
	if c.state != Analyzing {
		// Warmup/paused traffic never enters analysis data sets.
		return nil
	}
	c.samples = append(c.samples, s)
	return nil
}

// CloseWindow explicitly evaluates the current analysis window. Tick
// performs the same action automatically once the window is due, so this
// method exists for callers driving evaluation manually. A second call
// after evaluation fails with ErrWindowClosed.
func (c *Controller) CloseWindow() (*AnalysisReport, error) {
	c.mu.Lock()
	defer c.mu.Unlock()

	now := c.cfg.Clock.Now()
	if err := c.checkOrder(now); err != nil {
		return nil, err
	}
	if c.locked || c.state.Terminal() {
		return nil, ErrLocked
	}
	c.lastEventAt = now

	if c.state != Analyzing {
		// Any non-Analyzing state means the window that produced this
		// call has already been evaluated or superseded: the event is stale.
		return nil, fmt.Errorf("%w: current state %s has no open window", ErrWindowClosed, c.state)
	}
	if now.Before(c.windowEnd) {
		return nil, ErrWindowNotDue
	}
	if err := c.closeWindowLocked(now); err != nil {
		return nil, err
	}
	return c.lastReport, nil
}

func (c *Controller) countSamplesLocked() (nBase, nCan int) {
	for _, s := range c.samples {
		switch s.Group {
		case Baseline:
			nBase++
		case Canary:
			nCan++
		}
	}
	return nBase, nCan
}

func (c *Controller) findMetric(name string) *MetricSpec {
	for i := range c.cfg.Metrics {
		if c.cfg.Metrics[i].Name == name {
			return &c.cfg.Metrics[i]
		}
	}
	return nil
}

// Resume continues from Paused with a fresh window, discarding the
// accumulated failing evidence of the parked stage.
func (c *Controller) Resume() (Snapshot, error) {
	c.mu.Lock()
	defer c.mu.Unlock()

	now := c.cfg.Clock.Now()
	if err := c.checkOrder(now); err != nil {
		return c.snapshotLocked(), err
	}
	if c.locked || c.state.Terminal() {
		return c.snapshotLocked(), ErrLocked
	}
	if c.state != Paused {
		return c.snapshotLocked(), ErrInvalidState
	}
	c.lastEventAt = now
	c.state = Analyzing
	c.pausedReason = ""
	c.softConsecutive = map[string]int{}
	c.compositeFails = 0
	c.analyzeTotal = 0
	c.beginAnalyzingLocked(now)
	c.log(EventResumed, "manual resume after pause")
	return c.snapshotLocked(), nil
}

// Abort terminates the rollout from any non-terminal state and latches
// the controller, forcing canary weight to zero.
func (c *Controller) Abort(reason string) (Snapshot, error) {
	c.mu.Lock()
	defer c.mu.Unlock()

	now := c.cfg.Clock.Now()
	if err := c.checkOrder(now); err != nil {
		return c.snapshotLocked(), err
	}
	if c.locked || c.state.Terminal() {
		return c.snapshotLocked(), ErrTerminal
	}
	c.lastEventAt = now
	c.rollbackLocked(now, "manual abort: "+reason)
	c.state = Aborted
	c.locked = true
	return c.snapshotLocked(), nil
}

func (c *Controller) pauseLocked(now time.Time, reason string) {
	c.state = Paused
	c.pausedReason = reason
	c.log(EventPaused, reason)
}

// rollbackLocked atomically switches canary traffic to zero, enters the
// RollingBack latch and rejects every subsequent progress event. The
// weight switch and the lock flip happen under the same mutex.
func (c *Controller) rollbackLocked(now time.Time, reason string) {
	_ = c.cfg.Applier.ApplyWeight(0, c.stageIndex, now)
	c.state = RollingBack
	c.locked = true
	c.pausedReason = reason
	c.log(EventRolledBack, reason+"; canary weight set to zero and controller locked")
}

func (c *Controller) completePromotionLocked(now time.Time) {
	if c.stageIndex == len(c.cfg.Stages)-1 {
		c.state = Completed
		c.log(EventCompleted, "final stage reached 100% canary")
		return
	}
	c.stageIndex++
	c.enterStageLocked(now)
}

// State returns the current state-machine state.
func (c *Controller) State() State {
	c.mu.Lock()
	defer c.mu.Unlock()
	return c.state
}

// Generation returns the monotonic stage generation counter; it changes
// on every stage entry and can be used to invalidate stale events.
func (c *Controller) Generation() int64 {
	c.mu.Lock()
	defer c.mu.Unlock()
	return c.generation
}

// Events returns a defensive copy of the event log.
func (c *Controller) Events() []Event {
	c.mu.Lock()
	defer c.mu.Unlock()
	out := make([]Event, len(c.events))
	copy(out, c.events)
	return out
}

// Snapshot returns a point-in-time copy of controller status.
func (c *Controller) Snapshot() Snapshot {
	c.mu.Lock()
	defer c.mu.Unlock()
	return c.snapshotLocked()
}

func (c *Controller) snapshotLocked() Snapshot {
	nBase, nCan := c.countSamplesLocked()
	weight := 0
	if c.stageIndex < len(c.cfg.Stages) && c.state != RollingBack && c.state != Aborted {
		weight = c.cfg.Stages[c.stageIndex].CanaryWeight
	}
	snap := Snapshot{
		State:            c.state,
		StageIndex:       c.stageIndex,
		WindowIndex:      c.windowIdx,
		Generation:       c.generation,
		CanaryWeight:     weight,
		StageSamplesBase: nBase,
		StageSamplesCan:  nCan,
		AnalyzeElapsed:   c.analyzeTotal,
		PausedReason:     c.pausedReason,
	}
	if c.lastReport != nil {
		report := *c.lastReport
		snap.LastReport = &report
	}
	return snap
}
