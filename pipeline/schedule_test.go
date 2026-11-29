package pipeline_test

import (
	"testing"

	"prescreen.local/ps-635db202e7/pipeline"
)

var configs = []struct {
	P, V, M int
}{
	{4, 1, 8},
	{4, 2, 8},
	{4, 3, 12},
	{8, 2, 16},
}

func mustGenerate(t *testing.T, p, v, m int) *pipeline.Schedule {
	t.Helper()
	s, err := pipeline.Generate(p, v, m)
	if err != nil {
		t.Fatalf("Generate(P=%d,V=%d,M=%d): %v", p, v, m, err)
	}
	return s
}

func TestGenerateValidation(t *testing.T) {
	for _, c := range [][3]int{{0, 1, 1}, {1, 0, 1}, {1, 1, 0}, {4, 2, 7}, {3, 1, 8}} {
		if _, err := pipeline.Generate(c[0], c[1], c[2]); err == nil {
			t.Errorf("Generate(P=%d,V=%d,M=%d) unexpectedly succeeded", c[0], c[1], c[2])
		}
	}
}

func TestWarmupFormula(t *testing.T) {
	// Megatron: min(M*V, (P-rank-1)*2 + (V-1)*P).
	cases := []struct {
		p, v, m, rank, want int
	}{
		{4, 1, 8, 0, 6}, {4, 1, 8, 1, 4}, {4, 1, 8, 2, 2}, {4, 1, 8, 3, 0},
		{4, 2, 8, 0, 10}, {4, 2, 8, 1, 8}, {4, 2, 8, 2, 6}, {4, 2, 8, 3, 4},
		{4, 3, 12, 0, 14}, {4, 3, 12, 3, 8},
		{8, 2, 16, 0, 22}, {8, 2, 16, 7, 8},
	}
	for _, c := range cases {
		if got := pipeline.WarmupMicrobatches(c.p, c.v, c.m, c.rank); got != c.want {
			t.Errorf("WarmupMicrobatches(P=%d,V=%d,M=%d,rank=%d)=%d, want %d",
				c.p, c.v, c.m, c.rank, got, c.want)
		}
	}
}

func TestVirtualIDBijection(t *testing.T) {
	for _, c := range configs {
		fwdSeen := make(map[[2]int]bool)
		bwdSeen := make(map[[2]int]bool)
		total := c.M * c.V
		for k := 0; k < total; k++ {
			fc, fm := pipeline.ForwardVirtualID(c.P, c.V, c.M, k)
			bc, bm := pipeline.BackwardVirtualID(c.P, c.V, c.M, k)
			if fc < 0 || fc >= c.V || fm < 0 || fm >= c.M {
				t.Fatalf("ForwardVirtualID(%d) out of range: (%d,%d)", k, fc, fm)
			}
			if bc < 0 || bc >= c.V || bm < 0 || bm >= c.M {
				t.Fatalf("BackwardVirtualID(%d) out of range: (%d,%d)", k, bc, bm)
			}
			fwdSeen[[2]int{fc, fm}] = true
			bwdSeen[[2]int{bc, bm}] = true
		}
		if len(fwdSeen) != total || len(bwdSeen) != total {
			t.Errorf("(P=%d,V=%d,M=%d): virtual IDs not bijective, fwd=%d bwd=%d want %d",
				c.P, c.V, c.M, len(fwdSeen), len(bwdSeen), total)
		}
		// Backward must start from the last virtual chunk.
		if bc, _ := pipeline.BackwardVirtualID(c.P, c.V, c.M, 0); bc != c.V-1 {
			t.Errorf("(P=%d,V=%d,M=%d): first backward chunk=%d, want %d",
				c.P, c.V, c.M, bc, c.V-1)
		}
	}
}

func TestScheduleStructure(t *testing.T) {
	for _, c := range configs {
		s := mustGenerate(t, c.P, c.V, c.M)
		total := c.M * c.V
		chunks := c.P * c.V
		for r := 0; r < c.P; r++ {
			rs := s.Ranks[r]
			wantWarmup := pipeline.WarmupMicrobatches(c.P, c.V, c.M, r)
			if rs.Warmup != wantWarmup || rs.Steady != total-wantWarmup || rs.Cooldown != wantWarmup {
				t.Errorf("(P=%d,V=%d,M=%d) rank %d: phases (%d,%d,%d), want warmup=%d",
					c.P, c.V, c.M, r, rs.Warmup, rs.Steady, rs.Cooldown, wantWarmup)
			}
			var nFwd, nBwd, nSendFwd, nRecvFwd, nSendBwd, nRecvBwd int
			var compute []pipeline.Op
			for i, op := range rs.Ops {
				if op.Chunk%c.P != r {
					t.Errorf("rank %d op %d on foreign chunk %d", r, i, op.Chunk)
				}
				switch op.Kind {
				case pipeline.OpFwd:
					nFwd++
					compute = append(compute, op)
					if op.Chunk > 0 {
						prev := rs.Ops[i-1]
						if prev.Kind != pipeline.OpRecvFwd || prev.Chunk != op.Chunk || prev.Microbatch != op.Microbatch {
							t.Errorf("rank %d: Fwd(c=%d,m=%d) not preceded by matching RecvFwd", r, op.Chunk, op.Microbatch)
						}
					}
					if op.Chunk < chunks-1 {
						next := rs.Ops[i+1]
						if next.Kind != pipeline.OpSendFwd || next.Chunk != op.Chunk || next.Microbatch != op.Microbatch {
							t.Errorf("rank %d: Fwd(c=%d,m=%d) not followed by matching SendFwd", r, op.Chunk, op.Microbatch)
						}
					}
				case pipeline.OpBwd:
					nBwd++
					compute = append(compute, op)
				case pipeline.OpSendFwd:
					nSendFwd++
				case pipeline.OpRecvFwd:
					nRecvFwd++
				case pipeline.OpSendBwd:
					nSendBwd++
				case pipeline.OpRecvBwd:
					nRecvBwd++
				}
			}
			if nFwd != total || nBwd != total {
				t.Errorf("(P=%d,V=%d,M=%d) rank %d: fwd=%d bwd=%d, want %d each",
					c.P, c.V, c.M, r, nFwd, nBwd, total)
			}
			// Boundary chunks skip communication: chunk 0 (rank 0, v=0)
			// has no forward recv / backward send; chunk P*V-1 (rank P-1,
			// v=V-1) has no forward send / backward recv.
			wantRecvFwd, wantSendFwd := total, total
			if r == 0 {
				wantRecvFwd = total - c.M
			}
			if r == c.P-1 {
				wantSendFwd = total - c.M
			}
			if nRecvFwd != wantRecvFwd || nSendFwd != wantSendFwd ||
				nSendBwd != wantRecvFwd || nRecvBwd != wantSendFwd {
				t.Errorf("(P=%d,V=%d,M=%d) rank %d: comm counts SF=%d RF=%d SB=%d RB=%d, want SF=%d RF=%d",
					c.P, c.V, c.M, r, nSendFwd, nRecvFwd, nSendBwd, nRecvBwd, wantSendFwd, wantRecvFwd)
			}
			// Compute phase layout: warmup forwards, strict 1F1B, cooldown backwards.
			if len(compute) != 2*total {
				t.Fatalf("rank %d: %d compute ops, want %d", r, len(compute), 2*total)
			}
			for k := 0; k < rs.Warmup; k++ {
				if compute[k].Kind != pipeline.OpFwd {
					t.Errorf("rank %d: warmup op %d is %s, want Fwd", r, k, compute[k].Kind)
				}
			}
			for j := 0; j < rs.Steady; j++ {
				f := compute[rs.Warmup+2*j]
				b := compute[rs.Warmup+2*j+1]
				if f.Kind != pipeline.OpFwd || b.Kind != pipeline.OpBwd {
					t.Errorf("rank %d: steady iter %d is (%s,%s), want (Fwd,Bwd)", r, j, f.Kind, b.Kind)
				}
			}
			for k := rs.Warmup + 2*rs.Steady; k < 2*total; k++ {
				if compute[k].Kind != pipeline.OpBwd {
					t.Errorf("rank %d: cooldown op %d is %s, want Bwd", r, k, compute[k].Kind)
				}
			}
		}
	}
}

// TestCommunicationSymmetry checks that every send has exactly one matching
// recv on the peer rank (and vice versa), including the rank P-1 -> rank 0
// wrap-around across virtual chunk boundaries.
func TestCommunicationSymmetry(t *testing.T) {
	type key struct {
		kind  pipeline.OpKind
		chunk int
		mb    int
		rank  int
	}
	for _, c := range configs {
		s := mustGenerate(t, c.P, c.V, c.M)
		sends := make(map[key]int)
		recvs := make(map[key]int)
		wrapFwd, wrapBwd := 0, 0
		for r := 0; r < c.P; r++ {
			for _, op := range s.Ranks[r].Ops {
				switch op.Kind {
				case pipeline.OpSendFwd:
					sends[key{pipeline.OpRecvFwd, op.Chunk + 1, op.Microbatch, op.Peer}]++
					if r == c.P-1 && op.Peer == 0 {
						wrapFwd++
					}
				case pipeline.OpSendBwd:
					sends[key{pipeline.OpRecvBwd, op.Chunk - 1, op.Microbatch, op.Peer}]++
					if r == 0 && op.Peer == c.P-1 {
						wrapBwd++
					}
				case pipeline.OpRecvFwd:
					recvs[key{pipeline.OpRecvFwd, op.Chunk, op.Microbatch, r}]++
				case pipeline.OpRecvBwd:
					recvs[key{pipeline.OpRecvBwd, op.Chunk, op.Microbatch, r}]++
				}
			}
		}
		for k, n := range sends {
			if recvs[k] != n {
				t.Errorf("(P=%d,V=%d,M=%d): %d sends but %d recvs for %+v",
					c.P, c.V, c.M, n, recvs[k], k)
			}
		}
		for k, n := range recvs {
			if sends[k] != n {
				t.Errorf("(P=%d,V=%d,M=%d): %d recvs but %d sends for %+v",
					c.P, c.V, c.M, n, sends[k], k)
			}
		}
		if c.V >= 2 {
			if wrapFwd != c.M*(c.V-1) {
				t.Errorf("(P=%d,V=%d,M=%d): %d wrap-around forward sends, want %d",
					c.P, c.V, c.M, wrapFwd, c.M*(c.V-1))
			}
			if wrapBwd != c.M*(c.V-1) {
				t.Errorf("(P=%d,V=%d,M=%d): %d wrap-around backward sends, want %d",
					c.P, c.V, c.M, wrapBwd, c.M*(c.V-1))
			}
		}
	}
}
