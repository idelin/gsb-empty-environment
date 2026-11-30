package hpa

import (
	"sort"
	"sync"
	"time"
)

// Stabilizer keeps raw recommendations and applies independent up/down
// stabilization windows. It is safe for concurrent use.
type Stabilizer struct {
	scaleUpWindow   time.Duration
	scaleDownWindow time.Duration

	mu      sync.Mutex
	history []Recommendation
}

// NewStabilizer constructs a stabilizer with exactly the supplied windows.
// Negative windows are treated as zero.
func NewStabilizer(scaleUpWindow, scaleDownWindow time.Duration) *Stabilizer {
	if scaleUpWindow < 0 {
		scaleUpWindow = 0
	}
	if scaleDownWindow < 0 {
		scaleDownWindow = 0
	}
	return &Stabilizer{
		scaleUpWindow:   scaleUpWindow,
		scaleDownWindow: scaleDownWindow,
	}
}

// NewDefaultStabilizer uses a zero scale-up window and Kubernetes' 300 second
// scale-down window.
func NewDefaultStabilizer() *Stabilizer {
	return NewStabilizer(0, DefaultScaleDownStabilizationWindow)
}

// Windows returns the configured windows.
func (s *Stabilizer) Windows() (time.Duration, time.Duration) {
	if s == nil {
		return 0, 0
	}
	return s.scaleUpWindow, s.scaleDownWindow
}

// Stabilize records proposal as a raw recommendation at now, prunes records
// outside both windows, and applies the direction-specific bound.
//
// The result never reverses the requested direction: a scale-up recommendation
// can be capped to currentReplicas but cannot be turned into a scale-down, and
// vice versa.
func (s *Stabilizer) Stabilize(now time.Time, currentReplicas, proposal int32) int32 {
	if s == nil {
		return proposal
	}

	s.mu.Lock()
	defer s.mu.Unlock()

	s.history = append(s.history, Recommendation{At: now, Replicas: proposal})
	s.sortLocked()
	s.pruneLocked(now)

	switch {
	case proposal > currentReplicas && s.scaleUpWindow > 0:
		lowest := int32(0)
		found := false
		for _, recommendation := range s.history {
			if !withinWindow(recommendation.At, now, s.scaleUpWindow) {
				continue
			}
			if !found || recommendation.Replicas < lowest {
				lowest = recommendation.Replicas
				found = true
			}
		}
		if found {
			if lowest < currentReplicas {
				lowest = currentReplicas
			}
			if proposal > lowest {
				return lowest
			}
		}
	case proposal < currentReplicas && s.scaleDownWindow > 0:
		highest := int32(0)
		found := false
		for _, recommendation := range s.history {
			if !withinWindow(recommendation.At, now, s.scaleDownWindow) {
				continue
			}
			if !found || recommendation.Replicas > highest {
				highest = recommendation.Replicas
				found = true
			}
		}
		if found {
			if highest > currentReplicas {
				highest = currentReplicas
			}
			if proposal < highest {
				return highest
			}
		}
	}
	return proposal
}

// Record adds a raw recommendation without applying a stabilization decision.
// It is useful when restoring history at controller startup.
func (s *Stabilizer) Record(at time.Time, replicas int32) {
	if s == nil {
		return
	}
	s.mu.Lock()
	defer s.mu.Unlock()
	s.history = append(s.history, Recommendation{At: at, Replicas: replicas})
	s.sortLocked()
	s.pruneLocked(at)
}

// Prune removes recommendations that are no longer relevant to either window.
func (s *Stabilizer) Prune(now time.Time) {
	if s == nil {
		return
	}
	s.mu.Lock()
	defer s.mu.Unlock()
	s.pruneLocked(now)
}

// Recommendations returns a copy of the retained raw recommendation history.
func (s *Stabilizer) Recommendations() []Recommendation {
	if s == nil {
		return nil
	}
	s.mu.Lock()
	defer s.mu.Unlock()
	out := make([]Recommendation, len(s.history))
	copy(out, s.history)
	return out
}

func (s *Stabilizer) sortLocked() {
	sort.SliceStable(s.history, func(i, j int) bool {
		return s.history[i].At.Before(s.history[j].At)
	})
}

func (s *Stabilizer) pruneLocked(now time.Time) {
	retention := s.scaleUpWindow
	if s.scaleDownWindow > retention {
		retention = s.scaleDownWindow
	}

	cutoff := now.Add(-retention)
	kept := s.history[:0]
	for _, recommendation := range s.history {
		if recommendation.At.After(now) {
			// Future records are not usable evidence.
			continue
		}
		if retention == 0 && !recommendation.At.Equal(now) {
			continue
		}
		if recommendation.At.Before(cutoff) {
			continue
		}
		kept = append(kept, recommendation)
	}
	s.history = kept
}

func withinWindow(at, now time.Time, window time.Duration) bool {
	if at.After(now) {
		return false
	}
	return !at.Before(now.Add(-window))
}
