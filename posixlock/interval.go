package posixlock

import "math"

type span struct {
	start     uint64
	end       uint64
	unbounded bool
}

func newSpan(start, length uint64) (span, error) {
	if length == 0 {
		return span{start: start, end: math.MaxUint64, unbounded: true}, nil
	}
	if length-1 > math.MaxUint64-start {
		return span{}, ErrInvalidRequest
	}
	return span{start: start, end: start + length - 1}, nil
}

func (lk Flock) normalizedSpan() (span, error) {
	switch lk.Type {
	case F_RDLCK, F_WRLCK, F_UNLCK:
	default:
		return span{}, ErrInvalidRequest
	}
	return newSpan(lk.Start, lk.Len)
}

func (s span) overlaps(other span) bool {
	return s.start <= other.end && other.start <= s.end
}

func spansTouchOrOverlap(a, b span) bool {
	if a.overlaps(b) {
		return true
	}
	return !a.unbounded && a.end < math.MaxUint64 && b.start == a.end+1
}

func mergeSpans(a, b span) span {
	unbounded := a.unbounded || b.unbounded
	end := a.end
	if b.end > end {
		end = b.end
	}
	if unbounded {
		end = math.MaxUint64
	}
	return span{start: a.start, end: end, unbounded: unbounded}
}

func spanLength(s span) uint64 {
	if s.unbounded {
		return 0
	}
	return s.end - s.start + 1
}

type segment struct {
	owner Owner
	typ   LockType
	span  span
}

func (s segment) info() LockInfo {
	return LockInfo{
		PID:   s.owner,
		Type:  s.typ,
		Start: s.span.start,
		Len:   spanLength(s.span),
	}
}

func (s segment) flock() Flock {
	return Flock{
		Type:  s.typ,
		Start: s.span.start,
		Len:   spanLength(s.span),
		PID:   s.owner,
	}
}

func normalizeSegments(segments []segment) []segment {
	if len(segments) == 0 {
		return nil
	}

	sortSegments(segments)
	normalized := make([]segment, 0, len(segments))
	for _, current := range segments {
		if len(normalized) > 0 {
			last := &normalized[len(normalized)-1]
			if last.owner == current.owner &&
				last.typ == current.typ &&
				spansTouchOrOverlap(last.span, current.span) {
				last.span = mergeSpans(last.span, current.span)
				continue
			}
		}
		normalized = append(normalized, current)
	}
	return normalized
}
