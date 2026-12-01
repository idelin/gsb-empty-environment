package pool_test

import (
	"fmt"
	"sort"
	"testing"
	"time"

	"prescreen.local/ps-0c15a1d3e8/pool"
)

// simBaseTime is the fixed deterministic epoch used by all simulation clocks.
var simBaseTime = time.Date(2026, 6, 1, 12, 0, 0, 0, time.UTC)

// serviceFunc maps a request id to its simulated execution duration.
type serviceFunc func(requestID string) time.Duration

type simEvent struct {
	at  time.Time
	seq int
	run func()
}

// simulator is a deterministic discrete-event harness around pool.Manager.
// It advances a FakeClock to the next meaningful instant (scheduled arrival,
// completion or cold-start readiness), ticks the controller, fires due
// events, and arms completion events for every request that reaches Running.
type simulator struct {
	t       *testing.T
	clk     *pool.FakeClock
	mgr     *pool.Manager
	fid     string
	service serviceFunc

	events  []simEvent
	seq     int
	compAt  map[string]time.Time
	done    map[string]bool
	allIDs  []string
	maxLive int
}

func newSimulator(t *testing.T, cfg pool.Config, service serviceFunc) *simulator {
	t.Helper()
	clk := pool.NewFakeClock(simBaseTime)
	mgr := pool.NewManager(clk)
	if err := mgr.Register(cfg); err != nil {
		t.Fatalf("register %s: %v", cfg.FunctionID, err)
	}
	return newSimulatorWith(t, clk, mgr, cfg.FunctionID, service)
}

func newSimulatorWith(t *testing.T, clk *pool.FakeClock, mgr *pool.Manager, fid string, service serviceFunc) *simulator {
	t.Helper()
	return &simulator{
		t:       t,
		clk:     clk,
		mgr:     mgr,
		fid:     fid,
		service: service,
		compAt:  make(map[string]time.Time),
		done:    make(map[string]bool),
	}
}

func (s *simulator) now() time.Time { return s.clk.Now() }

func (s *simulator) snapshot() pool.Snapshot {
	s.t.Helper()
	snap, ok := s.mgr.Snapshot(s.fid)
	if !ok {
		s.t.Fatalf("snapshot for %s not found", s.fid)
	}
	return snap
}

func (s *simulator) stateCounts() map[pool.InstanceState]int {
	counts := make(map[pool.InstanceState]int)
	for _, in := range s.snapshot().Instances {
		counts[in.State]++
	}
	return counts
}

func (s *simulator) submit(id string) pool.Assignment {
	s.t.Helper()
	s.allIDs = append(s.allIDs, id)
	assignment, err := s.mgr.Submit(s.fid, id)
	if err != nil {
		s.t.Fatalf("submit %s: %v", id, err)
	}
	return assignment
}

func (s *simulator) submitBurst(prefix string, n int) []pool.Assignment {
	assignments := make([]pool.Assignment, 0, n)
	for i := 1; i <= n; i++ {
		id := fmt.Sprintf("%s-%03d", prefix, i)
		assignments = append(assignments, s.submit(id))
	}
	return assignments
}

func (s *simulator) scheduleArrival(at time.Time, id string) {
	s.addEvent(at, func() { s.submit(id) })
}

func (s *simulator) addEvent(at time.Time, run func()) {
	s.seq++
	s.events = append(s.events, simEvent{at: at, seq: s.seq, run: run})
}

// jump sets the clock, runs one controller tick and arms completions for
// requests that became running.
func (s *simulator) jump(to time.Time) {
	s.clk.Set(to)
	s.mgr.Tick()
	s.armCompletions()
	s.checkInvariants()
}

func (s *simulator) advance(d time.Duration) {
	s.jump(s.clk.Now().Add(d))
}

func (s *simulator) tick() {
	s.mgr.Tick()
	s.armCompletions()
	s.checkInvariants()
}

// armCompletions schedules deterministic completion events for all running
// requests that do not yet have one.
func (s *simulator) armCompletions() {
	for _, req := range s.mgr.ListRequests(s.fid) {
		if req.State != pool.RequestRunning || s.done[req.ID] {
			continue
		}
		if _, scheduled := s.compAt[req.ID]; scheduled {
			continue
		}
		duration := time.Second
		if s.service != nil {
			duration = s.service(req.ID)
		}
		at := req.StartedAt.Add(duration)
		s.compAt[req.ID] = at
		id := req.ID
		s.addEvent(at, func() {
			if err := s.mgr.Complete(s.fid, id); err != nil {
				s.t.Errorf("complete %s: %v", id, err)
			}
			s.done[id] = true
		})
	}
}

// runUntil drives the discrete-event loop until the clock reaches deadline.
func (s *simulator) runUntil(deadline time.Time) {
	for {
		s.armCompletions()
		s.sortEvents()

		next := deadline
		if len(s.events) > 0 && s.events[0].at.Before(next) {
			next = s.events[0].at
		}
		if deadline2 := s.mgr.NextDeadline(); !deadline2.IsZero() && deadline2.Before(next) {
			next = deadline2
		}
		if next.After(s.clk.Now()) {
			s.clk.Set(next)
		}

		s.mgr.Tick()

		due := 0
		for due < len(s.events) && !s.events[due].at.After(s.clk.Now()) {
			due++
		}
		if due > 0 {
			batch := s.events[:due]
			s.events = s.events[due:]
			for _, ev := range batch {
				ev.run()
			}
		}

		s.checkInvariants()
		if !s.clk.Now().Before(deadline) {
			break
		}
	}
	s.armCompletions()
}

func (s *simulator) runFor(d time.Duration) {
	s.runUntil(s.clk.Now().Add(d))
}

func (s *simulator) sortEvents() {
	sort.SliceStable(s.events, func(i, j int) bool {
		if s.events[i].at.Equal(s.events[j].at) {
			return s.events[i].seq < s.events[j].seq
		}
		return s.events[i].at.Before(s.events[j].at)
	})
}

// checkInvariants verifies the hard quota, per-instance capacity and
// request/load accounting after every simulation step.
func (s *simulator) checkInvariants() {
	s.t.Helper()
	snap := s.snapshot()

	if len(snap.Instances) > snap.Config.MaxInstances {
		s.t.Errorf("quota violation for %s: live instances=%d > MaxInstances=%d",
			s.fid, len(snap.Instances), snap.Config.MaxInstances)
	}
	if len(snap.Instances) > s.maxLive {
		s.maxLive = len(snap.Instances)
	}

	sumLoad := 0
	for _, in := range snap.Instances {
		if in.Load < 0 || in.Load > in.Capacity {
			s.t.Errorf("instance %s load=%d outside [0,%d]", in.ID, in.Load, in.Capacity)
		}
		sumLoad += in.Load
	}

	boundUnfinished := 0
	for _, req := range snap.Requests {
		switch req.State {
		case pool.RequestRunning, pool.RequestStarting:
			boundUnfinished++
			if req.InstanceID == "" {
				s.t.Errorf("request %s in state %s has no instance", req.ID, req.State)
			}
		case pool.RequestQueued:
			if req.InstanceID != "" {
				s.t.Errorf("queued request %s bound to instance %s", req.ID, req.InstanceID)
			}
		}
	}
	if sumLoad != boundUnfinished {
		s.t.Errorf("accounting mismatch for %s: sum(instance loads)=%d but bound unfinished requests=%d",
			s.fid, sumLoad, boundUnfinished)
	}
}

// allCompleted reports whether every submitted request reached Completed.
func (s *simulator) allCompleted() bool {
	snap := s.snapshot()
	if snap.Stats.RequestsCompleted != len(s.allIDs) {
		return false
	}
	for _, req := range snap.Requests {
		if req.State != pool.RequestCompleted {
			return false
		}
	}
	return true
}

func constantService(d time.Duration) serviceFunc {
	return func(string) time.Duration { return d }
}

// indexedService returns a deterministic per-index service duration derived
// from the numeric suffix of ids like "<prefix>-007".
func indexedService(base, step time.Duration, mod int) serviceFunc {
	return func(id string) time.Duration {
		idx := 0
		for i := len(id) - 1; i >= 0 && id[i] >= '0' && id[i] <= '9'; i-- {
			idx = idx*10 + int(id[i]-'0')
		}
		return base + time.Duration(idx%mod)*step
	}
}
