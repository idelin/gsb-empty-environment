package rsocket

import (
	"errors"
	"testing"
)

func TestFragmentedPayloadWithMetadata(t *testing.T) {
	frag, _ := NewFragmenter(70)
	wires, err := frag.Fragment(&PayloadFrame{
		StreamID: 21,
		Metadata: make([]byte, 90),
		Data:     make([]byte, 90),
	})
	if err != nil {
		t.Fatal(err)
	}
	r := NewReassembler()
	var out Frame
	for _, w := range wires {
		out, err = r.Offer(w)
		if err != nil {
			t.Fatal(err)
		}
	}
	pf := out.(*PayloadFrame)
	if len(pf.Metadata) != 90 || len(pf.Data) != 90 {
		t.Fatalf("metadata/data reassembly: %d %d", len(pf.Metadata), len(pf.Data))
	}
	if r.Active() != 0 {
		t.Fatal("joiner leak")
	}
}

func TestConnectionFramesRequireStreamZero(t *testing.T) {
	s, _ := NewSession(Options{Role: RoleServer, Writer: &testWriter{}})

	setup, _ := EncodeFrame(&SetupFrame{})
	copy(setup[0:4], []byte{0, 0, 0, 1})
	if _, err := s.Handle(setup); !errors.Is(err, ErrNonZeroStreamID) {
		t.Fatalf("setup stream id: %v", err)
	}

	lease, _ := EncodeFrame(&LeaseFrame{TTLMillis: 1, Requests: 1})
	lease[3] = 2
	if _, err := s.Handle(lease); !errors.Is(err, ErrNonZeroStreamID) {
		t.Fatalf("lease stream id: %v", err)
	}
}

func TestZeroInitialNRejected(t *testing.T) {
	p := newPair(t, 0, false)

	rs, _ := EncodeFrame(&RequestStreamFrame{StreamID: 1, InitialN: 0})
	if _, err := p.server.Handle(rs); !errors.Is(err, ErrZeroRequestN) {
		t.Fatalf("rs zero initial n: %v", err)
	}
	rc, _ := EncodeFrame(&RequestChannelFrame{StreamID: 3, InitialN: 0})
	if _, err := p.server.Handle(rc); !errors.Is(err, ErrZeroRequestN) {
		t.Fatalf("rc zero initial n: %v", err)
	}

	if _, err := p.client.OpenRequestStream(0, nil, nil); !errors.Is(err, ErrZeroRequestN) {
		t.Fatalf("local rs zero n: %v", err)
	}
	if _, err := p.client.OpenRequestChannel(0, false, nil, nil); !errors.Is(err, ErrZeroRequestN) {
		t.Fatalf("local rc zero n: %v", err)
	}
}

func TestErrorAndCancelCleanup(t *testing.T) {
	p := newPair(t, 64, false)
	id, _ := p.client.OpenRequestStream(2, nil, make([]byte, 200))

	// Partial fragment leaves a joiner on the server.
	frag, _ := NewFragmenter(64)
	wires, _ := frag.Fragment(&RequestStreamFrame{
		StreamID: id, InitialN: 2, Data: make([]byte, 200),
	})
	if _, err := p.server.Handle(wires[0]); err != nil {
		t.Fatal(err)
	}

	errWire := mustEncode(t, &ErrorFrame{StreamID: id, Code: ErrCodeCanceled})
	if _, err := p.server.Handle(errWire); err != nil {
		t.Fatal(err)
	}
	if p.server.Reassembler().Active() != 0 || p.server.ActiveStreams() != 0 {
		t.Fatalf("error cleanup leak: joiners=%d streams=%d",
			p.server.Reassembler().Active(), p.server.ActiveStreams())
	}

	other := newPair(t, 0, false)
	id2, _ := other.client.OpenRequestResponse(nil, nil)
	if err := other.client.Cancel(id2); err != nil {
		t.Fatal(err)
	}
	if other.client.ActiveStreams() != 0 {
		t.Fatal("cancel did not release client stream")
	}
}

func TestUnknownStreamRequestNAndPayload(t *testing.T) {
	p := newPair(t, 0, false)
	rn := mustEncode(t, &RequestNFrame{StreamID: 99, N: 1})
	if _, err := p.server.Handle(rn); !errors.Is(err, ErrUnknownStream) {
		t.Fatalf("request n unknown: %v", err)
	}
	pl := mustEncode(t, &PayloadFrame{StreamID: 99, Data: []byte("x")})
	if _, err := p.server.Handle(pl); !errors.Is(err, ErrUnknownStream) {
		t.Fatalf("payload unknown: %v", err)
	}
}
