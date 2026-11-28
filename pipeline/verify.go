package pipeline

import "fmt"

type tag struct {
	micro, gchunk int
}

// VerifyCausalOrder statically verifies the strict causal dependencies of a
// schedule without running it:
//
//  1. Per-rank structure: every FWD(mb, v) on a non-source chunk is preceded
//     by its RECV_FWD; every SEND_FWD follows its FWD; every BWD on a
//     non-last chunk is preceded by its RECV_BWD; every SEND_BWD follows its
//     BWD; each (mb, v) is computed exactly once.
//  2. Channel pairing: for every ordered rank pair and direction, the send
//     tag sequence equals the receive tag sequence, so no P2P mis-pairing or
//     cyclic wait can occur.
//  3. Global causal order: a lockstep Lamport-clock sweep over the matched
//     send/recv edges proves that for every microbatch the forwards of the
//     P*V global chunks happen in strictly increasing chunk order (including
//     the rank P-1 -> 0 wrap hop into the next virtual chunk) and the
//     backwards in strictly decreasing chunk order.
func VerifyCausalOrder(s *Schedule) error {
	P, V, M := s.Config.P, s.Config.V, s.Config.M
	totalChunks := P * V

	sends := map[chanKey][]tag{}
	recvs := map[chanKey][]tag{}

	// Pass 1: per-rank structural checks and channel tag collection.
	for r := 0; r < P; r++ {
		type mv = [2]int
		seenRecvF, seenF := map[mv]bool{}, map[mv]bool{}
		seenRecvB, seenB := map[mv]bool{}, map[mv]bool{}
		for pc, in := range s.Ranks[r] {
			key := mv{in.Micro, in.Chunk}
			c := s.GlobalChunk(r, in.Chunk)
			if in.Micro < 0 || in.Micro >= M || in.Chunk < 0 || in.Chunk >= V {
				return fmt.Errorf("pipeline: rank %d pc=%d: %s out of range", r, pc, in)
			}
			if P == 1 && in.Op != OpFwd && in.Op != OpBwd {
				return fmt.Errorf("pipeline: rank %d pc=%d: comm op %s with a single rank", r, pc, in)
			}
			switch in.Op {
			case OpRecvFwd:
				if c == 0 {
					return fmt.Errorf("pipeline: rank %d pc=%d: source chunk must not RECV_FWD", r, pc)
				}
				if in.Peer != (r-1+P)%P {
					return fmt.Errorf("pipeline: rank %d pc=%d: RECV_FWD from wrong peer %d", r, pc, in.Peer)
				}
				seenRecvF[key] = true
				recvs[chanKey{in.Peer, r, dirFwd}] = append(recvs[chanKey{in.Peer, r, dirFwd}], tag{in.Micro, c - 1})
			case OpFwd:
				if seenF[key] {
					return fmt.Errorf("pipeline: rank %d pc=%d: duplicate FWD(mb=%d, v=%d)", r, pc, in.Micro, in.Chunk)
				}
				if P > 1 && c > 0 && !seenRecvF[key] {
					return fmt.Errorf("pipeline: rank %d pc=%d: FWD(mb=%d, v=%d) before its RECV_FWD", r, pc, in.Micro, in.Chunk)
				}
				seenF[key] = true
			case OpSendFwd:
				if c == totalChunks-1 {
					return fmt.Errorf("pipeline: rank %d pc=%d: last chunk must not SEND_FWD", r, pc)
				}
				if !seenF[key] {
					return fmt.Errorf("pipeline: rank %d pc=%d: SEND_FWD(mb=%d, v=%d) before its FWD", r, pc, in.Micro, in.Chunk)
				}
				if in.Peer != (r+1)%P {
					return fmt.Errorf("pipeline: rank %d pc=%d: SEND_FWD to wrong peer %d", r, pc, in.Peer)
				}
				sends[chanKey{r, in.Peer, dirFwd}] = append(sends[chanKey{r, in.Peer, dirFwd}], tag{in.Micro, c})
			case OpRecvBwd:
				if c == totalChunks-1 {
					return fmt.Errorf("pipeline: rank %d pc=%d: last chunk must not RECV_BWD", r, pc)
				}
				if in.Peer != (r+1)%P {
					return fmt.Errorf("pipeline: rank %d pc=%d: RECV_BWD from wrong peer %d", r, pc, in.Peer)
				}
				seenRecvB[key] = true
				recvs[chanKey{in.Peer, r, dirBwd}] = append(recvs[chanKey{in.Peer, r, dirBwd}], tag{in.Micro, c + 1})
			case OpBwd:
				if seenB[key] {
					return fmt.Errorf("pipeline: rank %d pc=%d: duplicate BWD(mb=%d, v=%d)", r, pc, in.Micro, in.Chunk)
				}
				if P > 1 && c < totalChunks-1 && !seenRecvB[key] {
					return fmt.Errorf("pipeline: rank %d pc=%d: BWD(mb=%d, v=%d) before its RECV_BWD", r, pc, in.Micro, in.Chunk)
				}
				seenB[key] = true
			case OpSendBwd:
				if c == 0 {
					return fmt.Errorf("pipeline: rank %d pc=%d: source chunk must not SEND_BWD", r, pc)
				}
				if !seenB[key] {
					return fmt.Errorf("pipeline: rank %d pc=%d: SEND_BWD(mb=%d, v=%d) before its BWD", r, pc, in.Micro, in.Chunk)
				}
				if in.Peer != (r-1+P)%P {
					return fmt.Errorf("pipeline: rank %d pc=%d: SEND_BWD to wrong peer %d", r, pc, in.Peer)
				}
				sends[chanKey{r, in.Peer, dirBwd}] = append(sends[chanKey{r, in.Peer, dirBwd}], tag{in.Micro, c})
			default:
				return fmt.Errorf("pipeline: rank %d pc=%d: unknown op %d", r, pc, in.Op)
			}
		}
		if len(seenF) != M*V || len(seenB) != M*V {
			return fmt.Errorf("pipeline: rank %d executes %d fwd / %d bwd chunks, want %d each",
				r, len(seenF), len(seenB), M*V)
		}
	}

	// Pass 2: channel pairing — send and receive tag sequences must match.
	for k, ss := range sends {
		rs := recvs[k]
		if len(ss) != len(rs) {
			return fmt.Errorf("pipeline: channel rank %d -> %d dir %d: %d sends vs %d recvs",
				k.from, k.to, k.dir, len(ss), len(rs))
		}
		for i := range ss {
			if ss[i] != rs[i] {
				return fmt.Errorf("pipeline: channel rank %d -> %d dir %d: message %d is (mb=%d, chunk=%d) but peer expects (mb=%d, chunk=%d)",
					k.from, k.to, k.dir, i, ss[i].micro, ss[i].gchunk, rs[i].micro, rs[i].gchunk)
			}
		}
	}
	for k := range recvs {
		if _, ok := sends[k]; !ok {
			return fmt.Errorf("pipeline: channel rank %d -> %d dir %d: receives without any send",
				k.from, k.to, k.dir)
		}
	}

	// Pass 3: lockstep Lamport sweep. A receive consumes the head of its
	// channel queue; if no send has been processed yet the rank waits. No
	// progress in a full sweep means the schedule cannot be causally
	// executed (a cyclic wait).
	tsFwd := make([][]int, M)
	tsBwd := make([][]int, M)
	for m := range M {
		tsFwd[m] = make([]int, totalChunks)
		tsBwd[m] = make([]int, totalChunks)
	}
	pc := make([]int, P)
	clock := make([]int, P)
	queues := map[chanKey][]int{}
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
				c := s.GlobalChunk(r, in.Chunk)
				clock[r]++
				switch in.Op {
				case OpFwd:
					tsFwd[in.Micro][c] = clock[r]
				case OpBwd:
					tsBwd[in.Micro][c] = clock[r]
				case OpSendFwd, OpSendBwd:
					dir := dirFwd
					if in.Op == OpSendBwd {
						dir = dirBwd
					}
					k := chanKey{r, in.Peer, dir}
					queues[k] = append(queues[k], clock[r])
				case OpRecvFwd, OpRecvBwd:
					dir := dirFwd
					if in.Op == OpRecvBwd {
						dir = dirBwd
					}
					k := chanKey{in.Peer, r, dir}
					q := queues[k]
					if len(q) == 0 {
						clock[r]--
						goto nextRank
					}
					if q[0] >= clock[r] {
						clock[r] = q[0] + 1
					}
					queues[k] = q[1:]
				}
				pc[r]++
				progress = true
			}
		nextRank:
		}
		if !progress && !done() {
			return fmt.Errorf("pipeline: causal sweep stuck; schedule contains a cyclic wait")
		}
	}

	// Global causal order per microbatch: forwards strictly increasing along
	// the chunk ring, backwards strictly decreasing.
	for m := 0; m < M; m++ {
		for c := 0; c+1 < totalChunks; c++ {
			if tsFwd[m][c] >= tsFwd[m][c+1] {
				return fmt.Errorf("pipeline: mb=%d forward of chunk %d not before chunk %d", m, c, c+1)
			}
			if tsBwd[m][c+1] >= tsBwd[m][c] {
				return fmt.Errorf("pipeline: mb=%d backward of chunk %d not before chunk %d", m, c+1, c)
			}
		}
	}
	return nil
}

// RankStats aggregates per-rank schedule metrics.
type RankStats struct {
	Warmup, Steady, Cooldown int
	PeakInFlight             int
	PeakActMem               float64
	Busy                     float64
	BubbleFrac               float64
}

// Report summarizes an analyzed schedule.
type Report struct {
	Makespan   float64
	BubbleFrac float64 // worst-rank bubble fraction
	Ranks      []RankStats
	Sim        *SimResult
}

// Analyze runs the discrete-event simulation, derives the per-rank peak
// in-flight activations analytically from the instruction order (which is
// timing-independent), and cross-checks both against each other and against
// the theoretical warmup/peak formulas.
func Analyze(s *Schedule) (*Report, error) {
	sim, err := Simulate(s)
	if err != nil {
		return nil, err
	}
	rep := &Report{Makespan: sim.Makespan, Sim: sim, Ranks: make([]RankStats, s.Config.P)}
	for r := 0; r < s.Config.P; r++ {
		// Analytic peak from the FWD/BWD order alone.
		inflight, peak := 0, 0
		mem, peakMem := 0.0, 0.0
		for _, in := range s.Ranks[r] {
			switch in.Op {
			case OpFwd:
				inflight++
				mem += s.Config.ActMem[in.Chunk]
				peak = max(peak, inflight)
				peakMem = max(peakMem, mem)
			case OpBwd:
				inflight--
				mem -= s.Config.ActMem[in.Chunk]
			}
		}
		if peak != sim.PeakInFlight[r] {
			return nil, fmt.Errorf("pipeline: rank %d analytic peak %d != simulated %d", r, peak, sim.PeakInFlight[r])
		}
		if peakMem != sim.PeakActMem[r] {
			return nil, fmt.Errorf("pipeline: rank %d analytic peak mem %g != simulated %g", r, peakMem, sim.PeakActMem[r])
		}
		if s.Config.M%s.Config.P == 0 {
			if want := TheoreticalPeakInFlight(s.Config.P, s.Config.V, s.Config.M, r); peak != want {
				return nil, fmt.Errorf("pipeline: rank %d peak in-flight %d != theoretical %d", r, peak, want)
			}
		}
		rep.Ranks[r] = RankStats{
			Warmup:       s.Warmup[r],
			Steady:       s.Steady[r],
			Cooldown:     s.Cooldown[r],
			PeakInFlight: peak,
			PeakActMem:   peakMem,
			Busy:         sim.Busy[r],
			BubbleFrac:   sim.BubbleFrac[r],
		}
		if sim.BubbleFrac[r] > rep.BubbleFrac {
			rep.BubbleFrac = sim.BubbleFrac[r]
		}
	}
	return rep, nil
}

// CompareBubble generates and analyzes the interleaved schedule for cfg and
// the equivalent non-interleaved 1F1B baseline (V=1 with per-chunk costs and
// activation memory aggregated so the total model is identical), returning
// both worst-rank bubble fractions.
func CompareBubble(cfg Config) (interleaved, baseline float64, err error) {
	c, err := cfg.normalized()
	if err != nil {
		return 0, 0, err
	}
	rep, err := Analyze(mustGenerate(c))
	if err != nil {
		return 0, 0, err
	}
	sum := func(s []float64) float64 {
		t := 0.0
		for _, v := range s {
			t += v
		}
		return t
	}
	base := c
	base.V = 1
	base.FwdTime = []float64{sum(c.FwdTime)}
	base.BwdTime = []float64{sum(c.BwdTime)}
	base.ActMem = []float64{sum(c.ActMem)}
	baseRep, err := Analyze(mustGenerate(base))
	if err != nil {
		return 0, 0, err
	}
	return rep.BubbleFrac, baseRep.BubbleFrac, nil
}

func mustGenerate(c Config) *Schedule {
	s, err := Generate(c)
	if err != nil {
		panic(err)
	}
	return s
}
