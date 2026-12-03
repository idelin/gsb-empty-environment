package affinitysched

import (
	"container/heap"
	"fmt"
	"sort"
	"time"
)

// Scheduler runs a deterministic, affinity-aware memory-bounded simulation of
// a DAG over a set of worker nodes. A Scheduler is single-use: call Run once.
type Scheduler struct {
	taskSpecs []Task
	nodeSpecs []Node
	config    Config

	tasks        map[string]*taskState
	nodes        map[string]*nodeState
	orderedTasks []*taskState
	orderedNodes []*nodeState
	ready        readyHeap
	running      runningHeap
	seqGen       int
	now          int64
	finished     int
	stats        Stats
}

// NewScheduler validates and constructs a Scheduler. Config zero values are
// replaced with safe defaults.
func NewScheduler(tasks []Task, nodes []Node, config Config) (*Scheduler, error) {
	if config.MaxQueuePerNode <= 0 {
		config.MaxQueuePerNode = 8
	}
	if config.StealQueueThreshold <= 0 {
		config.StealQueueThreshold = 4
	}
	if config.StealLoadGap <= 0 {
		config.StealLoadGap = 2
	}
	if config.MaxRounds <= 0 {
		config.MaxRounds = 1_000_000
	}
	s := &Scheduler{
		taskSpecs: append([]Task(nil), tasks...),
		nodeSpecs: append([]Node(nil), nodes...),
		config:    config,
	}
	if err := s.build(); err != nil {
		return nil, err
	}
	return s, nil
}

// Run executes the simulation and returns aggregate statistics.
func (s *Scheduler) Run() (Stats, error) {
	rounds := 0
	for s.finished < len(s.orderedTasks) {
		if rounds >= s.config.MaxRounds {
			return s.snapshotStats(), fmt.Errorf("affinitysched: exceeded MaxRounds %d (possible liveness bug)", s.config.MaxRounds)
		}
		rounds++

		s.schedulePass()

		if len(s.running) == 0 {
			if s.finished == len(s.orderedTasks) {
				break
			}
			// No in-flight work and a normal pass placed nothing: force any
			// soft-affinity window to expire, then spill until progress is
			// possible. This is the liveness guarantee.
			if !s.forceExpireWaits() {
				if !s.spillOne() {
					return s.snapshotStats(), fmt.Errorf("affinitysched: deadlock: %d ready/queued tasks fit on no node", s.ready.Len()+s.queuedCount())
				}
				continue
			}
			continue
		}
		s.advance()
	}
	s.stats.Makespan = time.Duration(s.now)
	return s.snapshotStats(), nil
}

// Stats returns a copy of the current statistics without ending the run.
func (s *Scheduler) Stats() Stats {
	return s.snapshotStats()
}

func (s *Scheduler) snapshotStats() Stats {
	out := s.stats
	out.MaxResident = make(map[string]int64, len(s.stats.MaxResident))
	for k, v := range s.stats.MaxResident {
		out.MaxResident[k] = v
	}
	out.NodeTaskStarts = make(map[string]int, len(s.stats.NodeTaskStarts))
	for k, v := range s.stats.NodeTaskStarts {
		out.NodeTaskStarts[k] = v
	}
	return out
}

func (s *Scheduler) queuedCount() int {
	total := 0
	for _, n := range s.orderedNodes {
		total += len(n.queue)
	}
	return total
}

func (s *Scheduler) emit(e Event) {
	if s.config.OnEvent != nil {
		s.config.OnEvent(e)
	}
}

func (s *Scheduler) markReady(t *taskState) {
	t.status = stReady
	t.readyAt = s.now
	t.seq = s.seqGen
	s.seqGen++
	heap.Push(&s.ready, t)
}

func (s *Scheduler) removeReady(t *taskState) {
	if t.status == stReady && t.heapIdx >= 0 {
		heap.Remove(&s.ready, t.heapIdx)
	}
}

func (s *Scheduler) freeNode(n *nodeState) bool {
	return n.running == nil
}

func (s *Scheduler) pressured(n *nodeState) bool {
	return n.resident >= n.high
}

// candidateOrder ranks all nodes for placement of t: expected transfer cost
// first, then current residency, then node ID for deterministic ties.
func (s *Scheduler) candidateOrder(t *taskState) []*nodeState {
	cands := make([]*nodeState, 0, len(s.orderedNodes))
	for _, n := range s.orderedNodes {
		if s.structurallyEligible(t, n) {
			cands = append(cands, n)
		}
	}
	sort.SliceStable(cands, func(i, j int) bool {
		ci, cj := s.transferCost(t, cands[i]), s.transferCost(t, cands[j])
		if ci != cj {
			return ci < cj
		}
		if cands[i].resident != cands[j].resident {
			return cands[i].resident < cands[j].resident
		}
		return cands[i].spec.ID < cands[j].spec.ID
	})
	return cands
}
