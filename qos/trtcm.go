package qos

import (
	"errors"
	"sync"
	"time"
)

// TrTCM is the two-rate three-color marker defined by RFC 2698.
//
// It owns two independently refilled buckets: Tc (committed, depth CBS,
// refill rate CIR) and Tp (peak, depth PBS, refill rate PIR). Unlike srTCM
// there is no cascade: each bucket is capped only by its own depth.
//
// Color-Blind marking (RFC 2698 section 4), in this exact order:
//
//	Red    when Tp < size,
//	Yellow when Tp >= size but Tc < size (only Tp is debited),
//	Green  otherwise (both Tc and Tp are debited by size).
//
// Color-Aware marking (RFC 2698 section 5): an incoming Red packet stays
// Red; an incoming Yellow packet stays Yellow only if it fits in Tp; an
// incoming Green packet is marked as in the color-blind case.
type TrTCM struct {
	mu      sync.Mutex
	mode    Mode
	cir     int64
	pir     int64
	cbs     int64
	pbs     int64
	tc      int64
	tp      int64
	accC    int64 // sub-token remainder for the committed bucket
	accP    int64 // sub-token remainder for the peak bucket
	last    int64 // last refill time, nanoseconds
	started bool
}

// NewTrTCM constructs an RFC 2698 marker. cir and pir are tokens per second
// (PIR must be at least CIR); cbs and pbs are bucket depths and must be
// positive.
func NewTrTCM(mode Mode, cir, pir, cbs, pbs int64) (*TrTCM, error) {
	if mode != ColorBlind && mode != ColorAware {
		return nil, errors.New("qos: invalid marker mode")
	}
	if cir <= 0 || pir <= 0 {
		return nil, errors.New("qos: CIR and PIR must be positive")
	}
	if pir < cir {
		return nil, errors.New("qos: PIR must be greater than or equal to CIR")
	}
	if cbs <= 0 || pbs <= 0 {
		return nil, errors.New("qos: CBS and PBS must be positive")
	}
	return &TrTCM{mode: mode, cir: cir, pir: pir, cbs: cbs, pbs: pbs}, nil
}

// Mark colors a packet of the given size at time nowNs according to the
// configured mode. The incoming color is only consulted in ColorAware mode.
func (t *TrTCM) Mark(nowNs, size int64, incoming Color) Color {
	if size <= 0 {
		return Green
	}
	t.mu.Lock()
	defer t.mu.Unlock()
	t.refill(nowNs)

	if t.mode == ColorAware && incoming == Red {
		return Red
	}
	if t.mode == ColorAware && incoming == Yellow {
		if size <= t.tp {
			t.tp -= size
			return Yellow
		}
		return Red
	}

	// Color-blind, and color-aware incoming Green: RFC 2698 order.
	if t.tp < size {
		return Red
	}
	if t.tc < size {
		t.tp -= size
		return Yellow
	}
	t.tp -= size
	t.tc -= size
	return Green
}

// MarkNow is Mark driven by the wall clock.
func (t *TrTCM) MarkNow(size int64, incoming Color) Color {
	return t.Mark(time.Now().UnixNano(), size, incoming)
}

// Reset restores both buckets to full depth at time nowNs and clears the
// sub-token accumulators.
func (t *TrTCM) Reset(nowNs int64) {
	t.mu.Lock()
	t.tc, t.tp = t.cbs, t.pbs
	t.accC, t.accP = 0, 0
	t.last = nowNs
	t.started = false
	t.mu.Unlock()
}

// Mode reports whether the marker runs color-blind or color-aware.
func (t *TrTCM) Mode() Mode { return t.mode }

// CIR returns the committed information rate in tokens per second.
func (t *TrTCM) CIR() int64 { return t.cir }

// PIR returns the peak information rate in tokens per second.
func (t *TrTCM) PIR() int64 { return t.pir }

// CBS returns the committed bucket size.
func (t *TrTCM) CBS() int64 { return t.cbs }

// PBS returns the peak bucket size.
func (t *TrTCM) PBS() int64 { return t.pbs }

// Tc returns the current committed-bucket token level.
func (t *TrTCM) Tc(nowNs int64) int64 {
	t.mu.Lock()
	defer t.mu.Unlock()
	t.refill(nowNs)
	return t.tc
}

// Tp returns the current peak-bucket token level.
func (t *TrTCM) Tp(nowNs int64) int64 {
	t.mu.Lock()
	defer t.mu.Unlock()
	t.refill(nowNs)
	return t.tp
}

// refill independently tops up Tc at CIR and Tp at PIR, capping each at its
// own depth. Sub-token remainders are kept separately per bucket.
func (t *TrTCM) refill(nowNs int64) {
	if !t.started {
		t.tc, t.tp = t.cbs, t.pbs
		t.accC, t.accP = 0, 0
		t.last = nowNs
		t.started = true
		return
	}
	dt := nowNs - t.last
	if dt <= 0 {
		return
	}
	t.last = nowNs

	committed, remC := accrue(t.cir, dt, t.accC)
	t.accC = remC
	t.tc = clampCap(t.tc+committed, t.cbs)

	peak, remP := accrue(t.pir, dt, t.accP)
	t.accP = remP
	t.tp = clampCap(t.tp+peak, t.pbs)
}

// clampCap caps v at the positive bucket depth.
func clampCap(v, cap int64) int64 {
	if v > cap {
		return cap
	}
	return v
}
