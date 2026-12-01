package scheduler

import (
	"sort"
	"time"
)

type speculationSample struct {
	task      *taskState
	attempt   *TaskAttempt
	progress  float64
	remaining float64 // seconds
	total     float64 // elapsed + remaining, seconds
}

// maybeSpeculateLocked compares running attempts in each runnable stage. An
// attempt becomes a speculation candidate when:
//
//  1. its progress is below the configured progress percentile of its peers,
//  2. its estimated total runtime (elapsed + projected remaining) exceeds
//     SlowFactor times the median total runtime of its peers, and
//  3. it is inside the configured progress window and has no live speculative
//     copy.
//
// Remaining time is estimated from the attempt's observed progress rate:
// elapsed * (1-progress) / progress. Comparing total runtime rather than raw
// remaining time avoids penalizing attempts that simply started later.
func (s *Scheduler) maybeSpeculateLocked(now time.Time) []Action {
	cfg := s.opts.Speculation
	if cfg.Disabled || s.state != JobRunning {
		return nil
	}

	var actions []Action
	for _, id := range s.order {
		st := s.stages[id]
		if st.done {
			continue
		}

		samples := make([]speculationSample, 0)
		progresses := make([]float64, 0)
		for _, t := range st.tasks {
			if t.committed {
				continue
			}
			for _, aid := range t.active {
				a := s.attempts[aid]
				if a == nil || a.State != AttemptRunning || a.Speculative || a.Epoch != st.epoch {
					continue
				}
				if a.Progress <= 0 || a.Progress < cfg.MinProgress || a.Progress > cfg.MaxProgress {
					continue
				}
				if a.StartedAt.IsZero() {
					continue
				}
				elapsed := now.Sub(a.StartedAt)
				if elapsed <= 0 {
					continue
				}
				remaining := elapsed.Seconds() * (1 - a.Progress) / a.Progress
				samples = append(samples, speculationSample{
					task:      t,
					attempt:   a,
					progress:  a.Progress,
					remaining: remaining,
					total:     elapsed.Seconds() + remaining,
				})
				progresses = append(progresses, a.Progress)
			}
		}
		if len(samples) < cfg.MinRunningTasks {
			continue
		}

		progressThreshold := percentile(progresses, cfg.ProgressPercentile)
		for i, sm := range samples {
			t := sm.task
			if sm.progress >= progressThreshold {
				continue
			}
			if t.specCount >= cfg.MaxSpeculativeAttemptsPerTask || s.hasActiveSpeculativeLocked(t) {
				continue
			}
			if cfg.Cooldown > 0 && !t.lastSpeculation.IsZero() && now.Sub(t.lastSpeculation) < cfg.Cooldown {
				continue
			}

			peerTotals := make([]float64, 0, len(samples)-1)
			for j, other := range samples {
				if j != i {
					peerTotals = append(peerTotals, other.total)
				}
			}
			if len(peerTotals) == 0 {
				continue
			}
			medianTotal := percentile(peerTotals, 0.5)
			if sm.remaining <= 0 || sm.total < cfg.SlowFactor*medianTotal {
				continue
			}

			actions = append(actions, s.launchAttemptLocked(t, true, now))
		}
	}
	return actions
}

// percentile returns a linearly interpolated percentile of values. p is
// clamped to [0, 1]. The input is not modified.
func percentile(values []float64, p float64) float64 {
	if len(values) == 0 {
		return 0
	}
	if p < 0 {
		p = 0
	}
	if p > 1 {
		p = 1
	}
	sorted := append([]float64(nil), values...)
	sort.Float64s(sorted)
	if len(sorted) == 1 {
		return sorted[0]
	}
	rank := p * float64(len(sorted)-1)
	lower := int(rank)
	upper := lower
	if lower < len(sorted)-1 {
		upper = lower + 1
	}
	frac := rank - float64(lower)
	return sorted[lower]*(1-frac) + sorted[upper]*frac
}
