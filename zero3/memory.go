package zero3

import "sort"

// memory component identifiers used by memDelta.
const (
	cShard = iota // persistent 1/DP parameter shards
	cFull         // temporary full (gathered) parameters
	cGrad         // gradient buffers (transient, accumulation, and grad shards)
	cAct          // live activations
)

type memDelta struct {
	t    float64
	comp int
	amt  int64
}

// MemSample is the exact memory composition at one point in time.
type MemSample struct {
	Time        float64
	ParamShards int64 // persistent 1/DP parameter shards
	FullParams  int64 // temporary gathered full parameters
	Grads       int64 // gradient buffers (transient / accumulation / shards)
	Activations int64 // live activations
	Total       int64
}

// MemBreakdown is the peak memory composition and the time it occurred.
type MemBreakdown = MemSample

// sweep replays timestamped deltas and computes the exact memory composition
// at every event time plus the peak. Deltas at identical timestamps are
// applied together (frees first) so instantaneous alloc/free handoffs do not
// create phantom peaks.
func sweep(deltas []memDelta) (MemBreakdown, []MemSample) {
	sorted := append([]memDelta(nil), deltas...)
	sort.SliceStable(sorted, func(i, j int) bool {
		if sorted[i].t != sorted[j].t {
			return sorted[i].t < sorted[j].t
		}
		return sorted[i].amt < sorted[j].amt
	})
	var cur MemSample
	var peak MemBreakdown
	var samples []MemSample
	for i := 0; i < len(sorted); {
		t := sorted[i].t
		for i < len(sorted) && sorted[i].t == t {
			d := sorted[i]
			switch d.comp {
			case cShard:
				cur.ParamShards += d.amt
			case cFull:
				cur.FullParams += d.amt
			case cGrad:
				cur.Grads += d.amt
			case cAct:
				cur.Activations += d.amt
			}
			i++
		}
		cur.Time = t
		cur.Total = cur.ParamShards + cur.FullParams + cur.Grads + cur.Activations
		samples = append(samples, cur)
		if cur.Total > peak.Total {
			peak = cur
		}
	}
	return peak, samples
}
