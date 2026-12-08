package recover

import (
	"errors"
	"io"
)

// zeroFill is the all-zero content used for physical-page tail padding.
var zeroFill = make([]byte, PageSize)

// StreamWriter encodes logical records into the paged binary stream expected
// by Machine. It is the reference producer for the wire contract documented
// in package recover: segments are page-contained, long records are split
// into First/Middle/Last segments, and sub-7-byte page tails are zero padded.
//
// StreamWriter performs no buffering beyond the single segment it writes;
// each WriteRecord emits complete framed segments directly to the underlying
// io.Writer. Call Close to zero-pad the final partial physical page.
type StreamWriter struct {
	w       io.Writer
	cfg     Config
	pageOff int
}

// NewStreamWriter creates a StreamWriter writing to w with the same option
// semantics as New. The checksum mask and page/fragment limits must match the
// Machine that will recover the stream.
func NewStreamWriter(w io.Writer, opts ...Option) *StreamWriter {
	cfg := DefaultConfig()
	for _, opt := range opts {
		if opt != nil {
			opt(&cfg)
		}
	}
	return &StreamWriter{w: w, cfg: normalizeConfig(cfg)}
}

// PageOffset returns the current offset inside the page being filled.
func (sw *StreamWriter) PageOffset() int { return sw.pageOff }

// WriteRecord fragments and writes one logical record.
func (sw *StreamWriter) WriteRecord(data []byte) error {
	pageSize := sw.cfg.PageSize
	maxFragment := sw.cfg.MaxFragmentPayload
	mask := sw.cfg.ChecksumMask

	if len(data) > 0 && maxFragment < 1 {
		return errors.New("recover: MaxFragmentPayload must be at least 1 to encode non-empty records")
	}

	if len(data) == 0 {
		if err := sw.prepareHeaderRoom(); err != nil {
			return err
		}
		segment := AppendSegment(nil, SegmentSingle, nil, mask)
		if err := writeFull(sw.w, segment); err != nil {
			return err
		}
		sw.pageOff += len(segment)
		return nil
	}

	remaining := data
	first := true
	for len(remaining) > 0 {
		if err := sw.prepareFragmentRoom(); err != nil {
			return err
		}

		room := pageSize - sw.pageOff - HeaderSize
		length := len(remaining)
		if length > maxFragment {
			length = maxFragment
		}
		if length > room {
			length = room
		}
		chunk := remaining[:length]
		last := length == len(remaining)

		var typ SegmentType
		switch {
		case first && last:
			typ = SegmentSingle
		case first && !last:
			typ = SegmentFirst
		case !first && last:
			typ = SegmentLast
		default:
			typ = SegmentMiddle
		}

		segment := AppendSegment(nil, typ, chunk, mask)
		if err := writeFull(sw.w, segment); err != nil {
			return err
		}
		sw.pageOff += len(segment)
		remaining = remaining[length:]
		first = false
	}
	return nil
}

// prepareHeaderRoom ensures at least a full 7-byte header fits in the current
// page; a tail of at most HeaderSize bytes is zero padded.
func (sw *StreamWriter) prepareHeaderRoom() error {
	if sw.cfg.PageSize-sw.pageOff <= HeaderSize {
		return sw.padPageTail()
	}
	return nil
}

// prepareFragmentRoom ensures a header plus at least one payload byte fits;
// otherwise the remaining page tail is zero padded and a fresh page starts.
func (sw *StreamWriter) prepareFragmentRoom() error {
	if sw.cfg.PageSize-sw.pageOff <= HeaderSize {
		return sw.padPageTail()
	}
	return nil
}

// Close zero-pads the current page to its full size so the emitted stream is
// a sequence of complete physical pages. It implements io.Closer.
func (sw *StreamWriter) Close() error {
	return sw.padPageTail()
}

func (sw *StreamWriter) padPageTail() error {
	gap := sw.cfg.PageSize - sw.pageOff
	if gap <= 0 {
		sw.pageOff = 0
		return nil
	}
	if gap <= len(zeroFill) {
		if err := writeFull(sw.w, zeroFill[:gap]); err != nil {
			return err
		}
	} else {
		// Configured page sizes never exceed the compile-time default grid;
		// fall back to a fresh zero buffer for exotic configurations.
		zeros := make([]byte, gap)
		if err := writeFull(sw.w, zeros); err != nil {
			return err
		}
	}
	sw.pageOff = 0
	return nil
}

func writeFull(w io.Writer, p []byte) error {
	for len(p) > 0 {
		n, err := w.Write(p)
		if err != nil {
			return err
		}
		if n <= 0 {
			return io.ErrShortWrite
		}
		if n > len(p) {
			n = len(p)
		}
		p = p[n:]
	}
	return nil
}
