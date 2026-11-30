package quic

import (
	"sort"
	"time"
)

// PacketNumberRange is an inclusive range of packet numbers, matching the
// semantics of an ACK frame range (RFC 9000 Section 19.3.1).
type PacketNumberRange struct {
	Smallest PacketNumber
	Largest  PacketNumber
}

// AckFrame is a decoded ACK frame. Ranges may be supplied in any order; they
// are sorted and merged by the recovery engine. AckDelay is the peer-reported
// acknowledgment delay, only meaningful in the Application Data space. ECN, if
// non-nil, carries the cumulative ECN counts for the packet number space.
type AckFrame struct {
	Ranges   []PacketNumberRange
	AckDelay time.Duration
	ECN      *ECNCounts
}

// normalize validates the frame and returns a sorted, merged copy of the
// ranges. It never mutates the caller's slice.
func (f *AckFrame) normalize() error {
	if len(f.Ranges) == 0 {
		return ErrInvalidAckFrame
	}
	if f.AckDelay < 0 {
		return ErrInvalidAckFrame
	}
	for _, r := range f.Ranges {
		if r.Smallest > r.Largest {
			return ErrInvalidAckFrame
		}
	}
	ranges := make([]PacketNumberRange, len(f.Ranges))
	copy(ranges, f.Ranges)
	sort.Slice(ranges, func(i, j int) bool { return ranges[i].Smallest < ranges[j].Smallest })

	merged := ranges[:0]
	for _, r := range ranges {
		if len(merged) == 0 {
			merged = append(merged, r)
			continue
		}
		last := &merged[len(merged)-1]
		if last.Largest != ^PacketNumber(0) && r.Smallest <= last.Largest+1 {
			if r.Largest > last.Largest {
				last.Largest = r.Largest
			}
			continue
		}
		merged = append(merged, r)
	}
	f.Ranges = merged
	return nil
}

// LargestAcked returns the largest packet number covered by the frame, or zero
// if the frame contains no ranges.
func (f AckFrame) LargestAcked() PacketNumber {
	var largest PacketNumber
	for _, r := range f.Ranges {
		if r.Largest > largest {
			largest = r.Largest
		}
	}
	return largest
}

// Contains reports whether pn falls inside one of the frame's ranges.
func (f AckFrame) Contains(pn PacketNumber) bool {
	for _, r := range f.Ranges {
		if pn >= r.Smallest && pn <= r.Largest {
			return true
		}
	}
	return false
}
