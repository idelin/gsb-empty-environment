package h2state_test

import (
	"errors"
	"testing"

	"prescreen.local/ps-234535a0f1/h2state"
)

func TestTrailerHeadersAndClosedWindowUpdate(t *testing.T) {
	srv := newServer()
	if err := srv.Handle(h2state.HeadersFrame(1, make([]byte, 5), false, true)); err != nil {
		t.Fatalf("initial HEADERS: %v", err)
	}
	st, _ := srv.Stream(1)

	// Trailer HEADERS without END_STREAM must leave the stream open.
	if err := srv.Handle(h2state.HeadersFrame(1, make([]byte, 5), false, true)); err != nil {
		t.Fatalf("trailer HEADERS: %v", err)
	}
	if st.State() != h2state.StateOpen {
		t.Fatalf("state = %s, want open", st.State())
	}

	// Trailer HEADERS with END_STREAM half-closes the remote side.
	if err := srv.Handle(h2state.HeadersFrame(1, make([]byte, 5), true, true)); err != nil {
		t.Fatalf("final trailer: %v", err)
	}
	if st.State() != h2state.StateHalfClosedRemote {
		t.Fatalf("state = %s, want half-closed-remote", st.State())
	}

	// WINDOW_UPDATE in half-closed-remote is still legal.
	if err := srv.Handle(h2state.WindowUpdateFrame(1, 100)); err != nil {
		t.Fatalf("WINDOW_UPDATE half-closed: %v", err)
	}

	// RST_STREAM closes the stream; a later WINDOW_UPDATE is a stream error.
	if err := srv.Handle(h2state.RSTStreamFrame(1, h2state.ErrCodeCancel)); err != nil {
		t.Fatalf("RST_STREAM: %v", err)
	}
	err := srv.Handle(h2state.WindowUpdateFrame(1, 1))
	wantStreamErr(t, err, h2state.ErrCodeStreamClosed)

	// HEADERS on a closed stream is likewise a stream-level STREAM_CLOSED.
	err = srv.Handle(h2state.HeadersFrame(1, make([]byte, 5), false, true))
	wantStreamErr(t, err, h2state.ErrCodeStreamClosed)
}

func TestContinuationWithSplitFrames(t *testing.T) {
	srv := newServer()
	// HEADERS + two CONTINUATION frames form one valid header block.
	if err := srv.Handle(h2state.HeadersFrame(1, make([]byte, 5), false, false)); err != nil {
		t.Fatalf("HEADERS: %v", err)
	}
	if err := srv.Handle(h2state.ContinuationFrame(1, []byte("b"), false)); err != nil {
		t.Fatalf("CONTINUATION 1: %v", err)
	}
	if err := srv.Handle(h2state.ContinuationFrame(1, []byte("c"), true)); err != nil {
		t.Fatalf("CONTINUATION 2: %v", err)
	}
	// A new stream can start only after END_HEADERS, and ids stay monotonic.
	if err := srv.Handle(h2state.HeadersFrame(3, make([]byte, 5), true, true)); err != nil {
		t.Fatalf("next HEADERS: %v", err)
	}
	st, _ := srv.Stream(3)
	if st.State() != h2state.StateHalfClosedRemote {
		t.Fatalf("state = %s, want half-closed-remote", st.State())
	}
}

func TestGoAwayLastStreamIDDefaults(t *testing.T) {
	srv := newServer()
	if srv.GoAwayLastStreamID() != -1 {
		t.Fatalf("default last id = %d, want -1", srv.GoAwayLastStreamID())
	}
	// GOAWAY before any processed stream advertises 0 (no streams processed).
	if err := srv.Handle(h2state.GoAwayFrame(0, h2state.ErrCodeNoError, nil)); err != nil {
		t.Fatalf("GOAWAY: %v", err)
	}
	if srv.GoAwayLastStreamID() != 0 {
		t.Fatalf("last id = %d, want 0", srv.GoAwayLastStreamID())
	}
	// Stream 1 is now beyond the boundary and must be refused.
	err := srv.Handle(h2state.HeadersFrame(1, []byte("block"), false, true))
	wantConnErr(t, err, h2state.ErrCodeProtocol)
}

func TestPushPromiseValidation(t *testing.T) {
	// Only client roles accept PUSH_PROMISE.
	srv := newServer()
	if err := srv.Handle(h2state.HeadersFrame(1, []byte("block"), false, true)); err != nil {
		t.Fatalf("HEADERS: %v", err)
	}
	payload := append([]byte{0, 0, 0, 2}, []byte("push")...)
	push := &h2state.RawFrame{
		Type: h2state.FramePushPromise, StreamID: 1,
		Flags: h2state.FlagEndHeaders, Payload: payload,
	}
	err := srv.Handle(push)
	wantConnErr(t, err, h2state.ErrCodeProtocol)

	// A valid PUSH_PROMISE reserves an even, increasing stream id.
	cli := newClient()
	// Promised id 2 collides with the existing stream; use 4 instead.
	payload4 := append([]byte{0, 0, 0, 4}, []byte("push")...)
	push4 := &h2state.RawFrame{
		Type: h2state.FramePushPromise, StreamID: 1,
		Flags: h2state.FlagEndHeaders, Payload: payload4,
	}
	// PUSH_PROMISE must ride an existing client-initiated (odd) stream.
	parent, err := cli.OpenStream(h2state.Priority{})
	if err != nil {
		t.Fatalf("open parent: %v", err)
	}
	push4.StreamID = parent.ID
	if err := cli.Handle(push4); err != nil {
		t.Fatalf("PUSH_PROMISE: %v", err)
	}
	reserved2, ok2 := cli.Stream(4)
	if !ok2 || reserved2.State() != h2state.StateReservedRemote {
		t.Fatalf("reserved stream state = %+v ok=%v", reserved2, ok2)
	}
}

func TestResetUnknownStream(t *testing.T) {
	cli := newClient()
	if _, err := cli.Reset(42, h2state.ErrCodeCancel); err == nil {
		t.Fatal("reset of unknown stream must fail")
	} else {
		var se *h2state.StateError
		if !errors.As(err, &se) {
			t.Fatalf("error = %v, want StateError", err)
		}
	}
}

func TestMalformedSettingsAndPing(t *testing.T) {
	c := newClient()
	// SETTINGS payload length that is not a multiple of 6.
	bad := &h2state.RawFrame{Type: h2state.FrameSettings, Payload: []byte{1, 2, 3}}
	wantConnErr(t, c.Handle(bad), h2state.ErrCodeFrameSize)

	// PING must be exactly 8 bytes.
	badPing := &h2state.RawFrame{Type: h2state.FramePing, Payload: []byte{1, 2}}
	wantConnErr(t, c.Handle(badPing), h2state.ErrCodeFrameSize)
	_ = c.DrainPending()

	// A valid PING is answered with an ACK in the pending queue.
	if err := c.Handle(h2state.PingFrame([8]byte{9}, false)); err != nil {
		t.Fatalf("PING: %v", err)
	}
	types := drainTypes(c)
	if len(types) != 1 || types[0] != h2state.FramePing {
		t.Fatalf("pending = %v, want PING ACK", types)
	}
}

func TestPaddedDataAndPaddingErrors(t *testing.T) {
	srv := newServer()
	if err := srv.Handle(h2state.HeadersFrame(1, []byte("block"), false, true)); err != nil {
		t.Fatalf("HEADERS: %v", err)
	}
	// Padded DATA: 1 pad-length byte + 4 content bytes + 2 padding bytes.
	payload := []byte{2, 'a', 'b', 'c', 'd', 0, 0}
	padded := &h2state.RawFrame{
		Type: h2state.FrameData, StreamID: 1,
		Flags: h2state.FlagPadded, Payload: payload,
	}
	if err := srv.Handle(padded); err != nil {
		t.Fatalf("padded DATA: %v", err)
	}
	st, _ := srv.Stream(1)
	if st.RecvWindow() != h2state.DefaultWindowSize-4 {
		t.Fatalf("recv window = %d, padding must not count as data", st.RecvWindow())
	}

	// Padding length equal to payload is a protocol stream error.
	bad := &h2state.RawFrame{
		Type: h2state.FrameData, StreamID: 1,
		Flags: h2state.FlagPadded, Payload: []byte{1},
	}
	err := srv.Handle(bad)
	wantStreamErr(t, err, h2state.ErrCodeProtocol)
}
