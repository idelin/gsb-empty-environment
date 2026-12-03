package dnstcp

import (
	"bytes"
	"encoding/binary"
	"errors"
	"io"
	"testing"
)

type oneByteReader struct {
	data []byte
}

func (r *oneByteReader) Read(p []byte) (int, error) {
	if len(r.data) == 0 {
		return 0, io.EOF
	}
	if len(p) == 0 {
		return 0, nil
	}
	p[0] = r.data[0]
	r.data = r.data[1:]
	return 1, nil
}

func TestFrameReassemblyAcrossByteBoundaries(t *testing.T) {
	frames := [][]byte{
		bytes.Repeat([]byte{0xAB}, 12),
		bytes.Repeat([]byte{0xCD}, 300),
		bytes.Repeat([]byte{0xEF}, 65535),
	}
	var buf bytes.Buffer
	fw := NewFrameWriter(&buf)
	for _, f := range frames {
		if err := fw.WriteFrame(f); err != nil {
			t.Fatalf("write frame: %v", err)
		}
	}

	// Feed the stream one byte at a time: half-packet reassembly must work.
	fr := NewFrameReader(&oneByteReader{data: append([]byte(nil), buf.Bytes()...)})
	for i, want := range frames {
		got, err := fr.ReadFrame()
		if err != nil {
			t.Fatalf("frame %d: %v", i, err)
		}
		if !bytes.Equal(got, want) {
			t.Fatalf("frame %d mismatch: got %d bytes, want %d", i, len(got), len(want))
		}
	}
	if _, err := fr.ReadFrame(); !errors.Is(err, io.EOF) {
		t.Fatalf("want EOF after stream end, got %v", err)
	}
}

func TestFrameCoalescedStickyStream(t *testing.T) {
	// Two frames written in a single underlying Write (sticky packets).
	a := bytes.Repeat([]byte{1}, 12)
	b := bytes.Repeat([]byte{2}, 40)
	var raw bytes.Buffer
	binary.Write(&raw, binary.BigEndian, uint16(len(a)))
	raw.Write(a)
	binary.Write(&raw, binary.BigEndian, uint16(len(b)))
	raw.Write(b)

	fr := NewFrameReader(bytes.NewReader(raw.Bytes()))
	got, err := fr.ReadFrame()
	if err != nil || !bytes.Equal(got, a) {
		t.Fatalf("first frame: %v", err)
	}
	got, err = fr.ReadFrame()
	if err != nil || !bytes.Equal(got, b) {
		t.Fatalf("second frame: %v", err)
	}
}

func TestFrameReaderRejectsShortMessage(t *testing.T) {
	raw := []byte{0x00, 0x05, 1, 2, 3, 4, 5}
	fr := NewFrameReader(bytes.NewReader(raw))
	_, err := fr.ReadFrame()
	if !errors.Is(err, ErrShortMessage) {
		t.Fatalf("want ErrShortMessage, got %v", err)
	}
}

func TestFrameWriterRejectsOutOfRange(t *testing.T) {
	fw := NewFrameWriter(io.Discard)
	if err := fw.WriteFrame(make([]byte, 11)); !errors.Is(err, ErrShortMessage) {
		t.Fatalf("short: want ErrShortMessage, got %v", err)
	}
	if err := fw.WriteFrame(make([]byte, 65536)); !errors.Is(err, ErrMessageTooLarge) {
		t.Fatalf("large: want ErrMessageTooLarge, got %v", err)
	}
}
