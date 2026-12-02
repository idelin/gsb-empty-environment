package rsocket

import (
	"errors"
	"testing"
)

func TestZeroCreditBackpressureAndFlush(t *testing.T) {
	p := newPair(t, 0, false)

	id, err := p.client.OpenRequestStream(2, nil, []byte("q"))
	if err != nil {
		t.Fatal(err)
	}
	p.pumpClientToServer(t)
	// As requester the client granted 2 peer-send credits.
	if credit, ok := p.client.StreamReceiveCredit(id); !ok || credit != 2 {
		t.Fatalf("client receive credit: %d ok=%v", credit, ok)
	}

	// Server side has 2 credits and uses them immediately.
	for i := 0; i < 2; i++ {
		if err := p.server.SendPayload(id, nil, []byte("d"), false); err != nil {
			t.Fatalf("credit payload %d: %v", i, err)
		}
	}
	credit, _ := p.server.StreamCredit(id)
	if credit != 0 {
		t.Fatalf("credit should be zero, got %d", credit)
	}

	// Third data payload must buffer, never over-send.
	if err := p.server.SendPayload(id, nil, []byte("buffered"), false); err != nil {
		t.Fatalf("buffer: %v", err)
	}
	buffered, _ := p.server.BufferedCount(id)
	if buffered != 1 || p.sw.count() != 2 {
		t.Fatalf("buffered=%d written=%d", buffered, p.sw.count())
	}

	// Client sends REQUEST_N; when the server receives it credit is added and
	// the buffered payload flushes exactly once.
	grant, _ := EncodeFrame(&RequestNFrame{StreamID: id, N: 1})
	if _, err := p.server.Handle(grant); err != nil {
		t.Fatal(err)
	}
	// The requester independently grants one more receive credit, matching
	// the third payload about to arrive.
	if err := p.client.Grant(id, 1); err != nil {
		t.Fatal(err)
	}
	buffered, _ = p.server.BufferedCount(id)
	if buffered != 0 || p.sw.count() != 3 {
		t.Fatalf("after grant buffered=%d written=%d", buffered, p.sw.count())
	}
	credit, _ = p.server.StreamCredit(id)
	if credit != 0 {
		t.Fatalf("credit after flush: %d", credit)
	}

	frames := p.pumpServerToClient(t)
	pf, ok := frames[len(frames)-1].(*PayloadFrame)
	if !ok || string(pf.Data) != "buffered" {
		t.Fatalf("flushed payload: %+v", frames[len(frames)-1])
	}
}

func TestRequestNOverflowGuard(t *testing.T) {
	p := newPair(t, 0, false)
	id, _ := p.client.OpenRequestChannel(0x7FFFFFFF, false, nil, nil)
	p.pumpClientToServer(t)
	credit, _ := p.server.StreamReceiveCredit(id)
	if credit != 0x7FFFFFFF {
		t.Fatalf("initial receive credit: %d", credit)
	}
	sendCredit, _ := p.server.StreamCredit(id)
	if sendCredit != 0x7FFFFFFF {
		t.Fatalf("initial channel send credit: %d", sendCredit)
	}

	grant, _ := EncodeFrame(&RequestNFrame{StreamID: id, N: 1})
	if _, err := p.server.Handle(grant); !errors.Is(err, ErrCreditOverflow) {
		t.Fatalf("overflow: %v", err)
	}
	credit, _ = p.server.StreamReceiveCredit(id)
	if credit != 0x7FFFFFFF {
		t.Fatalf("credit mutated after overflow: %d", credit)
	}

	zero, _ := EncodeFrame(&RequestNFrame{StreamID: id, N: 0})
	if _, err := p.server.Handle(zero); !errors.Is(err, ErrZeroRequestN) {
		t.Fatalf("zero request n: %v", err)
	}

	// Local Grant on a separate stream validates the receive side guard.
	otherID, _ := p.server.OpenRequestChannel(0x7FFFFFFF, false, nil, nil)
	if err := p.server.Grant(otherID, 1); !errors.Is(err, ErrCreditOverflow) {
		t.Fatalf("local grant overflow: %v", err)
	}
	if err := p.server.Grant(otherID, 0); !errors.Is(err, ErrZeroRequestN) {
		t.Fatalf("local grant zero: %v", err)
	}
}

func TestRemoteOversendRejected(t *testing.T) {
	p := newPair(t, 0, false)
	id, _ := p.client.OpenRequestChannel(1, false, nil, nil)
	p.pumpClientToServer(t)

	first, _ := EncodeFrame(&PayloadFrame{StreamID: id, Data: []byte("one")})
	second, _ := EncodeFrame(&PayloadFrame{StreamID: id, Data: []byte("two")})
	if _, err := p.server.Handle(first); err != nil {
		t.Fatal(err)
	}
	if _, err := p.server.Handle(second); !errors.Is(err, ErrNoCredit) {
		t.Fatalf("oversend: %v", err)
	}
}

func TestCreditConsumedOnlyByData(t *testing.T) {
	p := newPair(t, 0, false)
	id, _ := p.client.OpenRequestChannel(1, false, nil, nil)
	p.pumpClientToServer(t)

	if err := p.server.SendPayload(id, []byte("meta-only"), nil, false); err != nil {
		t.Fatalf("metadata only: %v", err)
	}
	credit, _ := p.server.StreamCredit(id)
	if credit != 1 {
		t.Fatalf("metadata must not consume credit, got %d", credit)
	}
	if err := p.server.SendPayload(id, nil, []byte("data"), true); err != nil {
		t.Fatalf("final data: %v", err)
	}
	if _, ok := p.server.StreamCredit(id); ok {
		t.Fatal("complete payload must remove stream")
	}
}

func TestRequestResponseSingleCredit(t *testing.T) {
	p := newPair(t, 0, false)
	id, _ := p.client.OpenRequestResponse(nil, []byte("q"))
	p.pumpClientToServer(t)
	credit, _ := p.server.StreamCredit(id)
	if credit != 1 {
		t.Fatalf("rr responder credit: %d", credit)
	}
	if err := p.server.SendPayload(id, nil, []byte("answer"), true); err != nil {
		t.Fatal(err)
	}
	if _, ok := p.server.StreamCredit(id); ok {
		t.Fatal("rr stream must be removed after complete")
	}
}

func TestBufferLimitAndCancel(t *testing.T) {
	p := newPair(t, 0, false)
	id, _ := p.client.OpenRequestStream(1, nil, nil)
	p.pumpClientToServer(t)

	// Spend the only credit, then fill the bounded backpressure buffer.
	if err := p.server.SendPayload(id, nil, []byte("first"), false); err != nil {
		t.Fatal(err)
	}
	limited, err := NewSession(Options{
		Role: RoleServer, Writer: &testWriter{}, MaxBufferedPayloads: 2,
	})
	if err != nil {
		t.Fatal(err)
	}
	if _, err := limited.Handle(mustEncode(t, &RequestStreamFrame{
		StreamID: 1, InitialN: 1,
	})); err != nil {
		t.Fatal(err)
	}
	if err := limited.SendPayload(1, nil, []byte("first"), false); err != nil {
		t.Fatal(err)
	}
	for i := 0; i < 2; i++ {
		if err := limited.SendPayload(1, nil, []byte("b"), false); err != nil {
			t.Fatalf("buffer slot %d: %v", i, err)
		}
	}
	if err := limited.SendPayload(1, nil, []byte("overflow"), false); !errors.Is(err, ErrBufferLimit) {
		t.Fatalf("buffer limit: %v", err)
	}

	if err := p.server.Cancel(id); err != nil {
		t.Fatal(err)
	}
	if p.server.ActiveStreams() != 0 {
		t.Fatal("cancel leaked stream state")
	}
}

func mustEncode(t *testing.T, f Frame) []byte {
	t.Helper()
	b, err := EncodeFrame(f)
	if err != nil {
		t.Fatal(err)
	}
	return b
}
