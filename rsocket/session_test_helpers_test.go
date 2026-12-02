package rsocket

import (
	"errors"
	"sync"
	"testing"
)

type testWriter struct {
	mu     sync.Mutex
	frames [][]byte
}

func (w *testWriter) Write(p []byte) (int, error) {
	w.mu.Lock()
	defer w.mu.Unlock()
	w.frames = append(w.frames, append([]byte(nil), p...))
	return len(p), nil
}

func (w *testWriter) drain() [][]byte {
	w.mu.Lock()
	defer w.mu.Unlock()
	out := w.frames
	w.frames = nil
	return out
}

func (w *testWriter) count() int {
	w.mu.Lock()
	defer w.mu.Unlock()
	return len(w.frames)
}

type testPair struct {
	client *Session
	server *Session
	cw     *testWriter
	sw     *testWriter
}

func newPair(t *testing.T, mtu int, lease bool) *testPair {
	t.Helper()
	cw, sw := &testWriter{}, &testWriter{}
	client, err := NewSession(Options{Role: RoleClient, Writer: cw, MTU: mtu, LeaseEnabled: lease})
	if err != nil {
		t.Fatal(err)
	}
	server, err := NewSession(Options{Role: RoleServer, Writer: sw, MTU: mtu, LeaseEnabled: lease})
	if err != nil {
		t.Fatal(err)
	}
	return &testPair{client: client, server: server, cw: cw, sw: sw}
}

func (p *testPair) pumpClientToServer(t *testing.T) []Frame {
	t.Helper()
	var assembled []Frame
	for _, wire := range p.cw.drain() {
		f, err := p.server.Handle(wire)
		if err != nil {
			t.Fatalf("server handle: %v", err)
		}
		if f != nil {
			assembled = append(assembled, f)
		}
	}
	return assembled
}

func (p *testPair) pumpServerToClient(t *testing.T) []Frame {
	t.Helper()
	var assembled []Frame
	for _, wire := range p.sw.drain() {
		f, err := p.client.Handle(wire)
		if err != nil {
			t.Fatalf("client handle: %v", err)
		}
		if f != nil {
			assembled = append(assembled, f)
		}
	}
	return assembled
}

func TestStreamIDAllocationParity(t *testing.T) {
	p := newPair(t, 0, false)

	id1, err := p.client.OpenRequestStream(4, nil, []byte("a"))
	if err != nil {
		t.Fatal(err)
	}
	id2, err := p.client.OpenRequestStream(4, nil, []byte("b"))
	if err != nil {
		t.Fatal(err)
	}
	if id1 != 1 || id2 != 3 || id2 <= id1 {
		t.Fatalf("client ids must be odd and increasing: %d %d", id1, id2)
	}

	sid1, err := p.server.OpenRequestStream(4, nil, []byte("x"))
	if err != nil {
		t.Fatal(err)
	}
	sid2, _ := p.server.OpenRequestStream(4, nil, []byte("y"))
	if sid1 != 2 || sid2 != 4 || sid2 <= sid1 {
		t.Fatalf("server ids must be even and increasing: %d %d", sid1, sid2)
	}

	other := &testWriter{}
	standalone, err := NewSession(Options{Role: RoleServer, Writer: other})
	if err != nil {
		t.Fatal(err)
	}
	for _, wire := range p.cw.drain() {
		if _, err := standalone.Handle(wire); err != nil {
			t.Fatal(err)
		}
	}
	if standalone.ActiveStreams() != 2 {
		t.Fatalf("server streams: %d", standalone.ActiveStreams())
	}
	credit, ok := standalone.StreamCredit(id1)
	if !ok || credit != 4 {
		t.Fatalf("responder initial send credit: %d ok=%v", credit, ok)
	}
}

func TestRemoteParityAndMonotonic(t *testing.T) {
	p := newPair(t, 0, false)

	// Client expects even remote ids; an odd id is illegal on its side.
	odd, _ := EncodeFrame(&RequestResponseFrame{StreamID: 3, Data: []byte("x")})
	if _, err := p.client.Handle(odd); !errors.Is(err, ErrIllegalStream) {
		t.Fatalf("client parity: %v", err)
	}

	// Server expects odd remote ids and strictly increasing values.
	first, _ := EncodeFrame(&RequestResponseFrame{StreamID: 3})
	second, _ := EncodeFrame(&RequestResponseFrame{StreamID: 5})
	backwards, _ := EncodeFrame(&RequestResponseFrame{StreamID: 1})
	if _, err := p.server.Handle(first); err != nil {
		t.Fatal(err)
	}
	if _, err := p.server.Handle(second); err != nil {
		t.Fatal(err)
	}
	if _, err := p.server.Handle(backwards); !errors.Is(err, ErrIllegalStream) {
		t.Fatalf("monotonic: %v", err)
	}

	// Stream id zero is illegal for interaction frames.
	zero, _ := EncodeFrame(&PayloadFrame{StreamID: 0})
	if _, err := p.server.Handle(zero); !errors.Is(err, ErrZeroStreamID) {
		t.Fatalf("zero id decode: %v", err)
	}
}

func TestRoleString(t *testing.T) {
	if RoleClient.String() != "client" || RoleServer.String() != "server" {
		t.Fatal("role string")
	}
}
