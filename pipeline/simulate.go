package pipeline

import (
	"fmt"
	"strings"
	"sync"
	"sync/atomic"
	"time"
)

// SimOptions configures a simulation run.
type SimOptions struct {
	ForwardCost  int           // logical time units of one forward step
	BackwardCost int           // logical time units of one backward step
	Timeout      time.Duration // wall-clock budget before declaring deadlock
}

// DefaultSimOptions uses the standard 1:2 forward/backward cost model.
func DefaultSimOptions() SimOptions {
	return SimOptions{ForwardCost: 1, BackwardCost: 2, Timeout: 10 * time.Second}
}

func (o SimOptions) normalized() SimOptions {
	if o.ForwardCost <= 0 {
		o.ForwardCost = 1
	}
	if o.BackwardCost <= 0 {
		o.BackwardCost = 2
	}
	if o.Timeout <= 0 {
		o.Timeout = 10 * time.Second
	}
	return o
}

// Event records one executed compute step in logical time.
type Event struct {
	Rank       int
	Chunk      int // global chunk id in [0, P*V)
	Microbatch int
	Backward   bool
	Start      int
	End        int
}

// RankResult summarizes one rank after a successful simulation.
type RankResult struct {
	Rank             int
	BusyTime         int   // total compute time, M*V*(ForwardCost+BackwardCost)
	FinishTime       int   // logical clock when the rank executed its last op
	PeakInflight     int   // max simultaneously unreleased forward activations
	ForwardPerChunk  []int // forward count per local virtual chunk, each == M
	BackwardPerChunk []int // gradient accumulations per local virtual chunk, each == M
}

// Result summarizes a successful simulation.
type Result struct {
	Schedule *Schedule
	Makespan int // logical time when the last rank finished
	// BubbleRate is the idle fraction of total capacity,
	// (P*Makespan - sum(BusyTime)) / (P*Makespan).
	BubbleRate float64
	// BubbleOverhead is (Makespan-BusyTime)/BusyTime; it scales as 1/V and
	// corresponds to the theoretical (P-1)/(V*M) bubble up to the
	// forward/backward cost ratio.
	BubbleOverhead float64
	Ranks          []RankResult
	Events         []Event
	MessagesSent   int
	MessagesRecv   int
}

// msgKey uniquely identifies one point-to-point message: the gradient or
// activation produced by global chunk Chunk for one microbatch.
type msgKey struct {
	backward bool
	chunk    int
	mb       int
}

type msg struct {
	chunk   int
	mb      int
	arrival int // logical time at which the message becomes visible
}

type mailboxes struct {
	mu    sync.Mutex
	chans map[msgKey]chan msg
}

func newMailboxes() *mailboxes { return &mailboxes{chans: make(map[msgKey]chan msg)} }

// get returns the capacity-1 rendezvous slot for a key. Each key has
// exactly one sender and one receiver, so sends never block.
func (mb *mailboxes) get(k msgKey) chan msg {
	mb.mu.Lock()
	defer mb.mu.Unlock()
	ch, ok := mb.chans[k]
	if !ok {
		ch = make(chan msg, 1)
		mb.chans[k] = ch
	}
	return ch
}

type rankState struct {
	sched       *RankSchedule
	clock       int
	inflight    int
	peak        int
	fwdPerChunk []int
	bwdPerChunk []int
	curOp       int32 // index of the op currently executing (for diagnostics)
	err         error
}

// Simulate executes the schedule concurrently (one goroutine per rank)
// and verifies the run:
//
//   - every microbatch's forwards execute in global chunk order
//     0 -> P*V-1 and its backwards in order P*V-1 -> 0;
//   - no deadlock: all ranks finish within the timeout, otherwise an
//     error describing each stalled rank's pending op is returned;
//   - no message mismatch: every recv consumes exactly the message its
//     peer sent for that (chunk, microbatch);
//   - no activation leak: in-flight activations return to zero and never
//     exceed PeakInflightBound;
//   - every virtual chunk accumulates exactly M gradients.
func Simulate(s *Schedule, opts SimOptions) (*Result, error) {
	opts = opts.normalized()
	total := s.TotalSteps()
	boxes := newMailboxes()

	var eventsMu sync.Mutex
	var events []Event
	var sent, recvd int64

	states := make([]*rankState, s.P)
	var wg sync.WaitGroup
	for r := 0; r < s.P; r++ {
		st := &rankState{
			sched:       &s.Ranks[r],
			fwdPerChunk: make([]int, s.V),
			bwdPerChunk: make([]int, s.V),
		}
		states[r] = st
		wg.Add(1)
		go func() {
			defer wg.Done()
			st.run(s, boxes, opts, &eventsMu, &events, &sent, &recvd)
		}()
	}

	done := make(chan struct{})
	go func() { wg.Wait(); close(done) }()

	select {
	case <-done:
	case <-time.After(opts.Timeout):
		return nil, fmt.Errorf("pipeline: deadlock detected after %s:\n%s",
			opts.Timeout, stalledReport(states))
	}

	for _, st := range states {
		if st.err != nil {
			return nil, st.err
		}
	}

	res := &Result{Schedule: s, Ranks: make([]RankResult, s.P), Events: events,
		MessagesSent: int(sent), MessagesRecv: int(recvd)}
	for r, st := range states {
		res.Ranks[r] = RankResult{
			Rank:             r,
			BusyTime:         total * (opts.ForwardCost + opts.BackwardCost),
			FinishTime:       st.clock,
			PeakInflight:     st.peak,
			ForwardPerChunk:  st.fwdPerChunk,
			BackwardPerChunk: st.bwdPerChunk,
		}
		if st.clock > res.Makespan {
			res.Makespan = st.clock
		}
	}
	if err := res.verify(s); err != nil {
		return nil, err
	}
	busy := res.Ranks[0].BusyTime
	res.BubbleRate = float64(s.P*res.Makespan-s.P*busy) / float64(s.P*res.Makespan)
	res.BubbleOverhead = float64(res.Makespan-busy) / float64(busy)
	return res, nil
}

func stalledReport(states []*rankState) string {
	var b strings.Builder
	for _, st := range states {
		cur := int(atomic.LoadInt32(&st.curOp))
		if cur < len(st.sched.Ops) {
			fmt.Fprintf(&b, "  rank %d stalled at op %d/%d: %s\n",
				st.sched.Rank, cur, len(st.sched.Ops), st.sched.Ops[cur])
		}
	}
	return b.String()
}

func (st *rankState) run(s *Schedule, boxes *mailboxes, opts SimOptions,
	eventsMu *sync.Mutex, events *[]Event, sent, recvd *int64) {
	ops := st.sched.Ops
	record := func(op Op, backward bool, start, end int) {
		eventsMu.Lock()
		*events = append(*events, Event{
			Rank: st.sched.Rank, Chunk: op.Chunk, Microbatch: op.Microbatch,
			Backward: backward, Start: start, End: end,
		})
		eventsMu.Unlock()
	}
	for i, op := range ops {
		atomic.StoreInt32(&st.curOp, int32(i))
		switch op.Kind {
		case OpRecvFwd:
			m := <-boxes.get(msgKey{backward: false, chunk: op.Chunk - 1, mb: op.Microbatch})
			atomic.AddInt64(recvd, 1)
			if m.chunk != op.Chunk-1 || m.mb != op.Microbatch {
				st.err = fmt.Errorf("pipeline: rank %d fwd recv mismatch: got (c=%d,m=%d), want producer of (c=%d,m=%d)",
					st.sched.Rank, m.chunk, m.mb, op.Chunk, op.Microbatch)
				return
			}
			if m.arrival > st.clock {
				st.clock = m.arrival
			}
		case OpFwd:
			start := st.clock
			st.clock += opts.ForwardCost
			st.inflight++
			if st.inflight > st.peak {
				st.peak = st.inflight
			}
			st.fwdPerChunk[op.Chunk/s.P]++
			record(op, false, start, st.clock)
		case OpSendFwd:
			boxes.get(msgKey{backward: false, chunk: op.Chunk, mb: op.Microbatch}) <- msg{
				chunk: op.Chunk, mb: op.Microbatch, arrival: st.clock}
			atomic.AddInt64(sent, 1)
		case OpRecvBwd:
			m := <-boxes.get(msgKey{backward: true, chunk: op.Chunk + 1, mb: op.Microbatch})
			atomic.AddInt64(recvd, 1)
			if m.chunk != op.Chunk+1 || m.mb != op.Microbatch {
				st.err = fmt.Errorf("pipeline: rank %d bwd recv mismatch: got (c=%d,m=%d), want producer of (c=%d,m=%d)",
					st.sched.Rank, m.chunk, m.mb, op.Chunk, op.Microbatch)
				return
			}
			if m.arrival > st.clock {
				st.clock = m.arrival
			}
		case OpBwd:
			if st.inflight <= 0 {
				st.err = fmt.Errorf("pipeline: rank %d backward of (c=%d,m=%d) without a live activation",
					st.sched.Rank, op.Chunk, op.Microbatch)
				return
			}
			start := st.clock
			st.clock += opts.BackwardCost
			st.inflight--
			st.bwdPerChunk[op.Chunk/s.P]++
			record(op, true, start, st.clock)
		case OpSendBwd:
			boxes.get(msgKey{backward: true, chunk: op.Chunk, mb: op.Microbatch}) <- msg{
				chunk: op.Chunk, mb: op.Microbatch, arrival: st.clock}
			atomic.AddInt64(sent, 1)
		}
	}
	atomic.StoreInt32(&st.curOp, int32(len(ops)))
}

// verify checks global correctness properties after all ranks finished.
func (res *Result) verify(s *Schedule) error {
	type evKey struct {
		mb    int
		chunk int
	}
	fwd := make(map[evKey]Event)
	bwd := make(map[evKey]Event)
	for _, e := range res.Events {
		k := evKey{e.Microbatch, e.Chunk}
		table := fwd
		if e.Backward {
			table = bwd
		}
		if _, dup := table[k]; dup {
			return fmt.Errorf("pipeline: duplicate %s event for (c=%d,m=%d)",
				dirName(e.Backward), e.Chunk, e.Microbatch)
		}
		table[k] = e
	}
	chunks := s.TotalChunks()
	for m := 0; m < s.M; m++ {
		for c := 0; c < chunks; c++ {
			fe, ok := fwd[evKey{m, c}]
			if !ok {
				return fmt.Errorf("pipeline: missing forward of (c=%d,m=%d)", c, m)
			}
			if c > 0 && fe.Start < fwd[evKey{m, c - 1}].End {
				return fmt.Errorf("pipeline: forward order violated for m=%d: chunk %d [%d,%d) before chunk %d finished at %d",
					m, c, fe.Start, fe.End, c-1, fwd[evKey{m, c - 1}].End)
			}
			be, ok := bwd[evKey{m, c}]
			if !ok {
				return fmt.Errorf("pipeline: missing backward of (c=%d,m=%d)", c, m)
			}
			if c < chunks-1 && be.Start < bwd[evKey{m, c + 1}].End {
				return fmt.Errorf("pipeline: backward order violated for m=%d: chunk %d [%d,%d) before chunk %d finished at %d",
					m, c, be.Start, be.End, c+1, bwd[evKey{m, c + 1}].End)
			}
		}
	}
	if res.MessagesSent != res.MessagesRecv {
		return fmt.Errorf("pipeline: message mismatch: %d sent, %d received",
			res.MessagesSent, res.MessagesRecv)
	}
	for r := range res.Ranks {
		rr := &res.Ranks[r]
		bound := s.PeakInflightBound(r)
		if rr.PeakInflight > bound {
			return fmt.Errorf("pipeline: rank %d peak in-flight activations %d exceed bound %d",
				r, rr.PeakInflight, bound)
		}
		for v := 0; v < s.V; v++ {
			if rr.ForwardPerChunk[v] != s.M {
				return fmt.Errorf("pipeline: rank %d chunk %d executed %d forwards, want %d",
					r, v, rr.ForwardPerChunk[v], s.M)
			}
			if rr.BackwardPerChunk[v] != s.M {
				return fmt.Errorf("pipeline: rank %d chunk %d accumulated %d gradients, want %d",
					r, v, rr.BackwardPerChunk[v], s.M)
			}
		}
	}
	return nil
}

func dirName(backward bool) string {
	if backward {
		return "backward"
	}
	return "forward"
}
