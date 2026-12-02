package rsocket

import (
	"sync"
	"testing"
)

func TestTerminalFramesReleaseStreams(t *testing.T) {
	p := newPair(t, 0, false)

	id, err := p.client.OpenRequestStream(2, nil, []byte("q"))
	if err != nil {
		t.Fatal(err)
	}
	p.pumpClientToServer(t)
	if p.server.ActiveStreams() != 1 {
		t.Fatalf("server stream: %d", p.server.ActiveStreams())
	}

	// Remote COMPLETE releases the client-side state mirror.
	complete := mustEncode(t, &PayloadFrame{StreamID: id, Complete: true})
	if _, err := p.server.Handle(complete); err != nil {
		t.Fatal(err)
	}
	if p.server.ActiveStreams() != 0 {
		t.Fatal("complete did not release server stream")
	}

	// ERROR on another stream also releases all associated state.
	id2, _ := p.client.OpenRequestResponse(nil, []byte("q2"))
	p.pumpClientToServer(t)
	errFrame := mustEncode(t, &ErrorFrame{StreamID: id2, Code: ErrCodeApplicationError})
	if _, err := p.server.Handle(errFrame); err != nil {
		t.Fatal(err)
	}
	if p.server.ActiveStreams() != 0 {
		t.Fatal("error did not release stream")
	}
}

func TestKeepaliveAutoResponse(t *testing.T) {
	p := newPair(t, 0, false)
	ka := mustEncode(t, &KeepaliveFrame{Respond: true, LastRcv: 99, Data: []byte("ka")})
	if _, err := p.server.Handle(ka); err != nil {
		t.Fatal(err)
	}
	if p.sw.count() != 1 {
		t.Fatalf("expected one keepalive response, got %d", p.sw.count())
	}
	frames := p.pumpServerToClient(t)
	resp := frames[0].(*KeepaliveFrame)
	if resp.Respond || resp.LastRcv != 99 || string(resp.Data) != "ka" {
		t.Fatalf("keepalive response mismatch: %+v", resp)
	}
}

func TestFragmentedSessionEndToEnd(t *testing.T) {
	p := newPair(t, 64, false)

	id1, err := p.client.OpenRequestChannel(3, false, nil, make([]byte, 500))
	if err != nil {
		t.Fatal(err)
	}
	id2, err := p.client.OpenRequestStream(5, nil, make([]byte, 400))
	if err != nil {
		t.Fatal(err)
	}

	assembled := p.pumpClientToServer(t)
	if len(assembled) != 2 {
		t.Fatalf("assembled frames: %d", len(assembled))
	}
	if p.server.Reassembler().Active() != 0 {
		t.Fatal("reassembly joiner leak after full frames")
	}
	if p.server.ActiveStreams() != 2 {
		t.Fatalf("server active streams: %d", p.server.ActiveStreams())
	}

	rc := assembled[0].(*RequestChannelFrame)
	rs := assembled[1].(*RequestStreamFrame)
	if rc.StreamID != id1 || len(rc.Data) != 500 || rc.InitialN != 3 {
		t.Fatalf("channel reassembly mismatch: %+v len=%d", rc, len(rc.Data))
	}
	if rs.StreamID != id2 || len(rs.Data) != 400 || rs.InitialN != 5 {
		t.Fatalf("stream reassembly mismatch: %+v len=%d", rs, len(rs.Data))
	}

	// Server responds under MTU fragmentation on both streams, interleaved.
	for i := 0; i < 3; i++ {
		if err := p.server.SendPayload(id1, nil, make([]byte, 200), i == 2); err != nil {
			t.Fatal(err)
		}
	}
	for i := 0; i < 2; i++ {
		if err := p.server.SendPayload(id2, nil, make([]byte, 150), i == 1); err != nil {
			t.Fatal(err)
		}
	}
	responses := p.pumpServerToClient(t)
	if len(responses) != 5 {
		t.Fatalf("reassembled payload frames: %d", len(responses))
	}
	if p.client.Reassembler().Active() != 0 || p.server.ActiveStreams() != 0 {
		t.Fatalf("leak: reassembler=%d streams=%d",
			p.client.Reassembler().Active(), p.server.ActiveStreams())
	}
}

func TestCancelDuringFragmentationReleasesJoiner(t *testing.T) {
	p := newPair(t, 64, false)
	id, _ := p.client.OpenRequestStream(4, nil, make([]byte, 500))

	// Feed only the first fragment, then cancel the partial stream.
	frag, _ := NewFragmenter(64)
	wires, err := frag.Fragment(&RequestStreamFrame{
		StreamID: id, InitialN: 4, Data: make([]byte, 500),
	})
	if err != nil {
		t.Fatal(err)
	}
	if _, err := p.server.Handle(wires[0]); err != nil {
		t.Fatal(err)
	}
	if p.server.Reassembler().Active() != 1 {
		t.Fatal("expected active joiner")
	}
	cancel := mustEncode(t, &CancelFrame{StreamID: id})
	if _, err := p.server.Handle(cancel); err != nil {
		t.Fatal(err)
	}
	if p.server.Reassembler().Active() != 0 || p.server.ActiveStreams() != 0 {
		t.Fatalf("cancel leak: joiners=%d streams=%d",
			p.server.Reassembler().Active(), p.server.ActiveStreams())
	}
}

func TestConcurrentSessionAccess(t *testing.T) {
	p := newPair(t, 0, false)
	id, _ := p.client.OpenRequestStream(100, nil, nil)
	p.pumpClientToServer(t)

	var wg sync.WaitGroup
	for i := 0; i < 8; i++ {
		wg.Add(1)
		go func() {
			defer wg.Done()
			grant := mustEncode(t, &RequestNFrame{StreamID: id, N: 1})
			_, _ = p.server.Handle(grant)
			_, _ = p.server.StreamCredit(id)
		}()
	}
	wg.Wait()
}

func TestCloseReleasesState(t *testing.T) {
	p := newPair(t, 64, false)
	_, _ = p.client.OpenRequestStream(2, nil, make([]byte, 300))
	if err := p.client.Close(); err != nil {
		t.Fatal(err)
	}
	if p.client.ActiveStreams() != 0 {
		t.Fatal("close must release streams")
	}
	if err := p.client.Cancel(99); err == nil {
		t.Fatal("closed session must reject frames")
	}
}
