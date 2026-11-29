package morsel

import (
	"bytes"
	"encoding/binary"
)

// AggValue is the running aggregation state per group: SUM and COUNT.
type AggValue struct {
	Sum   int64
	Count int64
}

var aggCodec = ValueCodec[AggValue]{
	Merge: func(dst *AggValue, src AggValue) {
		dst.Sum += src.Sum
		dst.Count += src.Count
	},
	Size: func(AggValue) int64 { return 16 },
	Encode: func(w *bytes.Buffer, k int64, v AggValue) {
		putVarint(w, k)
		putVarint(w, v.Sum)
		putVarint(w, v.Count)
	},
	Decode: func(r *bytes.Reader) (int64, AggValue, error) {
		var v AggValue
		k, err := binary.ReadVarint(r)
		if err != nil {
			return 0, v, err
		}
		if v.Sum, err = binary.ReadVarint(r); err != nil {
			return 0, v, err
		}
		if v.Count, err = binary.ReadVarint(r); err != nil {
			return 0, v, err
		}
		return k, v, nil
	},
}

// HashAggregate is a parallel, spilling GROUP BY (col 0) with SUM and
// COUNT over col 1. Workers accumulate into private partitioned stores;
// the global store combines them and emits (key, sum, count) rows during
// Finalize, one partition at a time under a controlled memory window.
type HashAggregate struct {
	Global    *PartitionedStore[AggValue]
	Out       *Collector
	ChunkSize int

	bm     *BufferManager
	bs     BlockStore
	nparts int
}

// NewHashAggregate creates the operator and its global sink state.
func NewHashAggregate(bm *BufferManager, bs BlockStore, out *Collector, nparts int) *HashAggregate {
	h := &HashAggregate{
		Out:       out,
		ChunkSize: DefaultMorselSize,
		bm:        bm,
		bs:        bs,
		nparts:    nparts,
	}
	h.Global = NewPartitionedStore[AggValue]("agg-global", bm, bs, nparts, 1, aggCodec)
	return h
}

type aggLocal struct {
	store *PartitionedStore[AggValue]
}

// NewLocal creates a private, independently spillable local sink.
func (h *HashAggregate) NewLocal() LocalSink {
	return &aggLocal{
		store: NewPartitionedStore[AggValue]("agg-local", h.bm, h.bs, h.nparts, 0, aggCodec),
	}
}

func (l *aggLocal) Sink(qc *QueryContext, ch *DataChunk) error {
	keys, vals := ch.Cols[0], ch.Cols[1]
	for i := 0; i < ch.N; i++ {
		if err := l.store.Add(keys[i], AggValue{Sum: vals[i], Count: 1}); err != nil {
			return err
		}
	}
	return nil
}

// Abort releases the local store; used on the cancellation path.
func (l *aggLocal) Abort() { l.store.Close() }

// Combine merges one local state into the global partitions.
func (h *HashAggregate) Combine(qc *QueryContext, l LocalSink) error {
	al := l.(*aggLocal)
	defer al.store.Close()
	return h.Global.MergeFrom(al.store)
}

// Finalize emits all groups, loading spilled partitions one at a time so
// resident memory stays within the budget.
func (h *HashAggregate) Finalize(qc *QueryContext) error {
	for idx := 0; idx < h.Global.NumParts(); idx++ {
		if qc.Canceled() {
			return nil
		}
		p, m, err := h.Global.Pin(idx)
		if err != nil {
			return err
		}
		out := NewDataChunk(3, h.ChunkSize)
		for k, v := range m {
			out.AppendRow(k, v.Sum, v.Count)
			if out.N == h.ChunkSize {
				h.Out.Emit(out)
				out = NewDataChunk(3, h.ChunkSize)
			}
		}
		if out.N > 0 {
			h.Out.Emit(out)
		}
		h.Global.ReleasePartition(p)
	}
	return nil
}

// Abort releases all remaining memory and spilled blocks.
func (h *HashAggregate) Abort() { h.Global.Close() }
