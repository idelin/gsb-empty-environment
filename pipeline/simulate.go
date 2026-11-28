package pipeline

import (
	"fmt"
	"strings"
)

// direction of a point-to-point channel.
const (
	dirFwd = 0
	dirBwd = 1
)

type chanKey struct {
	from, to, dir int
}

type message struct {
	micro, gchunk int
	avail         float64
}

// SimResult reports the outcome of a discrete-event execution of a schedule.
type SimResult struct {
	Makespan     float64   // end-to-end duration: max per-rank finish time
	RankFinish   []float64 // per-rank completion time
	Busy         []float64 // per-rank pure compute time (no bubbles, no comm wait)
	BubbleFrac   []float64 // per-rank (Makespan-Busy)/Makespan
	PeakInFlight []int     // per-rank max concurrent resident microbatch activations
	PeakActMem   []float64 // per-rank max concurrent resident activation memory
	FwdCount     []int     // per-rank executed forward ops (must equal M*V)
	BwdCount     []int     // per-rank executed backward ops (must equal M*V)
}

// DeadlockError is returned when the executor reaches a global state in which
// every unfinished rank is blocked on a receive whose matching send can never
// be issued.
type DeadlockError struct {
	Blocked []BlockedRank
}

// BlockedRank describes one rank stuck at a receive instruction.
type BlockedRank struct {
	Rank int
	PC   int
	Inst Inst
}

func (e *DeadlockError) Error() string {
	var sb strings.Builder
	sb.WriteString("pipeline: deadlock:")
	for _, b := range e.Blocked {
		fmt.Fprintf(&sb, " rank %d stuck at pc=%d on %s;", b.Rank, b.PC, b.Inst)
	}
	return sb.String()
}

// Simulate executes s on a discrete-event multi-rank executor.
//
// Every rank runs its instruction stream in order. FWD/BWD occupy the rank
// for the configured chunk compute time. Sends are non-blocking: the message
// becomes visible to the peer CommTime after issue. Receives block the rank
// until the matching message (same microbatch, same global chunk, FIFO per
// directed channel) is available. If a full sweep over all ranks makes no
// progress, the schedule deadlocks and a *DeadlockError is returned.
func Simulate(s *Schedule) (*SimResult, error) {
	P := s.Config.P
	pc := make([]int, P)
	free := make([]float64, P)
	inflight := make([]int, P)
	inflightMem := make([]float64, P)
	queues := map[chanKey][]message{}

	res := &SimResult{
		RankFinish:   make([]float64, P),
		Busy:         make([]float64, P),
		BubbleFrac:   make([]float64, P),
		PeakInFlight: make([]int, P),
		PeakActMem:   make([]float64, P),
		FwdCount:     make([]int, P),
		BwdCount:     make([]int, P),
	}

	done := func() bool {
		for r := 0; r < P; r++ {
			if pc[r] < len(s.Ranks[r]) {
				return false
			}
		}
		return true
	}

	for !done() {
		progress := false
		for r := 0; r < P; r++ {
			for pc[r] < len(s.Ranks[r]) {
				in := s.Ranks[r][pc[r]]
				switch in.Op {
				case OpFwd:
					free[r] += s.Config.FwdTime[in.Chunk]
					res.Busy[r] += s.Config.FwdTime[in.Chunk]
					inflight[r]++
					inflightMem[r] += s.Config.ActMem[in.Chunk]
					if inflight[r] > res.PeakInFlight[r] {
						res.PeakInFlight[r] = inflight[r]
					}
					if inflightMem[r] > res.PeakActMem[r] {
						res.PeakActMem[r] = inflightMem[r]
					}
					res.FwdCount[r]++
				case OpBwd:
					free[r] += s.Config.BwdTime[in.Chunk]
					res.Busy[r] += s.Config.BwdTime[in.Chunk]
					inflight[r]--
					inflightMem[r] -= s.Config.ActMem[in.Chunk]
					res.BwdCount[r]++
				case OpSendFwd, OpSendBwd:
					dir := dirFwd
					if in.Op == OpSendBwd {
						dir = dirBwd
					}
					key := chanKey{from: r, to: in.Peer, dir: dir}
					queues[key] = append(queues[key], message{
						micro:  in.Micro,
						gchunk: s.GlobalChunk(r, in.Chunk),
						avail:  free[r] + s.Config.CommTime,
					})
				case OpRecvFwd, OpRecvBwd:
					dir := dirFwd
					if in.Op == OpRecvBwd {
						dir = dirBwd
					}
					key := chanKey{from: in.Peer, to: r, dir: dir}
					q := queues[key]
					if len(q) == 0 {
						goto nextRank // blocked: matching send not issued yet
					}
					msg := q[0]
					queues[key] = q[1:]
					c := s.GlobalChunk(r, in.Chunk)
					want := c - 1
					if dir == dirBwd {
						want = c + 1
					}
					if msg.micro != in.Micro || msg.gchunk != want {
						return nil, fmt.Errorf("pipeline: rank %d %s(mb=%d, v=%d) got mismatched message (mb=%d, chunk=%d), want chunk %d",
							r, in.Op, in.Micro, in.Chunk, msg.micro, msg.gchunk, want)
					}
					if msg.avail > free[r] {
						free[r] = msg.avail
					}
				default:
					return nil, fmt.Errorf("pipeline: rank %d pc=%d: unknown op %d", r, pc[r], in.Op)
				}
				pc[r]++
				progress = true
			}
		nextRank:
		}
		if !progress && !done() {
			err := &DeadlockError{}
			for r := 0; r < P; r++ {
				if pc[r] < len(s.Ranks[r]) {
					err.Blocked = append(err.Blocked, BlockedRank{Rank: r, PC: pc[r], Inst: s.Ranks[r][pc[r]]})
				}
			}
			return nil, err
		}
	}

	for r := 0; r < P; r++ {
		res.RankFinish[r] = free[r]
		if free[r] > res.Makespan {
			res.Makespan = free[r]
		}
	}
	for r := 0; r < P; r++ {
		if res.Makespan > 0 {
			res.BubbleFrac[r] = (res.Makespan - res.Busy[r]) / res.Makespan
		}
	}
	return res, nil
}
