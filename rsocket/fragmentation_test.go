package rsocket

import (
	"errors"
	"testing"
)

func decodeWires(t *testing.T, wires [][]byte) []Frame {
	t.Helper()
	out := make([]Frame, 0, len(wires))
	for _, w := range wires {
		f, h, err := DecodeFrame(w)
		if err != nil {
			t.Fatalf("decode fragment: %v", err)
		}
		if h.HasFollows() && h.Type != TypePayload &&
			h.Type != TypeRequestResponse && h.Type != TypeRequestStream &&
			h.Type != TypeRequestChannel {
			t.Fatalf("illegal follows on type %d", h.Type)
		}
		out = append(out, f)
	}
	return out
}

func TestFragmentSingleFrame(t *testing.T) {
	frag, err := NewFragmenter(512)
	if err != nil {
		t.Fatal(err)
	}
	f := &PayloadFrame{StreamID: 9, Metadata: []byte("m"), Data: []byte("d")}
	wires, err := frag.Fragment(f)
	if err != nil {
		t.Fatal(err)
	}
	if len(wires) != 1 || len(wires[0]) > 512 {
		t.Fatalf("expected single frame <= mtu, got %d", len(wires))
	}
	r := NewReassembler()
	got, err := r.Offer(wires[0])
	if err != nil || got == nil {
		t.Fatalf("reassemble: %v %v", got, err)
	}
	pf := got.(*PayloadFrame)
	if string(pf.Metadata) != "m" || string(pf.Data) != "d" || pf.StreamID != 9 {
		t.Fatalf("payload mismatch: %+v", pf)
	}
}

func TestFragmentEmptyAndTightMTU(t *testing.T) {
	frag, _ := NewFragmenter(minMTU)

	empty, err := frag.Fragment(&PayloadFrame{StreamID: 1, Complete: true})
	if err != nil {
		t.Fatal(err)
	}
	if len(empty) != 1 {
		t.Fatalf("empty payload should be one frame, got %d", len(empty))
	}
	got, err := NewReassembler().Offer(empty[0])
	if err != nil || got == nil {
		t.Fatalf("empty reassembly: %v %v", got, err)
	}
	if !got.(*PayloadFrame).Complete {
		t.Fatal("complete flag lost on single empty payload")
	}

	// MTU exactly at the minimum still makes progress every fragment.
	tight, err := frag.Fragment(&RequestResponseFrame{
		StreamID: 3, Data: make([]byte, 500),
	})
	if err != nil {
		t.Fatal(err)
	}
	r := NewReassembler()
	var assembled Frame
	for _, w := range tight {
		if len(w) > minMTU {
			t.Fatalf("fragment exceeds mtu: %d", len(w))
		}
		assembled, err = r.Offer(w)
		if err != nil {
			t.Fatal(err)
		}
	}
	if assembled == nil || len(assembled.(*RequestResponseFrame).Data) != 500 {
		t.Fatal("tight mtu reassembly failed")
	}
}

func TestFragmentMTUSplitting(t *testing.T) {
	const mtu = 80
	frag, _ := NewFragmenter(mtu)
	data := make([]byte, 400)
	for i := range data {
		data[i] = byte(i)
	}
	f := &RequestStreamFrame{StreamID: 11, InitialN: 8, Data: data}
	wires, err := frag.Fragment(f)
	if err != nil {
		t.Fatal(err)
	}
	if len(wires) < 2 {
		t.Fatalf("expected multiple fragments, got %d", len(wires))
	}
	decoded := decodeWires(t, wires)
	first := decoded[0].(*RequestStreamFrame)
	if first.StreamID != 11 || first.InitialN != 8 || first.Data == nil {
		t.Fatalf("first fragment mismatch: %+v", first)
	}
	for i, w := range wires {
		if len(w) > mtu {
			t.Fatalf("fragment %d exceeds mtu: %d", i, len(w))
		}
	}
	for i, w := range wires[:len(wires)-1] {
		if _, h, _ := DecodeFrame(w); !h.HasFollows() {
			t.Fatalf("fragment %d missing follows", i)
		}
	}
	if _, h, _ := DecodeFrame(wires[len(wires)-1]); h.HasFollows() {
		t.Fatal("final fragment must not have follows")
	}

	r := NewReassembler()
	var assembled Frame
	for _, w := range wires {
		assembled, err = r.Offer(w)
		if err != nil {
			t.Fatalf("offer: %v", err)
		}
	}
	if assembled == nil || r.Active() != 0 {
		t.Fatalf("reassembly incomplete, active=%d", r.Active())
	}
	rs := assembled.(*RequestStreamFrame)
	if rs.InitialN != 8 || len(rs.Data) != 400 {
		t.Fatalf("assembled mismatch: n=%d data=%d", rs.InitialN, len(rs.Data))
	}
	for i, b := range rs.Data {
		if b != byte(i) {
			t.Fatalf("data corruption at %d", i)
		}
	}
}

func TestFragmentMetadataAcrossFragments(t *testing.T) {
	const mtu = 80
	frag, _ := NewFragmenter(mtu)
	meta := make([]byte, 150)
	for i := range meta {
		meta[i] = 0xAA
	}
	data := make([]byte, 120)
	for i := range data {
		data[i] = 0xBB
	}
	f := &PayloadFrame{StreamID: 13, Complete: true, Metadata: meta, Data: data}
	wires, err := frag.Fragment(f)
	if err != nil {
		t.Fatal(err)
	}

	r := NewReassembler()
	var assembled Frame
	for _, w := range wires {
		assembled, err = r.Offer(w)
		if err != nil {
			t.Fatalf("offer: %v", err)
		}
	}
	pf := assembled.(*PayloadFrame)
	if len(pf.Metadata) != 150 || len(pf.Data) != 120 || !pf.Complete {
		t.Fatalf("assembled: meta=%d data=%d complete=%v",
			len(pf.Metadata), len(pf.Data), pf.Complete)
	}
}

func TestInterleavedStreamsReassembly(t *testing.T) {
	frag, _ := NewFragmenter(70)
	w1, err := frag.Fragment(&RequestChannelFrame{
		StreamID: 1, InitialN: 4, Data: make([]byte, 300),
	})
	if err != nil {
		t.Fatal(err)
	}
	w2, err := frag.Fragment(&RequestChannelFrame{
		StreamID: 2, InitialN: 6, Complete: true, Data: make([]byte, 250),
	})
	if err != nil {
		t.Fatal(err)
	}

	r := NewReassembler()
	var done1, done2 Frame
	i, j := 0, 0
	for i < len(w1) || j < len(w2) {
		if i < len(w1) {
			done1, err = r.Offer(w1[i])
			if err != nil {
				t.Fatalf("stream1: %v", err)
			}
			i++
		}
		if j < len(w2) {
			done2, err = r.Offer(w2[j])
			if err != nil {
				t.Fatalf("stream2: %v", err)
			}
			j++
		}
		if i < len(w1) || j < len(w2) {
			if r.Active() != 2 && i < len(w1) && j < len(w2) {
				t.Fatalf("expected two active joiners, got %d", r.Active())
			}
		}
	}
	if done1 == nil || done2 == nil {
		t.Fatal("interleaved reassembly did not complete")
	}
	rc1 := done1.(*RequestChannelFrame)
	rc2 := done2.(*RequestChannelFrame)
	if rc1.StreamID != 1 || rc1.InitialN != 4 || len(rc1.Data) != 300 {
		t.Fatalf("stream1 mismatch: %+v", rc1)
	}
	if rc2.StreamID != 2 || rc2.InitialN != 6 || !rc2.Complete || len(rc2.Data) != 250 {
		t.Fatalf("stream2 mismatch: %+v", rc2)
	}
	if r.Active() != 0 {
		t.Fatalf("joiner leak: %d", r.Active())
	}
}

func TestFragmentValidation(t *testing.T) {
	if _, err := NewFragmenter(8); !errors.Is(err, ErrMTUTooSmall) {
		t.Fatalf("mtu: %v", err)
	}
	frag, _ := NewFragmenter(128)
	if _, err := frag.Fragment(&KeepaliveFrame{}); err == nil {
		t.Fatal("keepalive must not be fragmentable")
	}
	bigMeta := make([]byte, maxMetadataLen)
	if _, err := frag.Fragment(&PayloadFrame{StreamID: 1, Metadata: bigMeta}); !errors.Is(err, ErrMetadataTooLarge) {
		t.Fatalf("metadata limit: %v", err)
	}
}

func TestReassemblyTruncationError(t *testing.T) {
	frag, _ := NewFragmenter(70)
	wires, err := frag.Fragment(&PayloadFrame{StreamID: 3, Data: make([]byte, 300)})
	if err != nil {
		t.Fatal(err)
	}
	r := NewReassembler()
	if _, err := r.Offer(wires[0]); err != nil {
		t.Fatal(err)
	}
	// A new initiator on the same stream while a join is active is illegal.
	foreign, _ := EncodeFrame(&RequestResponseFrame{StreamID: 3, Data: []byte("x")})
	if _, err := r.Offer(foreign); !errors.Is(err, ErrReassembly) {
		t.Fatalf("expected reassembly error, got %v", err)
	}
	if r.Has(3) {
		t.Fatal("failed joiner must be removed")
	}
}
