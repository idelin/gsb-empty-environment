package pipeline

import (
	"fmt"
	"strings"
)

// OpKind identifies the type of a scheduled operation.
type OpKind int

const (
	// OpRecvFwd receives the forward activation produced by the previous
	// global chunk (peer rank) for (Chunk, Microbatch).
	OpRecvFwd OpKind = iota
	// OpFwd computes the forward pass of (Chunk, Microbatch) and allocates
	// one in-flight activation slot on this rank.
	OpFwd
	// OpSendFwd sends the forward activation of (Chunk, Microbatch) to the
	// rank owning the next global chunk.
	OpSendFwd
	// OpRecvBwd receives the backward gradient produced by the next global
	// chunk for (Chunk, Microbatch).
	OpRecvBwd
	// OpBwd computes the backward pass of (Chunk, Microbatch), accumulates
	// one gradient into the virtual chunk, and releases the activation.
	OpBwd
	// OpSendBwd sends the backward gradient of (Chunk, Microbatch) to the
	// rank owning the previous global chunk.
	OpSendBwd
)

func (k OpKind) String() string {
	switch k {
	case OpRecvFwd:
		return "RecvFwd"
	case OpFwd:
		return "Fwd"
	case OpSendFwd:
		return "SendFwd"
	case OpRecvBwd:
		return "RecvBwd"
	case OpBwd:
		return "Bwd"
	case OpSendBwd:
		return "SendBwd"
	default:
		return "Unknown"
	}
}

// Op is a single scheduled operation on one rank.
type Op struct {
	Kind       OpKind
	Chunk      int // global logical chunk id in [0, P*V); Chunk%P == owner rank
	Microbatch int // data microbatch id in [0, M)
	Peer       int // peer rank for send/recv ops, -1 for compute ops
}

func (op Op) String() string {
	switch op.Kind {
	case OpRecvFwd, OpRecvBwd:
		return fmt.Sprintf("%s(c=%d,m=%d,<-r%d)", op.Kind, op.Chunk, op.Microbatch, op.Peer)
	case OpSendFwd, OpSendBwd:
		return fmt.Sprintf("%s(c=%d,m=%d,->r%d)", op.Kind, op.Chunk, op.Microbatch, op.Peer)
	default:
		return fmt.Sprintf("%s(c=%d,m=%d)", op.Kind, op.Chunk, op.Microbatch)
	}
}

// RankSchedule is the static operation sequence of one physical rank.
type RankSchedule struct {
	Rank     int
	Warmup   int // number of warmup forward steps
	Steady   int // number of strict 1-forward/1-backward iterations
	Cooldown int // number of cooldown backward steps
	Ops      []Op
}

// Schedule is a compiled interleaved 1F1B plan for (P, V, M).
type Schedule struct {
	P     int // number of physical pipeline stages
	V     int // number of virtual model chunks per rank
	M     int // number of microbatches, must satisfy M%P == 0
	Ranks []RankSchedule
}

// TotalChunks returns the number of logical layer chunks, P*V.
func (s *Schedule) TotalChunks() int { return s.P * s.V }

// TotalSteps returns the number of forward (equally backward) steps each
// rank executes, M*V.
func (s *Schedule) TotalSteps() int { return s.M * s.V }

// TheoreticalBubbleRate returns the classic interleaved-1F1B pipeline
// bubble estimate (P-1)/(V*M), to be compared against the non-interleaved
// rate (P-1)/M obtained at V=1.
func (s *Schedule) TheoreticalBubbleRate() float64 {
	if s.P <= 1 {
		return 0
	}
	return float64(s.P-1) / float64(s.V*s.M)
}

// WarmupMicrobatches returns the exact Megatron warmup forward count for a
// rank: min(M*V, (P-rank-1)*2 + (V-1)*P).
func WarmupMicrobatches(p, v, m, rank int) int {
	total := m * v
	w := (p-rank-1)*2 + (v-1)*p
	if w > total {
		w = total
	}
	return w
}

// ForwardVirtualID maps a forward virtual step k in [0, M*V) to the local
// virtual chunk v in [0, V) and the data microbatch id in [0, M). Forward
// steps sweep chunks 0..V-1 in round-robin groups of P microbatches.
func ForwardVirtualID(p, v, m, k int) (chunk, microbatch int) {
	group := p * v
	inGroup := k % group
	return inGroup / p, k%p + (k/group)*p
}

// BackwardVirtualID maps a backward virtual step k in [0, M*V) to the local
// virtual chunk and data microbatch id. Backward steps sweep chunks
// V-1..0, mirroring the forward order.
func BackwardVirtualID(p, v, m, k int) (chunk, microbatch int) {
	group := p * v
	inGroup := k % group
	return v - 1 - inGroup/p, k%p + (k/group)*p
}

func nextRank(chunk, p int) int { return (chunk + 1) % p }
func prevRank(chunk, p int) int { return (chunk - 1 + p) % p }

// Generate compiles the interleaved 1F1B schedule for (P, V, M).
//
// Every rank runs: Warmup forward steps, then Steady strict 1F1B
// iterations, then Cooldown backward steps draining all remaining
// gradients. Communication ops are emitted adjacent to their compute op so
// that, per logical step, sends and recvs between neighboring ranks (and
// across the rank P-1 -> rank 0 virtual-chunk boundary) are symmetrically
// paired and free of circular waits.
func Generate(p, v, m int) (*Schedule, error) {
	if p < 1 {
		return nil, fmt.Errorf("pipeline: P must be >= 1, got %d", p)
	}
	if v < 1 {
		return nil, fmt.Errorf("pipeline: V must be >= 1, got %d", v)
	}
	if m < 1 {
		return nil, fmt.Errorf("pipeline: M must be >= 1, got %d", m)
	}
	if m%p != 0 {
		return nil, fmt.Errorf("pipeline: microbatches M=%d must be divisible by P=%d", m, p)
	}

	s := &Schedule{P: p, V: v, M: m, Ranks: make([]RankSchedule, p)}
	totalChunks := p * v
	total := m * v

	for r := 0; r < p; r++ {
		warmup := WarmupMicrobatches(p, v, m, r)
		steady := total - warmup
		rs := RankSchedule{Rank: r, Warmup: warmup, Steady: steady, Cooldown: total - steady}
		ops := make([]Op, 0, total*6)

		emitFwd := func(k int) {
			vc, mb := ForwardVirtualID(p, v, m, k)
			chunk := vc*p + r
			if chunk > 0 {
				ops = append(ops, Op{Kind: OpRecvFwd, Chunk: chunk, Microbatch: mb, Peer: prevRank(chunk, p)})
			}
			ops = append(ops, Op{Kind: OpFwd, Chunk: chunk, Microbatch: mb, Peer: -1})
			if chunk < totalChunks-1 {
				ops = append(ops, Op{Kind: OpSendFwd, Chunk: chunk, Microbatch: mb, Peer: nextRank(chunk, p)})
			}
		}
		emitBwd := func(k int) {
			vc, mb := BackwardVirtualID(p, v, m, k)
			chunk := vc*p + r
			if chunk < totalChunks-1 {
				ops = append(ops, Op{Kind: OpRecvBwd, Chunk: chunk, Microbatch: mb, Peer: nextRank(chunk, p)})
			}
			ops = append(ops, Op{Kind: OpBwd, Chunk: chunk, Microbatch: mb, Peer: -1})
			if chunk > 0 {
				ops = append(ops, Op{Kind: OpSendBwd, Chunk: chunk, Microbatch: mb, Peer: prevRank(chunk, p)})
			}
		}

		for k := 0; k < warmup; k++ {
			emitFwd(k)
		}
		for j := 0; j < steady; j++ {
			emitFwd(warmup + j)
			emitBwd(j)
		}
		for k := steady; k < total; k++ {
			emitBwd(k)
		}
		rs.Ops = ops
		s.Ranks[r] = rs
	}
	return s, nil
}

// PeakInflightBound returns the theoretical upper bound of simultaneously
// unreleased forward activations on a rank: warmup+1 while a steady phase
// exists (each 1F1B iteration briefly holds warmup+1 activations between
// its forward and its backward), otherwise the warmup count itself.
func (s *Schedule) PeakInflightBound(rank int) int {
	w := s.Ranks[rank].Warmup
	total := s.TotalSteps()
	if w < total {
		return w + 1
	}
	return total
}

// String renders the full per-rank operation and communication sequence.
func (s *Schedule) String() string {
	var b strings.Builder
	fmt.Fprintf(&b, "Interleaved 1F1B schedule: P=%d V=%d M=%d (chunks=%d, steps/rank=%d, theoretical bubble=%.4f)\n",
		s.P, s.V, s.M, s.TotalChunks(), s.TotalSteps(), s.TheoreticalBubbleRate())
	for _, rs := range s.Ranks {
		fmt.Fprintf(&b, "Rank %d: warmup=%d steady=%d cooldown=%d peakInflight<=%d\n",
			rs.Rank, rs.Warmup, rs.Steady, rs.Cooldown, s.PeakInflightBound(rs.Rank))
		for i, op := range rs.Ops {
			fmt.Fprintf(&b, "  [%3d] %s\n", i, op)
		}
	}
	return b.String()
}
