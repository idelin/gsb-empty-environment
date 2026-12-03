package autoscaler

import "time"

// CooldownConfig controls anti-flapping delays.
type CooldownConfig struct {
	ScaleDownDelayAfterAdd     time.Duration
	ScaleDownUnneededTime      time.Duration
	ScaleDownDelayAfterDelete  time.Duration
	ScaleDownDelayAfterFailure time.Duration
}

// CooldownState tracks scale-up/scale-down events and how long individual
// nodes have continuously looked unneeded. It is deliberately explicit about
// time: callers pass the current time to every observation, making replay and
// tests deterministic.
type CooldownState struct {
	LastScaleUp   time.Time
	LastScaleDown time.Time
	LastFailure   time.Time
	UnneededSince map[string]time.Time
	NodeAddedAt   map[string]time.Time
}

// ScaleDownState is a compatibility alias for CooldownState.
type ScaleDownState = CooldownState

// StateMachine is a compatibility alias for CooldownState.
type StateMachine = CooldownState

// NewCooldownState returns an initialized state machine.
func NewCooldownState() *CooldownState {
	return &CooldownState{
		UnneededSince: make(map[string]time.Time),
		NodeAddedAt:   make(map[string]time.Time),
	}
}

// NewScaleDownState returns an initialized state machine.
func NewScaleDownState() *CooldownState { return NewCooldownState() }

// NewStateMachine returns an initialized state machine.
func NewStateMachine() *CooldownState { return NewCooldownState() }

func (s *CooldownState) ensureMaps() {
	if s.UnneededSince == nil {
		s.UnneededSince = make(map[string]time.Time)
	}
	if s.NodeAddedAt == nil {
		s.NodeAddedAt = make(map[string]time.Time)
	}
}

// RecordScaleUp records an expansion. It resets every unneeded timer because
// the load decision that caused expansion has just changed the cluster.
func (s *CooldownState) RecordScaleUp(now time.Time, nodes ...string) {
	s.LastScaleUp = now
	s.UnneededSince = make(map[string]time.Time)
	s.ensureMaps()
	for _, node := range nodes {
		s.NodeAddedAt[node] = now
	}
}

// RecordScaleUpNodes records an expansion and the nodes it created.
func (s *CooldownState) RecordScaleUpNodes(now time.Time, nodes []string) {
	s.RecordScaleUp(now, nodes...)
}

// OnScaleUp is an alias for RecordScaleUp.
func (s *CooldownState) OnScaleUp(now time.Time, nodes ...string) { s.RecordScaleUp(now, nodes...) }

// RecordNodeAdded records a node creation time without resetting unneeded
// timers.
func (s *CooldownState) RecordNodeAdded(node string, now time.Time) {
	s.ensureMaps()
	s.NodeAddedAt[node] = now
}

// MarkUnneeded starts or preserves an unneeded observation.
func (s *CooldownState) MarkUnneeded(node string, now time.Time) {
	s.ObserveNode(node, true, now)
}

// MarkNeeded clears an unneeded observation.
func (s *CooldownState) MarkNeeded(node string) {
	s.ObserveNode(node, false, time.Time{})
}

// RecordScaleDown records a successful node removal.
func (s *CooldownState) RecordScaleDown(now time.Time) { s.LastScaleDown = now }

// RecordFailure records a failed scale-down attempt.
func (s *CooldownState) RecordFailure(now time.Time) { s.LastFailure = now }

// ObserveNode updates the continuous-unneeded timer for a node. Calling it
// with unneeded=false clears the timer.
func (s *CooldownState) ObserveNode(node string, unneeded bool, now time.Time) {
	s.ensureMaps()
	if !unneeded {
		delete(s.UnneededSince, node)
		return
	}
	if _, ok := s.UnneededSince[node]; !ok {
		s.UnneededSince[node] = now
	}
}

// ObserveNodes updates all supplied nodes.
func (s *CooldownState) ObserveNodes(now time.Time, unneeded map[string]bool) {
	for node, state := range unneeded {
		s.ObserveNode(node, state, now)
	}
}

// UnneededDuration returns how long a node has continuously been unneeded.
func (s *CooldownState) UnneededDuration(node string, now time.Time) (time.Duration, bool) {
	if s.UnneededSince == nil {
		return 0, false
	}
	since, ok := s.UnneededSince[node]
	if !ok {
		return 0, false
	}
	d := now.Sub(since)
	if d < 0 {
		d = 0
	}
	return d, true
}

// CanScaleDown is the inverse of ScaleDownBlocked.
func (s *CooldownState) CanScaleDown(now time.Time, cfg CooldownConfig) bool {
	blocked, _, _ := s.ScaleDownBlocked(now, cfg)
	return !blocked
}

// ScaleDownBlocked reports whether a global cooldown currently forbids any
// scale-down. The returned time is when the blocking window ends.
func (s *CooldownState) ScaleDownBlocked(now time.Time, cfg CooldownConfig) (bool, time.Time, string) {
	check := func(last time.Time, delay time.Duration, reason string) (bool, time.Time, string) {
		if last.IsZero() || delay <= 0 {
			return false, time.Time{}, ""
		}
		until := last.Add(delay)
		if now.Before(until) {
			return true, until, reason
		}
		return false, time.Time{}, ""
	}
	if blocked, until, reason := check(s.LastScaleUp, cfg.ScaleDownDelayAfterAdd, "scale-down delay after add"); blocked {
		return blocked, until, reason
	}
	if blocked, until, reason := check(s.LastScaleDown, cfg.ScaleDownDelayAfterDelete, "scale-down delay after delete"); blocked {
		return blocked, until, reason
	}
	if blocked, until, reason := check(s.LastFailure, cfg.ScaleDownDelayAfterFailure, "scale-down delay after failure"); blocked {
		return blocked, until, reason
	}
	return false, time.Time{}, ""
}

// NodeEligible applies ScaleDownUnneededTime to one node.
func (s *CooldownState) NodeEligible(node string, now time.Time, cfg CooldownConfig) (bool, time.Duration, string) {
	if added, ok := s.NodeAddedAt[node]; ok && cfg.ScaleDownDelayAfterAdd > 0 {
		until := added.Add(cfg.ScaleDownDelayAfterAdd)
		if now.Before(until) {
			return false, until.Sub(now), "scale-down delay after node add has not elapsed"
		}
	}
	duration, observed := s.UnneededDuration(node, now)
	if !observed {
		return false, 0, "node has not been observed as unneeded"
	}
	if cfg.ScaleDownUnneededTime > 0 && duration < cfg.ScaleDownUnneededTime {
		return false, cfg.ScaleDownUnneededTime - duration, "scale-down unneeded time has not elapsed"
	}
	return true, 0, ""
}

// Eligible returns the subset of nodes that satisfy the unneeded-time window.
func (s *CooldownState) Eligible(nodes []string, now time.Time, cfg CooldownConfig) []string {
	eligible := make([]string, 0, len(nodes))
	for _, node := range nodes {
		if ok, _, _ := s.NodeEligible(node, now, cfg); ok {
			eligible = append(eligible, node)
		}
	}
	return eligible
}
