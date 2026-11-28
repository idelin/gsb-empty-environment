// Package pipeline generates and verifies Megatron-LM style interleaved 1F1B
// pipeline-parallel schedules.
//
// Given P physical pipeline stages (ranks 0..P-1), V virtual model chunks per
// rank and M microbatches, Generate produces a complete ordered instruction
// stream per rank (FWD/BWD compute plus SEND_FWD/RECV_FWD/SEND_BWD/RECV_BWD
// point-to-point communication). Simulate executes the schedule on a
// discrete-event multi-rank executor and proves deadlock freedom, while
// VerifyCausalOrder checks the strict causal dependencies of every
// (microbatch, chunk) forward/backward across the logical ring, including the
// wrap-around hop from rank P-1 back to rank 0 between virtual chunks.
package pipeline

import "fmt"

// Op identifies the kind of a scheduled instruction.
type Op int

const (
	OpFwd     Op = iota // FWD(mb, v): forward compute of one microbatch-chunk
	OpBwd               // BWD(mb, v): backward compute of one microbatch-chunk
	OpSendFwd           // SEND_FWD: async send of a forward activation to Peer
	OpRecvFwd           // RECV_FWD: blocking receive of a forward activation from Peer
	OpSendBwd           // SEND_BWD: async send of a backward gradient to Peer
	OpRecvBwd           // RECV_BWD: blocking receive of a backward gradient from Peer
)

func (o Op) String() string {
	switch o {
	case OpFwd:
		return "FWD"
	case OpBwd:
		return "BWD"
	case OpSendFwd:
		return "SEND_FWD"
	case OpRecvFwd:
		return "RECV_FWD"
	case OpSendBwd:
		return "SEND_BWD"
	case OpRecvBwd:
		return "RECV_BWD"
	}
	return "?"
}

// Inst is one scheduled instruction on a physical rank.
type Inst struct {
	Op    Op
	Micro int // microbatch id in [0, M)
	Chunk int // local virtual chunk index v in [0, V)
	Peer  int // communication peer rank for SEND/RECV ops, -1 for compute
}

func (in Inst) String() string {
	if in.Op == OpFwd || in.Op == OpBwd {
		return fmt.Sprintf("%s(mb=%d, v=%d)", in.Op, in.Micro, in.Chunk)
	}
	return fmt.Sprintf("%s(mb=%d, v=%d, peer=%d)", in.Op, in.Micro, in.Chunk, in.Peer)
}

// Config describes the interleaved pipeline and the cost model.
type Config struct {
	P int // physical pipeline stages (ranks)
	V int // virtual model chunks per rank
	M int // microbatches

	// FwdTime/BwdTime give the per-chunk compute cost of virtual chunk v;
	// ActMem gives the resident activation memory of one in-flight
	// microbatch on chunk v. A nil slice defaults every entry to 1.
	FwdTime []float64
	BwdTime []float64
	ActMem  []float64

	// CommTime is the per-hop point-to-point latency of one SEND/RECV pair.
	// Sends are non-blocking (asynchronous overlap); a message becomes
	// visible to the peer CommTime after the send is issued.
	CommTime float64
}

func ones(n int) []float64 {
	s := make([]float64, n)
	for i := range s {
		s[i] = 1
	}
	return s
}

func (c Config) normalized() (Config, error) {
	if c.P < 1 || c.V < 1 || c.M < 1 {
		return c, fmt.Errorf("pipeline: invalid geometry P=%d V=%d M=%d", c.P, c.V, c.M)
	}
	fix := func(s []float64, name string) ([]float64, error) {
		if s == nil {
			return ones(c.V), nil
		}
		if len(s) != c.V {
			return nil, fmt.Errorf("pipeline: %s has %d entries, want V=%d", name, len(s), c.V)
		}
		for i, v := range s {
			if v < 0 {
				return nil, fmt.Errorf("pipeline: %s[%d]=%g is negative", name, i, v)
			}
		}
		return append([]float64(nil), s...), nil
	}
	var err error
	if c.FwdTime, err = fix(c.FwdTime, "FwdTime"); err != nil {
		return c, err
	}
	if c.BwdTime, err = fix(c.BwdTime, "BwdTime"); err != nil {
		return c, err
	}
	if c.ActMem, err = fix(c.ActMem, "ActMem"); err != nil {
		return c, err
	}
	if c.CommTime < 0 {
		return c, fmt.Errorf("pipeline: negative CommTime %g", c.CommTime)
	}
	return c, nil
}

// Schedule is a full interleaved 1F1B plan for all P ranks.
type Schedule struct {
	Config   Config   // normalized configuration
	Total    int      // M*V forward (and backward) iterations per rank
	Warmup   []int    // per-rank warmup forward count
	Steady   []int    // per-rank steady 1F1B iteration count
	Cooldown []int    // per-rank cooldown backward count
	Ranks    [][]Inst // ordered instruction stream per physical rank
}

// GlobalChunk maps a local virtual chunk v on rank r to its global chunk
// index c = v*P + r in the logical ring of P*V chunks.
func (s *Schedule) GlobalChunk(rank, v int) int { return v*s.Config.P + rank }

// TheoreticalWarmup returns the Megatron interleaved warmup forward count
// min(M*V, (P-rank-1)*2 + (V-1)*P).
func TheoreticalWarmup(P, V, M, rank int) int {
	return min(M*V, (P-rank-1)*2+(V-1)*P)
}

// TheoreticalPeakInFlight returns the theoretical maximum number of resident
// microbatch activations on a rank: warmup forwards accumulate, then each
// steady 1F1B step issues its forward before its backward, adding one more.
func TheoreticalPeakInFlight(P, V, M, rank int) int {
	warmup := TheoreticalWarmup(P, V, M, rank)
	if steady := M*V - warmup; steady > 0 {
		return warmup + 1
	}
	return warmup
}

// iterationPairs enumerates the (microbatch, virtual chunk) pairs of forward
// (or backward) iteration k in Megatron interleaved order: microbatches
// advance in groups of P that cycle through the virtual chunks. The final
// group is truncated when M is not a multiple of P.
func iterationPairs(P, V, M int) (fwd, bwd [][2]int, err error) {
	for g := 0; g*P < M; g++ {
		for v := 0; v < V; v++ {
			for i := 0; i < P; i++ {
				if m := g*P + i; m < M {
					fwd = append(fwd, [2]int{m, v})
				}
			}
		}
	}
	for g := 0; g*P < M; g++ {
		for v := V - 1; v >= 0; v-- {
			for i := 0; i < P; i++ {
				if m := g*P + i; m < M {
					bwd = append(bwd, [2]int{m, v})
				}
			}
		}
	}
	if len(fwd) != M*V || len(bwd) != M*V {
		return nil, nil, fmt.Errorf("pipeline: internal pair count mismatch: %d/%d, want %d",
			len(fwd), len(bwd), M*V)
	}
	return fwd, bwd, nil
}

// Generate builds the complete interleaved 1F1B schedule for cfg.
//
// Communication uses non-blocking sends plus blocking receives, and the fused
// steady-state SEND_FWD/RECV_BWD pair is additionally staggered by rank
// parity (even ranks send before they receive, odd ranks receive before they
// send) so that no cyclic wait can arise between any pair of adjacent ranks.
//
// When M is not a multiple of P the microbatch grid is padded up to the next
// multiple of P (the truncated tail group of a naive mapping would reorder
// the P-microbatch groups and reintroduce a cyclic wait), and instructions
// belonging to the padding microbatches are dropped. Dropping whole
// microbatches preserves the deadlock freedom of the padded schedule.
func Generate(cfg Config) (*Schedule, error) {
	c, err := cfg.normalized()
	if err != nil {
		return nil, err
	}
	P, V, M := c.P, c.V, c.M
	Mpad := M
	if rem := M % P; rem != 0 {
		Mpad = M + P - rem
	}
	fwdPairs, bwdPairs, err := iterationPairs(P, V, Mpad)
	if err != nil {
		return nil, err
	}
	total := Mpad * V

	s := &Schedule{
		Config:   c,
		Total:    M * V,
		Warmup:   make([]int, P),
		Steady:   make([]int, P),
		Cooldown: make([]int, P),
		Ranks:    make([][]Inst, P),
	}

	for r := 0; r < P; r++ {
		warmup := min(total, (P-r-1)*2+(V-1)*P)
		steady := total - warmup

		emit := func(seg []Inst, op Op, pair [2]int) []Inst {
			return append(seg, Inst{Op: op, Micro: pair[0], Chunk: pair[1], Peer: -1})
		}
		chunkOf := func(v int) int { return v*P + r }
		recvFwd := func(seg []Inst, pair [2]int) []Inst { // activation of global chunk c-1
			if P > 1 && chunkOf(pair[1]) > 0 {
				seg = append(seg, Inst{Op: OpRecvFwd, Micro: pair[0], Chunk: pair[1], Peer: (r - 1 + P) % P})
			}
			return seg
		}
		sendFwd := func(seg []Inst, pair [2]int) []Inst { // activation of global chunk c
			if P > 1 && chunkOf(pair[1]) < P*V-1 {
				seg = append(seg, Inst{Op: OpSendFwd, Micro: pair[0], Chunk: pair[1], Peer: (r + 1) % P})
			}
			return seg
		}
		recvBwd := func(seg []Inst, pair [2]int) []Inst { // gradient of global chunk c+1
			if P > 1 && chunkOf(pair[1]) < P*V-1 {
				seg = append(seg, Inst{Op: OpRecvBwd, Micro: pair[0], Chunk: pair[1], Peer: (r + 1) % P})
			}
			return seg
		}
		sendBwd := func(seg []Inst, pair [2]int) []Inst { // gradient of global chunk c
			if P > 1 && chunkOf(pair[1]) > 0 {
				seg = append(seg, Inst{Op: OpSendBwd, Micro: pair[0], Chunk: pair[1], Peer: (r - 1 + P) % P})
			}
			return seg
		}

		// Warmup: forward only.
		var warm, steadySeg, cool []Inst
		for k := 0; k < warmup; k++ {
			pair := fwdPairs[k]
			warm = recvFwd(warm, pair)
			warm = emit(warm, OpFwd, pair)
			warm = sendFwd(warm, pair)
		}
		// Steady 1F1B: one forward then one backward per iteration, with the
		// fused boundary communication staggered by rank parity.
		for k := 0; k < steady; k++ {
			fp, bp := fwdPairs[warmup+k], bwdPairs[k]
			steadySeg = recvFwd(steadySeg, fp)
			steadySeg = emit(steadySeg, OpFwd, fp)
			if r%2 == 0 {
				steadySeg = sendFwd(steadySeg, fp)
				steadySeg = recvBwd(steadySeg, bp)
			} else {
				steadySeg = recvBwd(steadySeg, bp)
				steadySeg = sendFwd(steadySeg, fp)
			}
			steadySeg = emit(steadySeg, OpBwd, bp)
			steadySeg = sendBwd(steadySeg, bp)
		}
		// Cooldown: backward only.
		for j := steady; j < total; j++ {
			pair := bwdPairs[j]
			cool = recvBwd(cool, pair)
			cool = emit(cool, OpBwd, pair)
			cool = sendBwd(cool, pair)
		}

		// Drop padding microbatches and count the surviving phase ops.
		keep := func(seg []Inst) []Inst {
			out := seg[:0]
			for _, in := range seg {
				if in.Micro < M {
					out = append(out, in)
				}
			}
			return out
		}
		count := func(seg []Inst, op Op) int {
			n := 0
			for _, in := range seg {
				if in.Op == op {
					n++
				}
			}
			return n
		}
		warm, steadySeg, cool = keep(warm), keep(steadySeg), keep(cool)
		s.Warmup[r] = count(warm, OpFwd)
		s.Steady[r] = count(steadySeg, OpFwd)
		s.Cooldown[r] = count(cool, OpBwd)
		s.Ranks[r] = append(append(warm, steadySeg...), cool...)
	}
	return s, nil
}
