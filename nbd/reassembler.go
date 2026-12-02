package nbd

// interval is a half-open byte range [Start, Start+Length).
type interval struct {
	Start  uint64
	Length uint64
}

// overlaps reports whether two half-open ranges share any byte.
func overlaps(a, b interval) bool {
	if a.Length == 0 || b.Length == 0 {
		return false
	}
	aEnd := a.Start + a.Length
	bEnd := b.Start + b.Length
	return a.Start < bEnd && b.Start < aEnd
}

// readAssembler reconstructs one structured NBD_CMD_READ from fragments that
// may arrive interleaved with other requests and in arbitrary offset order.
// It rejects duplicated/overlapping bytes, out-of-range fragments and any
// missing segment when the reply is finalized.
type readAssembler struct {
	size      uint64
	dst       []byte
	covered   []interval
	completed bool
}

// newReadAssembler builds an assembler writing into dst, whose length is the
// exact requested transfer size.
func newReadAssembler(dst []byte) *readAssembler {
	return &readAssembler{size: uint64(len(dst)), dst: dst}
}

func (a *readAssembler) checkFragment(relOffset, length uint64) error {
	if length == 0 {
		return ProtocolError("zero-length structured read fragment")
	}
	if relOffset > a.size {
		return ProtocolError("structured read fragment starts past request length")
	}
	end := relOffset + length
	if end > a.size || end < relOffset {
		return ProtocolError("structured read fragment exceeds request length")
	}
	cand := interval{Start: relOffset, Length: length}
	for _, seg := range a.covered {
		if overlaps(seg, cand) {
			return ProtocolError("structured read fragments overlap")
		}
	}
	return nil
}

// addData records an OFFSET_DATA fragment and copies its bytes exactly once.
func (a *readAssembler) addData(relOffset uint64, data []byte) error {
	if err := a.checkFragment(relOffset, uint64(len(data))); err != nil {
		return err
	}
	copy(a.dst[relOffset:relOffset+uint64(len(data))], data)
	a.covered = append(a.covered, interval{Start: relOffset, Length: uint64(len(data))})
	return nil
}

// addHole records an OFFSET_HOLE fragment, zeroing the covered destination.
func (a *readAssembler) addHole(relOffset, length uint64) error {
	if err := a.checkFragment(relOffset, length); err != nil {
		return err
	}
	for i := relOffset; i < relOffset+length; i++ {
		a.dst[i] = 0
	}
	a.covered = append(a.covered, interval{Start: relOffset, Length: length})
	return nil
}

// prefixCovered reports that every byte in [0, end) is covered. Used to
// validate the boundary declared by NBD_REPLY_TYPE_ERROR_OFFSET.
func (a *readAssembler) prefixCovered(end uint64) bool {
	if end > a.size {
		return false
	}
	var cursor uint64
	segments := append([]interval(nil), a.covered...)
	// Simple O(n^2) sort; request fragment counts are small.
	for i := 1; i < len(segments); i++ {
		for j := i; j > 0 && segments[j-1].Start > segments[j].Start; j-- {
			segments[j-1], segments[j] = segments[j], segments[j-1]
		}
	}
	for _, seg := range segments {
		if seg.Start > cursor {
			break
		}
		if seg.Start+seg.Length > cursor {
			cursor = seg.Start + seg.Length
		}
		if cursor >= end {
			return true
		}
	}
	return cursor >= end
}

// finish is invoked when the terminal chunk arrives (or the request ends with
// an error) and confirms the fragments form an exact, gap-free cover.
func (a *readAssembler) finish() error {
	if a.completed {
		return ProtocolError("duplicate structured reply terminator")
	}
	a.completed = true
	if len(a.covered) == 0 {
		if a.size == 0 {
			return nil
		}
		return ProtocolError("structured read completed with no fragments")
	}
	segments := append([]interval(nil), a.covered...)
	for i := 1; i < len(segments); i++ {
		for j := i; j > 0 && segments[j-1].Start > segments[j].Start; j-- {
			segments[j-1], segments[j] = segments[j], segments[j-1]
		}
	}
	var cursor uint64
	for _, seg := range segments {
		if seg.Start != cursor {
			return ProtocolError("structured read has a gap or duplicate coverage")
		}
		cursor = seg.Start + seg.Length
	}
	if cursor != a.size {
		return ProtocolError("structured read does not cover full request length")
	}
	return nil
}

// Extent is one base:allocation (or other metadata context) extent: a half-open
// range of Length bytes carrying Flags (e.g. ExtentHole|ExtentZero).
type Extent struct {
	Length uint32
	Flags  uint32
}

// MergeExtents coalesces adjacent extents carrying identical flags, which
// servers are required to emit but defensive clients merge anyway.
func MergeExtents(extents []Extent) []Extent {
	if len(extents) == 0 {
		return nil
	}
	merged := make([]Extent, 0, len(extents))
	merged = append(merged, extents[0])
	for _, e := range extents[1:] {
		last := &merged[len(merged)-1]
		if e.Flags == last.Flags {
			last.Length += e.Length
			continue
		}
		merged = append(merged, e)
	}
	return merged
}

// blockStatusAssembler validates BLOCK_STATUS chunks for one request. The
// chunk extents must start at the request offset, never overlap, and their
// summed length must not exceed the requested length; a final extent crossing
// the request boundary is truncated.
type blockStatusAssembler struct {
	requestLength uint32
	contexts      map[uint32][]Extent
}

func newBlockStatusAssembler(requestLength uint32) *blockStatusAssembler {
	return &blockStatusAssembler{
		requestLength: requestLength,
		contexts:      make(map[uint32][]Extent),
	}
}

// addChunk validates one NBD_REPLY_TYPE_BLOCK_STATUS payload (context id plus
// 8-byte extent TLVs) and returns the merged extents for that context.
func (b *blockStatusAssembler) addChunk(payload []byte) (uint32, []Extent, error) {
	if len(payload) < 4 {
		return 0, nil, ProtocolError("short BLOCK_STATUS payload")
	}
	contextID := order.Uint32(payload[0:4])
	body := payload[4:]
	if len(body) == 0 || len(body)%8 != 0 {
		return 0, nil, ProtocolError("malformed BLOCK_STATUS extent list")
	}
	if _, exists := b.contexts[contextID]; exists {
		return 0, nil, ProtocolError("duplicate metadata context in BLOCK_STATUS reply")
	}

	extents := make([]Extent, 0, len(body)/8)
	var sum uint64
	for len(body) > 0 {
		length := order.Uint32(body[0:4])
		flags := order.Uint32(body[4:8])
		body = body[8:]
		if length == 0 {
			return 0, nil, ProtocolError("zero-length BLOCK_STATUS extent")
		}
		sum += uint64(length)
		extents = append(extents, Extent{Length: length, Flags: flags})
	}

	// Extents for one context must total at least the request length.
	// Across contexts the same region is described independently, so every
	// context's extent list starts at the request offset again.
	if sum < uint64(b.requestLength) {
		return 0, nil, ProtocolError("BLOCK_STATUS extents do not cover full request length")
	}
	if sum > uint64(b.requestLength) {
		// An over-long description is only legal when the overflow is wholly
		// inside the final extent, which is truncated to the request boundary.
		if len(extents) < 2 {
			return 0, nil, ProtocolError("BLOCK_STATUS extent exceeds request length")
		}
		var before uint64
		for i := 0; i < len(extents)-1; i++ {
			before += uint64(extents[i].Length)
		}
		if before >= uint64(b.requestLength) {
			return 0, nil, ProtocolError("BLOCK_STATUS boundary overflow not confined to final extent")
		}
		extents[len(extents)-1].Length = b.requestLength - uint32(before)
	}

	merged := MergeExtents(extents)
	var check uint64
	for _, e := range merged {
		check += uint64(e.Length)
	}
	if check != uint64(b.requestLength) {
		return 0, nil, ProtocolError("BLOCK_STATUS merged length mismatch")
	}
	b.contexts[contextID] = merged
	return contextID, merged, nil
}
