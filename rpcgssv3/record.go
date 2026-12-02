package rpcgssv3

import (
	"encoding/binary"
	"fmt"
	"io"
)

// ONC RPC Record Marking (RFC 5531 section 3.3 / RFC 1831).
const (
	// RecordLastFlag is the high bit of the 32-bit fragment header: set on
	// the final fragment of a record.
	RecordLastFlag uint32 = 0x80000000

	// RecordLengthMask selects the low 31 bits carrying the fragment length.
	RecordLengthMask uint32 = 0x7fffffff

	// DefaultMaxMessageBytes is the default reassembled-record cap (16 MiB).
	DefaultMaxMessageBytes = 16 << 20

	// DefaultFragmentSize is used by FrameRecord when no chunk size is given.
	DefaultFragmentSize = 1024
)

// FramePolicy bounds Record Marking reassembly. Zero values are replaced with
// safe defaults by withDefaults.
type FramePolicy struct {
	// MaxMessageBytes caps the total reassembled record length.
	MaxMessageBytes int

	// MaxFragmentBytes caps a single declared fragment length. Zero means the
	// MaxMessageBytes limit applies.
	MaxFragmentBytes int
}

func (p FramePolicy) withDefaults() FramePolicy {
	if p.MaxMessageBytes <= 0 {
		p.MaxMessageBytes = DefaultMaxMessageBytes
	}
	if p.MaxFragmentBytes <= 0 || p.MaxFragmentBytes > p.MaxMessageBytes {
		p.MaxFragmentBytes = p.MaxMessageBytes
	}
	return p
}

// SplitFragmentHeader decodes a 32-bit Record Marking header into the
// last-fragment flag and the 31-bit fragment length.
func SplitFragmentHeader(header uint32) (last bool, length uint32) {
	return header&RecordLastFlag != 0, header & RecordLengthMask
}

// RecordAssembler reassembles ONE ONC RPC record from a sequence of Record
// Marking fragments. It is safe for a single goroutine; create one per
// transport connection/record stream or guard externally.
//
// The assembler fails closed on the zero-length non-last fragment slow
// exhaustion vector, fragment/policy overruns and length mismatches.
type RecordAssembler struct {
	policy    FramePolicy
	buf       []byte
	fragments int
}

// NewRecordAssembler creates an assembler using policy (defaults applied).
func NewRecordAssembler(policy FramePolicy) *RecordAssembler {
	return &RecordAssembler{policy: policy.withDefaults()}
}

// Reset discards any partially reassembled record.
func (a *RecordAssembler) Reset() {
	a.buf = nil
	a.fragments = 0
}

// Buffered returns the number of bytes accumulated for the current record.
func (a *RecordAssembler) Buffered() int { return len(a.buf) }

// FragmentCount returns the number of fragments fed for the current record.
func (a *RecordAssembler) FragmentCount() int { return a.fragments }

// Feed consumes one fragment. header is the raw 32-bit big-endian fragment
// header value and payload must be exactly the declared fragment bytes.
// When the last fragment is processed the complete reassembled record is
// returned and the assembler resets for the next record; otherwise it returns
// nil record with nil error.
func (a *RecordAssembler) Feed(header uint32, payload []byte) ([]byte, error) {
	last, length := SplitFragmentHeader(header)

	// Slow memory-exhaustion / progress attack: a non-last fragment must
	// carry at least one byte.
	if !last && length == 0 {
		return nil, fmt.Errorf("%w: fragment #%d header=0x%08x",
			ErrZeroLengthFragment, a.fragments+1, header)
	}
	if uint64(len(payload)) != uint64(length) {
		return nil, fmt.Errorf("%w: declared=%d actual=%d",
			ErrFragmentLengthMismatch, length, len(payload))
	}
	if int(length) > a.policy.MaxFragmentBytes {
		return nil, fmt.Errorf("%w: length=%d limit=%d",
			ErrFragmentTooLarge, length, a.policy.MaxFragmentBytes)
	}
	if uint64(len(a.buf))+uint64(length) > uint64(a.policy.MaxMessageBytes) {
		return nil, fmt.Errorf("%w: accumulated=%d plus fragment=%d exceeds %d",
			ErrMessageTooLarge, len(a.buf), length, a.policy.MaxMessageBytes)
	}

	a.buf = append(a.buf, payload...)
	a.fragments++

	if last {
		record := a.buf
		if record == nil {
			record = []byte{}
		}
		a.buf = nil
		a.fragments = 0
		return record, nil
	}
	return nil, nil
}

// ReadRecord reads exactly one Record Marking framed record from r. A clean
// end-of-stream with no header bytes returns io.EOF unwrapped; a partial
// header returns io.ErrUnexpectedEOF.
func ReadRecord(r io.Reader, policy FramePolicy) ([]byte, error) {
	assembler := NewRecordAssembler(policy)
	headerBytes := make([]byte, 4)
	for {
		if _, err := io.ReadFull(r, headerBytes); err != nil {
			return nil, err
		}
		header := binary.BigEndian.Uint32(headerBytes)
		last, length := SplitFragmentHeader(header)

		if !last && length == 0 {
			return nil, fmt.Errorf("%w: header=0x%08x", ErrZeroLengthFragment, header)
		}
		// Enforce the per-fragment cap before allocating the payload buffer so
		// a malicious declared length cannot drive a large allocation.
		if int(length) > assembler.policy.MaxFragmentBytes {
			return nil, fmt.Errorf("%w: length=%d limit=%d",
				ErrFragmentTooLarge, length, assembler.policy.MaxFragmentBytes)
		}

		payload := make([]byte, length)
		if _, err := io.ReadFull(r, payload); err != nil {
			return nil, err
		}
		record, err := assembler.Feed(header, payload)
		if err != nil {
			return nil, err
		}
		if record != nil {
			return record, nil
		}
	}
}

// FrameRecord segments record into Record Marking fragments of at most
// fragmentSize payload bytes and returns the concatenated framed byte stream.
// A non-positive fragmentSize selects DefaultFragmentSize. An empty record is
// emitted as a single last-fragment with length zero.
func FrameRecord(record []byte, fragmentSize int) []byte {
	if fragmentSize <= 0 {
		fragmentSize = DefaultFragmentSize
	}
	var out []byte
	if len(record) == 0 {
		var header [4]byte
		binary.BigEndian.PutUint32(header[:], RecordLastFlag)
		return append(out, header[:]...)
	}
	for offset := 0; offset < len(record); offset += fragmentSize {
		end := offset + fragmentSize
		if end > len(record) {
			end = len(record)
		}
		chunk := record[offset:end]
		headerValue := uint32(len(chunk))
		if end == len(record) {
			headerValue |= RecordLastFlag
		}
		var header [4]byte
		binary.BigEndian.PutUint32(header[:], headerValue)
		out = append(out, header[:]...)
		out = append(out, chunk...)
	}
	return out
}

// WriteRecord frames record and writes it to w in a single Write call per
// fragment header+payload (writes may be short; callers using net.Conn get
// full writes via the io.Writer contract of the connection).
func WriteRecord(w io.Writer, record []byte, fragmentSize int) error {
	framed := FrameRecord(record, fragmentSize)
	_, err := w.Write(framed)
	return err
}
