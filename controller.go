package taint

import (
	"sync"
	"time"
)

// EvictionEvent describes a Pod eviction initiated by a Controller.
type EvictionEvent struct {
	At             time.Time      `json:"at"`
	Reason         EvictionReason `json:"reason"`
	Violations     []Taint        `json:"violations,omitempty"`
	ExpiringTaints []Taint        `json:"expiringTaints,omitempty"`
	Deadline       time.Time      `json:"deadline,omitempty"`
	HasDeadline    bool           `json:"hasDeadline"`
}

// Snapshot is a consistent view of the controller state.
type Snapshot struct {
	Taints      []Taint      `json:"taints"`
	Tolerations []Toleration `json:"tolerations"`
	Decision    Decision     `json:"decision"`
	Evicted     bool         `json:"evicted"`
	Deadline    time.Time    `json:"deadline,omitempty"`
	HasDeadline bool         `json:"hasDeadline"`
}

// Option configures a Controller.
type Option func(*Controller)

// WithClock replaces the controller clock.
func WithClock(clock Clock) Option {
	return func(controller *Controller) {
		if clock != nil {
			controller.clock = clock
		}
	}
}

// WithEvictionHandler installs a callback invoked exactly once when the Pod is
// evicted.
func WithEvictionHandler(handler func(EvictionEvent)) Option {
	return func(controller *Controller) {
		controller.evictionHandler = handler
	}
}

// Controller maintains NoExecute deadlines for one Pod as node taints and Pod
// tolerations change. It is safe for concurrent use.
type Controller struct {
	clock           Clock
	evictionHandler func(EvictionEvent)

	mu          sync.Mutex
	taints      []Taint
	tolerations []Toleration
	revision    uint64
	timer       *managedTimer
	deadline    time.Time
	hasDeadline bool
	evicted     bool
	closed      bool
	done        chan struct{}
	stopOnce    sync.Once
}

type taintIdentity struct {
	key    string
	value  string
	effect Effect
}

type managedTimer struct {
	timer    Timer
	cancel   chan struct{}
	stopOnce sync.Once
}

// NewController creates an eviction controller. Call Stop when the controller
// is no longer needed.
func NewController(options ...Option) *Controller {
	controller := &Controller{
		clock: SystemClock,
		done:  make(chan struct{}),
	}
	for _, option := range options {
		if option != nil {
			option(controller)
		}
	}
	if controller.clock == nil {
		controller.clock = SystemClock
	}
	return controller
}

// SetEvictionHandler replaces the eviction callback. A nil callback disables
// it without disabling eviction state.
func (controller *Controller) SetEvictionHandler(handler func(EvictionEvent)) {
	controller.mu.Lock()
	controller.evictionHandler = handler
	controller.mu.Unlock()
}

// Update replaces the complete node taint and Pod toleration snapshot and
// reconciles the eviction timer.
func (controller *Controller) Update(taints []Taint, tolerations []Toleration) Decision {
	now := controller.clock.Now()

	controller.mu.Lock()
	return controller.updateLocked(now, taints, tolerations)
}

func (controller *Controller) updateLocked(now time.Time, taints []Taint, tolerations []Toleration) Decision {
	if controller.closed {
		controller.mu.Unlock()
		return Evaluate(tolerations, taints, now)
	}

	controller.revision++
	controller.taints = controller.reconcileTaintTimes(now, taints)
	controller.tolerations = cloneTolerations(tolerations)
	decision := Evaluate(controller.tolerations, controller.taints, now)

	oldTimer := controller.timer
	controller.timer = nil
	var event *EvictionEvent
	handler := controller.evictionHandler

	if !controller.evicted {
		switch decision.NoExecute.Action {
		case NoExecuteEvictNow:
			controller.evicted = true
			controller.hasDeadline = false
			controller.deadline = time.Time{}
			event = &EvictionEvent{
				At:             now,
				Reason:         decision.NoExecute.Reason,
				Violations:     cloneTaints(decision.NoExecute.Violations),
				ExpiringTaints: cloneTaints(decision.NoExecute.ExpiringTaints),
				Deadline:       decision.NoExecute.Deadline,
				HasDeadline:    decision.NoExecute.HasDeadline,
			}
		case NoExecuteSchedule:
			deadline := decision.NoExecute.Deadline
			if oldTimer == nil || !controller.hasDeadline || !controller.deadline.Equal(deadline) {
				controller.deadline = deadline
				controller.hasDeadline = true
				controller.timer = controller.startTimerLocked(deadline.Sub(now), deadline)
			} else {
				controller.timer = oldTimer
				oldTimer = nil
			}
		case NoExecuteNone:
			controller.hasDeadline = false
			controller.deadline = time.Time{}
		}
	} else {
		controller.hasDeadline = false
		controller.deadline = time.Time{}
	}

	controller.mu.Unlock()
	if oldTimer != nil {
		oldTimer.stop()
	}
	if event != nil && handler != nil {
		handler(*event)
	}
	return decision
}

// UpdateTaints updates node taints while retaining the current Pod
// tolerations.
func (controller *Controller) UpdateTaints(taints []Taint) Decision {
	now := controller.clock.Now()
	controller.mu.Lock()
	tolerations := cloneTolerations(controller.tolerations)
	return controller.updateLocked(now, taints, tolerations)
}

// UpdateTolerations updates Pod tolerations while retaining the current node
// taints.
func (controller *Controller) UpdateTolerations(tolerations []Toleration) Decision {
	now := controller.clock.Now()
	controller.mu.Lock()
	taints := cloneTaints(controller.taints)
	return controller.updateLocked(now, taints, tolerations)
}

// SetTaints is an alias for UpdateTaints.
func (controller *Controller) SetTaints(taints []Taint) Decision {
	return controller.UpdateTaints(taints)
}

// SetTolerations is an alias for UpdateTolerations.
func (controller *Controller) SetTolerations(tolerations []Toleration) Decision {
	return controller.UpdateTolerations(tolerations)
}

// Snapshot returns the current state and a fresh evaluation at the clock's
// current time.
func (controller *Controller) Snapshot() Snapshot {
	now := controller.clock.Now()
	controller.mu.Lock()
	defer controller.mu.Unlock()

	return Snapshot{
		Taints:      cloneTaints(controller.taints),
		Tolerations: cloneTolerations(controller.tolerations),
		Decision:    Evaluate(controller.tolerations, controller.taints, now),
		Evicted:     controller.evicted,
		Deadline:    controller.deadline,
		HasDeadline: controller.hasDeadline,
	}
}

// Evicted reports whether an eviction has already been emitted.
func (controller *Controller) Evicted() bool {
	controller.mu.Lock()
	defer controller.mu.Unlock()
	return controller.evicted
}

// Stop cancels the active timer and any callback that has not fired yet.
func (controller *Controller) Stop() {
	controller.stopOnce.Do(func() {
		controller.mu.Lock()
		controller.closed = true
		controller.revision++
		activeTimer := controller.timer
		controller.timer = nil
		controller.hasDeadline = false
		controller.deadline = time.Time{}
		close(controller.done)
		controller.mu.Unlock()

		if activeTimer != nil {
			activeTimer.stop()
		}
	})
}

// Close implements io.Closer.
func (controller *Controller) Close() error {
	controller.Stop()
	return nil
}

func (controller *Controller) reconcileTaintTimes(now time.Time, taints []Taint) []Taint {
	previous := make(map[taintIdentity]time.Time, len(controller.taints))
	for _, taint := range controller.taints {
		if taint.TimeAdded != nil {
			previous[identityOf(taint)] = *taint.TimeAdded
		}
	}

	reconciled := make([]Taint, len(taints))
	for i, taint := range taints {
		taint = cloneTaint(taint)
		if taint.TimeAdded == nil {
			if added, ok := previous[identityOf(taint)]; ok {
				taint.TimeAdded = &added
			} else {
				added := now
				taint.TimeAdded = &added
			}
		}
		reconciled[i] = taint
	}
	return reconciled
}

func identityOf(taint Taint) taintIdentity {
	return taintIdentity{
		key:    taint.Key,
		value:  taint.Value,
		effect: taint.Effect,
	}
}

func (controller *Controller) startTimerLocked(remaining time.Duration, deadline time.Time) *managedTimer {
	timer := controller.clock.NewTimer(remaining)
	managed := &managedTimer{
		timer:  timer,
		cancel: make(chan struct{}),
	}
	revision := controller.revision
	go controller.waitForTimer(managed, revision, deadline)
	return managed
}

func (controller *Controller) waitForTimer(timer *managedTimer, revision uint64, deadline time.Time) {
	select {
	case <-timer.timer.C():
		controller.timerExpired(timer, revision, deadline)
	case <-timer.cancel:
		return
	case <-controller.done:
		return
	}
}

func (controller *Controller) timerExpired(timer *managedTimer, revision uint64, deadline time.Time) {
	now := controller.clock.Now()

	controller.mu.Lock()
	if controller.closed || controller.revision != revision || controller.timer != timer || controller.evicted {
		controller.mu.Unlock()
		return
	}
	if now.Before(deadline) {
		controller.revision++
		controller.timer = controller.startTimerLocked(deadline.Sub(now), deadline)
		controller.mu.Unlock()
		timer.stop()
		return
	}

	decision := EvaluateNoExecute(controller.tolerations, controller.taints, now)
	controller.evicted = true
	controller.timer = nil
	controller.hasDeadline = false
	controller.deadline = time.Time{}
	event := EvictionEvent{
		At:             now,
		Reason:         decision.Reason,
		Violations:     cloneTaints(decision.Violations),
		ExpiringTaints: cloneTaints(decision.ExpiringTaints),
		Deadline:       decision.Deadline,
		HasDeadline:    decision.HasDeadline,
	}
	handler := controller.evictionHandler
	controller.mu.Unlock()

	if handler != nil {
		handler(event)
	}
}

func (timer *managedTimer) stop() {
	timer.stopOnce.Do(func() {
		timer.timer.Stop()
		close(timer.cancel)
	})
}
