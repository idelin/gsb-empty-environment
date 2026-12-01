package epsagg

// rvWatermark is the monotonic resourceVersion high-water mark for one
// member cluster.
//
// ResourceVersions from a watch stream are monotonic per cluster but events
// may arrive out of order over asynchronous channels. Any event whose RV is
// less than or equal to the observed watermark is a stale/duplicate replay
// and must be discarded.
type rvWatermark struct {
	current uint64
}

// accept reports whether rv advances the watermark. A false result means the
// event is an out-of-order or duplicate version and must be ignored.
func (w *rvWatermark) accept(rv uint64) bool {
	if rv <= w.current {
		return false
	}
	w.current = rv
	return true
}

// watermark returns the current high-water mark.
func (w *rvWatermark) watermark() uint64 { return w.current }
