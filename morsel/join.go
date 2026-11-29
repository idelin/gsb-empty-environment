package morsel

import (
	"bytes"
	"encoding/binary"
)

var joinCodec = ValueCodec[[]int64]{
	Merge: func(dst *[]int64, src []int64) { *dst = append(*dst, src...) },
	Size:  func(v []int64) int64 { return int64(8*len(v) + 8) },
	Encode: func(w *bytes.Buffer, k int64, v []int64) {
		putVarint(w, k)
		putVarint(w, int64(len(v)))
		for _, x := range v {
			putVarint(w, x)
		}
	},
	Decode: func(r *bytes.Reader) (int64, []int64, error) {
		k, err := binary.ReadVarint(r)
		if err != nil {
			return 0, nil, err
		}
		n, err := binary.ReadVarint(r)
		if err != nil {
			return 0, nil, err
		}
		v := make([]int64, 0, n)
		for i := int64(0); i < n; i++ {
			x, err := binary.ReadVarint(r)
			if err != nil {
				return 0, nil, err
			}
			v = append(v, x)
		}
		return k, v, nil
	},
}

// HashJoinBuild is the build side of a parallel hash join: a pipeline
// breaker. Rows are (key, payload) pairs in columns 0 and 1; matching
// payloads are kept per key inside a spilling partitioned hash table.
type HashJoinBuild struct {
	Table *PartitionedStore[[]int64]

	bm     *BufferManager
	bs     BlockStore
	nparts int
}

// NewHashJoinBuild creates the build-side global state.
func NewHashJoinBuild(bm *BufferManager, bs BlockStore, nparts int) *HashJoinBuild {
	b := &HashJoinBuild{bm: bm, bs: bs, nparts: nparts}
	b.Table = NewPartitionedStore[[]int64]("join-build", bm, bs, nparts, 1, joinCodec)
	return b
}

type buildLocal struct {
	store *PartitionedStore[[]int64]
}

// NewLocal creates a private, spillable build-side local sink.
func (b *HashJoinBuild) NewLocal() LocalSink {
	return &buildLocal{
		store: NewPartitionedStore[[]int64]("join-build-local", b.bm, b.bs, b.nparts, 0, joinCodec),
	}
}

func (l *buildLocal) Sink(qc *QueryContext, ch *DataChunk) error {
	keys, payloads := ch.Cols[0], ch.Cols[1]
	for i := 0; i < ch.N; i++ {
		if err := l.store.Add(keys[i], []int64{payloads[i]}); err != nil {
			return err
		}
	}
	return nil
}

// Abort releases the local store; used on the cancellation path.
func (l *buildLocal) Abort() { l.store.Close() }

// Combine merges one local build state into the global hash table.
func (b *HashJoinBuild) Combine(qc *QueryContext, l LocalSink) error {
	bl := l.(*buildLocal)
	defer bl.store.Close()
	return b.Table.MergeFrom(bl.store)
}

// Finalize is a no-op: the hash table is already probe-ready. The
// executor's barrier guarantees the probe pipeline only unblocks after
// this has run exactly once.
func (b *HashJoinBuild) Finalize(qc *QueryContext) error { return nil }

// Abort releases the whole hash table and its spilled blocks.
func (b *HashJoinBuild) Abort() { b.Table.Close() }

// HashJoinProbe is the probe side of the join. Its pipeline depends on
// the build pipeline. For each probe row (key, payload) it emits
// (key, probePayload, buildPayload) for every matching build row.
type HashJoinProbe struct {
	Build     *HashJoinBuild
	Out       *Collector
	ChunkSize int
}

// NewHashJoinProbe creates the probe operator over a finalized build.
func NewHashJoinProbe(build *HashJoinBuild, out *Collector) *HashJoinProbe {
	return &HashJoinProbe{Build: build, Out: out, ChunkSize: DefaultMorselSize}
}

type probeLocal struct {
	p *HashJoinProbe
	// Reusable radix-partition scratch buffers (per-worker, no locking).
	partOf []int32
	order  []int
	count  []int
}

// NewLocal creates a probe-side local sink.
func (p *HashJoinProbe) NewLocal() LocalSink { return &probeLocal{p: p} }

func (l *probeLocal) Sink(qc *QueryContext, ch *DataChunk) error {
	tbl := l.p.Build.Table
	keys, payloads := ch.Cols[0], ch.Cols[1]
	nparts := tbl.NumParts()

	// Radix-partition the morsel by build partition so each partition is
	// pinned exactly once per morsel instead of once per row.
	if cap(l.partOf) < ch.N {
		l.partOf = make([]int32, ch.N)
		l.order = make([]int, ch.N)
	}
	l.partOf = l.partOf[:ch.N]
	l.order = l.order[:ch.N]
	if len(l.count) < nparts+1 {
		l.count = make([]int, nparts+1)
	}
	count := l.count[:nparts+1]
	for i := range count {
		count[i] = 0
	}
	for i := 0; i < ch.N; i++ {
		p := tbl.PartOf(keys[i])
		l.partOf[i] = int32(p)
		count[p+1]++
	}
	for i := 1; i < len(count); i++ {
		count[i] += count[i-1]
	}
	for i := 0; i < ch.N; i++ {
		p := l.partOf[i]
		l.order[count[p]] = i
		count[p]++
	}

	out := NewDataChunk(3, l.p.ChunkSize)
	flush := func() {
		if out.N > 0 {
			l.p.Out.Emit(out)
			out = NewDataChunk(3, l.p.ChunkSize)
		}
	}
	pos := 0
	for pos < ch.N {
		if qc.Canceled() {
			return nil
		}
		idx := int(l.partOf[l.order[pos]])
		end := pos
		for end < ch.N && int(l.partOf[l.order[end]]) == idx {
			end++
		}
		pinned, m, err := tbl.Pin(idx)
		if err != nil {
			return err
		}
		for ; pos < end; pos++ {
			i := l.order[pos]
			for _, b := range m[keys[i]] {
				out.AppendRow(keys[i], payloads[i], b)
				if out.N == l.p.ChunkSize {
					flush()
				}
			}
		}
		tbl.Unpin(pinned)
	}
	flush()
	return nil
}
