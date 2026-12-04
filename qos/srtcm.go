package qos

import (
	"errors"
	"sync"
	"time"
)

// SrTCM is the single-rate three-color marker defined by RFC 2697.
//
// It owns two token buckets, Tc (committed) and Te (excess), sized CBS and
// EBS. Both accrue tokens at the committed information rate CIR. Accrued
// tokens first fill Tc up to CBS; any overflow cascades into Te up to EBS;
// further overflow is discarded.
//
// Color-Blind marking (RFC 2697 section 4):
//
//	Green  when the packet fits in Tc (Tc -= size),
//	Yellow when it does not fit Tc but fits in Te (Te -= size),
//	Red    otherwise.
//
// Color-Aware marking (RFC 2697 section 5): an incoming Red packet stays
// Red; an incoming Yellow packet stays Yellow only if it fits in Te; an
// incoming Green packet is marked as in the color-blind case.
type SrTCM struct {
	mu      sync.Mutex
	mode    Mode
	cir     int64
	cbs     int64
	ebs     int64
	tc      int64
	te      int64
	acc     int64 // sub-token remainder: accrued units below one whole token
	last    int64 // last refill time, nanoseconds
	started bool
}

// NewSrTCM constructs an RFC 2697 marker. Rate is tokens per second while
// cbs and ebs are bucket depths in tokens; all three must be positive.
func NewSrTCM(mode Mode, rate, cbs, ebs int64) (*SrTCM, error) {
	if mode != ColorBlind && mode != ColorAware {
		return nil, errors.New("qos: invalid marker mode")
	}
	if rate <= 0 {
		return nil, errors.New("qos: CIR must be positive")
	}
	if cbs <= 0 || ebs <= 0 {
		return nil, errors.New("qos: CBS and EBS must be positive")
	}
	return &SrTCM{mode: mode, cir: rate, cbs: cbs, ebs: ebs}, nil
}

// Mark colors a packet of the given size at time nowNs according to the
// configured mode. The incoming color is only consulted in ColorAware mode.
func (s *SrTCM) Mark(nowNs, size int64, incoming Color) Color {
	if size <= 0 {
		return Green
	}
	s.mu.Lock()
	defer s.mu.Unlock()
	s.refill(nowNs)

	if s.mode == ColorAware && incoming == Red {
		return Red
	}
	if s.mode == ColorAware && incoming == Yellow {
		if size <= s.te {
			s.te -= size
			return Yellow
		}
		return Red
	}

	if size <= s.tc {
		s.tc -= size
		return Green
	}
	if size <= s.te {
		s.te -= size
		return Yellow
	}
	return Red
}

// MarkNow is Mark driven by the wall clock.
func (s *SrTCM) MarkNow(size int64, incoming Color) Color {
	return s.Mark(time.Now().UnixNano(), size, incoming)
}

// Reset restores both buckets to full depth at time nowNs and clears the
// sub-token accumulator.
func (s *SrTCM) Reset(nowNs int64) {
	s.mu.Lock()
	s.tc, s.te = s.cbs, s.ebs
	s.acc = 0
	s.last = nowNs
	s.started = false
	s.mu.Unlock()
}

// Mode reports whether the marker runs color-blind or color-aware.
func (s *SrTCM) Mode() Mode { return s.mode }

// CIR returns the committed information rate in tokens per second.
func (s *SrTCM) CIR() int64 { return s.cir }

// CBS returns the committed bucket size.
func (s *SrTCM) CBS() int64 { return s.cbs }

// EBS returns the excess bucket size.
func (s *SrTCM) EBS() int64 { return s.ebs }

// Tc returns the current committed-bucket token level.
func (s *SrTCM) Tc(nowNs int64) int64 {
	s.mu.Lock()
	defer s.mu.Unlock()
	s.refill(nowNs)
	return s.tc
}

// Te returns the current excess-bucket token level.
func (s *SrTCM) Te(nowNs int64) int64 {
	s.mu.Lock()
	defer s.mu.Unlock()
	s.refill(nowNs)
	return s.te
}

// refill brings both buckets up to date at time nowNs using exact integer
// token accounting with a sub-token remainder, then cascades overflow from
// Tc into Te as mandated by RFC 2697.
func (s *SrTCM) refill(nowNs int64) {
	if !s.started {
		s.tc, s.te = s.cbs, s.ebs
		s.acc = 0
		s.last = nowNs
		s.started = true
		return
	}
	dt := nowNs - s.last
	if dt <= 0 {
		return
	}

	tokens, remainder := accrue(s.cir, dt, s.acc)
	s.acc = remainder
	s.last = nowNs
	if tokens <= 0 {
		return
	}

	// RFC 2697: tokens first top up Tc; only the overflow reaches Te.
	if s.tc < s.cbs {
		need := s.cbs - s.tc
		if tokens >= need {
			s.tc = s.cbs
			tokens -= need
		} else {
			s.tc += tokens
			return
		}
	}
	if tokens > 0 && s.te < s.ebs {
		room := s.ebs - s.te
		if tokens >= room {
			s.te = s.ebs
		} else {
			s.te += tokens
		}
	}
}

// accrue converts rate tokens/second over dt nanoseconds into whole tokens,
// retaining the sub-token remainder (scaled by 1e9) so repeated short
// intervals never lose fractional accrual. All arithmetic is integral.
func accrue(rate, dt, carry int64) (tokens, remainder int64) {
	scaled := saturatingMul(rate, dt)
	if scaled == maxInt64 {
		return maxInt64, 0
	}
	total := scaled + carry // carry is always below 1e9, so this cannot overflow
	return total / 1_000_000_000, total % 1_000_000_000
}
