package qos

// This file holds the theoretical reference models used to validate the
// production implementations. The reference uses discrete integer calculus
// with rates scaled to nanoseconds: accrued tokens are computed as
//
//	rate * dt / 1e9
//
// including a carried remainder, exactly matching the production integer
// arithmetic but written as a straightforward, independently structured
// state machine. No floating point is used anywhere.

// refGCRA is the textbook TAT-form GCRA reference.
type refGCRA struct {
	t, tau, tat int64
	started     bool
}

func (r *refGCRA) allow(now, cost int64) bool {
	if cost <= 0 {
		return true
	}
	base := r.tat
	if !r.started {
		base = now
	}
	limit := base + (cost-1)*r.t
	if now+r.tau < limit {
		return false
	}
	ref := base
	if now > ref {
		ref = now
	}
	r.tat = ref + cost*r.t
	r.started = true
	return true
}

// refSr is the RFC 2697 single-rate marker reference.
type refSr struct {
	cir, cbs, ebs int64
	tc, te        int64
	acc           int64
	last          int64
	started       bool
}

func (r *refSr) refill(now int64) {
	if !r.started {
		r.tc, r.te = r.cbs, r.ebs
		r.acc = 0
		r.last = now
		r.started = true
		return
	}
	dt := now - r.last
	if dt <= 0 {
		return
	}
	r.last = now
	total := r.cir*dt + r.acc
	tokens, rem := total/1_000_000_000, total%1_000_000_000
	r.acc = rem
	if tokens <= 0 {
		return
	}
	if r.tc < r.cbs {
		need := r.cbs - r.tc
		if tokens >= need {
			r.tc = r.cbs
			tokens -= need
		} else {
			r.tc += tokens
			return
		}
	}
	if tokens > 0 && r.te < r.ebs {
		room := r.ebs - r.te
		if tokens >= room {
			r.te = r.ebs
		} else {
			r.te += tokens
		}
	}
}

func (r *refSr) mark(now, size int64, incoming Color, mode Mode) Color {
	if size <= 0 {
		return Green
	}
	r.refill(now)
	if mode == ColorAware && incoming == Red {
		return Red
	}
	if mode == ColorAware && incoming == Yellow {
		if size <= r.te {
			r.te -= size
			return Yellow
		}
		return Red
	}
	if size <= r.tc {
		r.tc -= size
		return Green
	}
	if size <= r.te {
		r.te -= size
		return Yellow
	}
	return Red
}

// refTr is the RFC 2698 two-rate marker reference.
type refTr struct {
	cir, pir, cbs, pbs int64
	tc, tp             int64
	accC, accP         int64
	last               int64
	started            bool
}

func (r *refTr) refill(now int64) {
	if !r.started {
		r.tc, r.tp = r.cbs, r.pbs
		r.accC, r.accP = 0, 0
		r.last = now
		r.started = true
		return
	}
	dt := now - r.last
	if dt <= 0 {
		return
	}
	r.last = now

	totalC := r.cir*dt + r.accC
	tokensC, remC := totalC/1_000_000_000, totalC%1_000_000_000
	r.accC = remC
	r.tc += tokensC
	if r.tc > r.cbs {
		r.tc = r.cbs
	}

	totalP := r.pir*dt + r.accP
	tokensP, remP := totalP/1_000_000_000, totalP%1_000_000_000
	r.accP = remP
	r.tp += tokensP
	if r.tp > r.pbs {
		r.tp = r.pbs
	}
}

func (r *refTr) mark(now, size int64, incoming Color, mode Mode) Color {
	if size <= 0 {
		return Green
	}
	r.refill(now)
	if mode == ColorAware && incoming == Red {
		return Red
	}
	if mode == ColorAware && incoming == Yellow {
		if size <= r.tp {
			r.tp -= size
			return Yellow
		}
		return Red
	}
	if r.tp < size {
		return Red
	}
	if r.tc < size {
		r.tp -= size
		return Yellow
	}
	r.tp -= size
	r.tc -= size
	return Green
}

// deterministic LCG so matrix runs are reproducible without touching the
// global rand source.
type stepRNG struct {
	state uint64
}

func (s *stepRNG) next() uint64 {
	s.state = s.state*6364136223846793005 + 1442695040888963407
	return s.state
}

func (s *stepRNG) between(lo, hi int64) int64 {
	span := uint64(hi - lo + 1)
	return lo + int64(s.next()%span)
}

type testEvent struct {
	now      int64
	size     int64
	incoming Color
}

func buildEvents(seed uint64, count int) []testEvent {
	rng := stepRNG{state: seed}
	events := make([]testEvent, count)
	now := int64(0)
	for i := range events {
		now += rng.between(1, 3_000) // 1ns .. 3us between packets
		size := rng.between(1, 200)
		// Pin deterministic edge sizes into the stream as well.
		switch i % 17 {
		case 0:
			size = 1
		case 5:
			size = 50
		case 11:
			size = 150
		case 16:
			size = 500
		}
		events[i] = testEvent{now: now, size: size, incoming: Color(rng.next() % 3)}
	}
	return events
}
