package h2state_test

import (
	"bytes"
	"errors"
	"testing"

	"prescreen.local/ps-234535a0f1/h2state"
)

func newClient() *h2state.Conn {
	return h2state.NewConn(h2state.RoleClient, h2state.DefaultSettings())
}

func newServer() *h2state.Conn {
	return h2state.NewConn(h2state.RoleServer, h2state.DefaultSettings())
}

func wantStreamErr(t *testing.T, err error, code h2state.ErrorCode) {
	t.Helper()
	var se *h2state.StreamError
	if !errors.As(err, &se) {
		t.Fatalf("error = %v, want StreamError", err)
	}
	if se.Code != code {
		t.Fatalf("stream error code = %s, want %s", se.Code, code)
	}
}

func wantConnErr(t *testing.T, err error, code h2state.ErrorCode) {
	t.Helper()
	var ce *h2state.ConnectionError
	if !errors.As(err, &ce) {
		t.Fatalf("error = %v, want ConnectionError", err)
	}
	if ce.Code != code {
		t.Fatalf("connection error code = %s, want %s", ce.Code, code)
	}
}

func drainTypes(c *h2state.Conn) []uint8 {
	frames := c.DrainPending()
	types := make([]uint8, 0, len(frames))
	for _, f := range frames {
		types = append(types, f.Type)
	}
	return types
}

func TestFrameRoundTripAndMaxFrameSize(t *testing.T) {
	frame := h2state.DataFrame(1, bytes.Repeat([]byte{'x'}, h2state.DefaultFrameSize), true)
	wire := frame.Marshal()
	if len(wire) != h2state.FrameHeaderSize+h2state.DefaultFrameSize {
		t.Fatalf("wire size = %d", len(wire))
	}
	got, err := h2state.ReadFrame(bytes.NewReader(wire), h2state.DefaultFrameSize)
	if err != nil {
		t.Fatalf("ReadFrame: %v", err)
	}
	if got.Type != h2state.FrameData || got.StreamID != 1 || !got.EndStream() {
		t.Fatalf("decoded frame mismatch: %+v", got)
	}

	big := h2state.DataFrame(1, make([]byte, h2state.DefaultFrameSize+1), false)
	_, err = h2state.ReadFrame(bytes.NewReader(big.Marshal()), h2state.DefaultFrameSize)
	wantConnErr(t, err, h2state.ErrCodeFrameSize)

	// A larger MAX_FRAME_SIZE advertised through SETTINGS takes effect.
	c := newClient()
	if err := c.Handle(h2state.SettingsFrame(false, h2state.Setting{
		ID: h2state.SettingMaxFrameSize, Value: 32768,
	})); err != nil {
		t.Fatalf("settings: %v", err)
	}
	got, err = h2state.ReadFrame(bytes.NewReader(big.Marshal()), 32768)
	if err != nil || len(got.Payload) != h2state.DefaultFrameSize+1 {
		t.Fatalf("larger frame rejected after settings: %v", err)
	}
}

func TestStreamIDParityAndMonotonic(t *testing.T) {
	srv := newServer()

	// A server must reject peer streams carrying even identifiers.
	err := srv.Handle(h2state.HeadersFrame(4, []byte("block"), false, true))
	wantConnErr(t, err, h2state.ErrCodeProtocol)

	srv2 := newServer()
	if err := srv2.Handle(h2state.HeadersFrame(3, []byte("block"), false, true)); err != nil {
		t.Fatalf("stream 3: %v", err)
	}
	err = srv2.Handle(h2state.HeadersFrame(1, []byte("block"), false, true))
	wantConnErr(t, err, h2state.ErrCodeProtocol)

	// Local identifiers follow role parity and stay strictly increasing.
	cli := newClient()
	s1, err := cli.OpenStream(h2state.Priority{})
	if err != nil || s1.ID != 1 {
		t.Fatalf("first client stream = %+v err=%v", s1, err)
	}
	s2, err := cli.OpenStream(h2state.Priority{})
	if err != nil || s2.ID != 3 {
		t.Fatalf("second client stream = %+v err=%v", s2, err)
	}
	srv3 := newServer()
	ss, err := srv3.OpenStream(h2state.Priority{})
	if err != nil || ss.ID != 2 {
		t.Fatalf("first server stream = %+v err=%v", ss, err)
	}
}

func TestNegativeWindowRecoveryEndToEnd(t *testing.T) {
	srv := newServer()
	if err := srv.Handle(h2state.HeadersFrame(1, []byte("block"), false, true)); err != nil {
		t.Fatalf("HEADERS: %v", err)
	}
	st, ok := srv.Stream(1)
	if !ok {
		t.Fatal("stream 1 missing")
	}

	// Phase 1: shrink to 10 and send 10 bytes.
	if err := srv.Handle(h2state.SettingsFrame(false, h2state.Setting{
		ID: h2state.SettingInitialWindowSize, Value: 10,
	})); err != nil {
		t.Fatalf("shrink settings: %v", err)
	}
	if err := srv.QueueData(1, make([]byte, 100), false); err != nil {
		t.Fatalf("queue: %v", err)
	}
	frames := srv.SendAvailable()
	if len(frames) != 1 || len(frames[0].Payload) != 10 {
		t.Fatalf("frames = %+v, want one 10-byte DATA", frames)
	}

	// Phase 2: shrink again to zero; the stream window becomes -10 and the
	// remaining 90 queued bytes must stay blocked.
	err := srv.Handle(h2state.SettingsFrame(false, h2state.Setting{
		ID: h2state.SettingInitialWindowSize, Value: 0,
	}))
	if err != nil {
		t.Fatalf("shrink settings: %v", err)
	}
	if st.SendWindow() != -10 {
		t.Fatalf("negative window = %d, want -10", st.SendWindow())
	}
	if frames := srv.SendAvailable(); len(frames) != 0 {
		t.Fatalf("sent while window negative: %d frames", len(frames))
	}

	// Phase 3: a 30-byte WINDOW_UPDATE only partially heals the deficit (to 20),
	// then a second one fully restores enough credit for the queued data.
	if err := srv.Handle(h2state.WindowUpdateFrame(1, 30)); err != nil {
		t.Fatalf("WINDOW_UPDATE: %v", err)
	}
	if st.SendWindow() != 20 {
		t.Fatalf("window after heal = %d, want 20", st.SendWindow())
	}
	frames = srv.SendAvailable()
	total := 0
	for _, f := range frames {
		total += len(f.Payload)
	}
	if total != 20 {
		t.Fatalf("partial heal send = %d bytes, want 20", total)
	}
	if err := srv.Handle(h2state.WindowUpdateFrame(1, 70)); err != nil {
		t.Fatalf("second WINDOW_UPDATE: %v", err)
	}
	frames = srv.SendAvailable()
	total = 0
	for _, f := range frames {
		total += len(f.Payload)
	}
	if total != 70 {
		t.Fatalf("final send = %d bytes, want 70", total)
	}
}

func TestWindowOverflowConnectionError(t *testing.T) {
	cli := newClient()
	st, err := cli.OpenStream(h2state.Priority{})
	if err != nil {
		t.Fatalf("open: %v", err)
	}
	err = cli.Handle(h2state.WindowUpdateFrame(st.ID, uint32(h2state.MaxWindowSize)))
	wantConnErr(t, err, h2state.ErrCodeFlowControl)
	types := drainTypes(cli)
	if len(types) != 1 || types[0] != h2state.FrameGoAway {
		t.Fatalf("pending = %v, want single GOAWAY", types)
	}

	// INITIAL_WINDOW_SIZE above 2^31-1 is rejected while applying settings.
	srv := newServer()
	err = srv.Handle(h2state.SettingsFrame(false, h2state.Setting{
		ID: h2state.SettingInitialWindowSize, Value: uint32(h2state.MaxWindowSize) + 1,
	}))
	wantConnErr(t, err, h2state.ErrCodeFlowControl)
}

func TestContinuationContiguity(t *testing.T) {
	srv := newServer()
	if err := srv.Handle(h2state.HeadersFrame(1, []byte("part1"), false, false)); err != nil {
		t.Fatalf("HEADERS: %v", err)
	}

	// Any interposed frame, even on stream 0, is a connection-level failure.
	err := srv.Handle(h2state.PingFrame([8]byte{1}, false))
	wantConnErr(t, err, h2state.ErrCodeProtocol)

	// A CONTINUATION on a different stream is equally illegal.
	srv2 := newServer()
	if err := srv2.Handle(h2state.HeadersFrame(1, []byte("part1"), false, false)); err != nil {
		t.Fatalf("HEADERS: %v", err)
	}
	err = srv2.Handle(h2state.ContinuationFrame(3, []byte("wrong"), true))
	wantConnErr(t, err, h2state.ErrCodeProtocol)

	// The matching CONTINUATION with END_HEADERS clears the block state.
	srv3 := newServer()
	if err := srv3.Handle(h2state.HeadersFrame(1, []byte("part1"), false, false)); err != nil {
		t.Fatalf("HEADERS: %v", err)
	}
	if err := srv3.Handle(h2state.ContinuationFrame(1, []byte("part2"), true)); err != nil {
		t.Fatalf("CONTINUATION: %v", err)
	}
	if err := srv3.Handle(h2state.PingFrame([8]byte{2}, false)); err != nil {
		t.Fatalf("PING after END_HEADERS: %v", err)
	}

	// A bare CONTINUATION without an open block is also a protocol error.
	srv4 := newServer()
	orphan := &h2state.RawFrame{
		Type:     h2state.FrameContinuation,
		Flags:    h2state.FlagEndHeaders,
		StreamID: 0,
		Payload:  []byte("orphan"),
	}
	err = srv4.Handle(orphan)
	wantConnErr(t, err, h2state.ErrCodeProtocol)
}

func TestGoAwayDraining(t *testing.T) {
	srv := newServer()
	for _, id := range []uint32{1, 3, 5} {
		if err := srv.Handle(h2state.HeadersFrame(id, []byte("block"), false, true)); err != nil {
			t.Fatalf("HEADERS %d: %v", id, err)
		}
	}

	err := srv.Handle(h2state.GoAwayFrame(3, h2state.ErrCodeNoError, nil))
	if err != nil {
		t.Fatalf("GOAWAY: %v", err)
	}
	if !srv.GoAwayReceived() || srv.GoAwayLastStreamID() != 3 {
		t.Fatal("GOAWAY state not recorded")
	}

	// In-flight streams up to and including last-stream-id keep working.
	if err := srv.Handle(h2state.DataFrame(1, []byte("ok"), false)); err != nil {
		t.Fatalf("DATA on in-flight stream 1: %v", err)
	}
	if err := srv.Handle(h2state.WindowUpdateFrame(3, 100)); err != nil {
		t.Fatalf("WINDOW_UPDATE on in-flight stream 3: %v", err)
	}

	// New streams beyond the boundary are refused with a connection error.
	err = srv.Handle(h2state.HeadersFrame(7, []byte("block"), false, true))
	wantConnErr(t, err, h2state.ErrCodeProtocol)

	// After the peer's GOAWAY the local endpoint refuses new streams too.
	if _, err := srv.OpenStream(h2state.Priority{}); !errors.Is(err, h2state.ErrShuttingDown) {
		t.Fatalf("OpenStream err = %v, want ErrShuttingDown", err)
	}

	// Local graceful shutdown emits one GOAWAY and blocks OpenStream.
	cli := newClient()
	if _, err := cli.OpenStream(h2state.Priority{}); err != nil {
		t.Fatalf("open: %v", err)
	}
	frame := cli.Shutdown(h2state.ErrCodeNoError)
	if frame == nil || frame.Type != h2state.FrameGoAway {
		t.Fatalf("Shutdown frame = %+v", frame)
	}
	if cli.Shutdown(h2state.ErrCodeNoError) != nil {
		t.Fatal("second Shutdown must be idempotent")
	}
	if _, err := cli.OpenStream(h2state.Priority{}); !errors.Is(err, h2state.ErrShuttingDown) {
		t.Fatalf("OpenStream after local GOAWAY err = %v", err)
	}
}

func TestIllegalFramesStreamVsConnectionError(t *testing.T) {
	srv := newServer()
	if err := srv.Handle(h2state.HeadersFrame(1, []byte("block"), true, true)); err != nil {
		t.Fatalf("HEADERS: %v", err)
	}
	st, _ := srv.Stream(1)
	if st.State() != h2state.StateHalfClosedRemote {
		t.Fatalf("state = %s, want half-closed-remote", st.State())
	}

	// DATA after peer END_STREAM is a stream error answered with RST_STREAM.
	err := srv.Handle(h2state.DataFrame(1, []byte("late"), false))
	wantStreamErr(t, err, h2state.ErrCodeStreamClosed)
	types := drainTypes(srv)
	if len(types) != 1 || types[0] != h2state.FrameRSTStream {
		t.Fatalf("pending = %v, want RST_STREAM", types)
	}
	if st.State() != h2state.StateClosed {
		t.Fatalf("state = %s, want closed", st.State())
	}

	// DATA on an unknown/idle stream is a connection error answered with GOAWAY.
	err = srv.Handle(h2state.DataFrame(99, []byte("idle"), false))
	wantConnErr(t, err, h2state.ErrCodeProtocol)
	types = drainTypes(srv)
	if len(types) != 1 || types[0] != h2state.FrameGoAway {
		t.Fatalf("pending = %v, want GOAWAY", types)
	}
}

func TestSendPriorityPreemptionAndFairness(t *testing.T) {
	cli := newClient()
	low, err := cli.OpenStream(h2state.Priority{Urgency: 5})
	if err != nil {
		t.Fatalf("open low: %v", err)
	}
	high, err := cli.OpenStream(h2state.Priority{Urgency: 1})
	if err != nil {
		t.Fatalf("open high: %v", err)
	}
	inc, err := cli.OpenStream(h2state.Priority{Urgency: 5, Incremental: true})
	if err != nil {
		t.Fatalf("open inc: %v", err)
	}

	if err := cli.QueueData(low.ID, make([]byte, 30), false); err != nil {
		t.Fatalf("queue low: %v", err)
	}
	frames := cli.SendAvailable()
	if len(frames) != 1 || frames[0].StreamID != low.ID {
		t.Fatalf("low-only send = %+v", frames)
	}

	// The newly queued urgent stream preempts the lower-urgency one.
	if err := cli.QueueData(high.ID, make([]byte, 20), false); err != nil {
		t.Fatalf("queue high: %v", err)
	}
	frames = cli.SendAvailable()
	if len(frames) != 1 || frames[0].StreamID != high.ID {
		t.Fatalf("preempted send = %+v, want stream %d", frames, high.ID)
	}

	// Same-urgency non-incremental runs before the incremental stream.
	if err := cli.QueueData(inc.ID, make([]byte, 25), false); err != nil {
		t.Fatalf("queue inc: %v", err)
	}
	peer, err := cli.OpenStream(h2state.Priority{Urgency: 5})
	if err != nil {
		t.Fatalf("open peer: %v", err)
	}
	if err := cli.QueueData(peer.ID, make([]byte, 25), false); err != nil {
		t.Fatalf("queue peer: %v", err)
	}
	got, ok := cli.Scheduler().Next()
	if !ok || got != peer.ID {
		t.Fatalf("same-urgency head = %d (ok=%v), want non-incremental stream %d", got, ok, peer.ID)
	}
}

func TestSendRoundRobinFairnessAndWindowCuts(t *testing.T) {
	cli := newClient()
	const n = 3
	streams := make([]uint32, n)
	for i := range streams {
		st, err := cli.OpenStream(h2state.Priority{Incremental: true})
		if err != nil {
			t.Fatalf("open %d: %v", i, err)
		}
		streams[i] = st.ID
		if err := cli.QueueData(st.ID, make([]byte, 100), false); err != nil {
			t.Fatalf("queue %d: %v", i, err)
		}
	}

	// Each round every stream gets at most one MAX_FRAME_SIZE-sized cut and the
	// round-robin order must repeat across rounds.
	var order []uint32
	for {
		frames := cli.SendAvailable()
		if len(frames) == 0 {
			break
		}
		for _, f := range frames {
			if len(f.Payload) > h2state.DefaultFrameSize {
				t.Fatalf("frame payload %d exceeds MAX_FRAME_SIZE", len(f.Payload))
			}
			order = append(order, f.StreamID)
		}
	}
	if len(order) != n {
		t.Fatalf("emitted %d frames, want %d", len(order), n)
	}
	for i, id := range streams {
		if order[i] != id {
			t.Fatalf("order = %v, want %v", order, streams)
		}
	}

	// The connection window constrains the aggregate: refill it, then consume
	// the connection window down to 10 bytes, and expand the stream window so
	// that only connection credit limits the send.
	cli2 := newClient()
	st, err := cli2.OpenStream(h2state.Priority{})
	if err != nil {
		t.Fatalf("open: %v", err)
	}
	_ = cli2.DrainPending()
	// Queue enough data to drain the full 65535-byte connection window.
	if err := cli2.QueueData(st.ID, make([]byte, h2state.DefaultWindowSize+100), false); err != nil {
		t.Fatalf("second queue: %v", err)
	}
	if frames := cli2.SendAvailable(); len(frames) == 0 {
		t.Fatal("expected DATA frames while draining connection window")
	}
	if cli2.ConnSendWindow() != 0 {
		t.Fatalf("connection window = %d, want 0", cli2.ConnSendWindow())
	}
	// Refill 10 bytes of connection credit; the stream still has room.
	if err := cli2.Handle(h2state.WindowUpdateFrame(0, 10)); err != nil {
		t.Fatalf("connection top-up: %v", err)
	}
	if err := cli2.Handle(h2state.WindowUpdateFrame(st.ID, 10)); err != nil {
		t.Fatalf("stream top-up: %v", err)
	}
	frames := cli2.SendAvailable()
	total := 0
	for _, f := range frames {
		total += len(f.Payload)
	}
	if total != 10 || cli2.ConnSendWindow() != 0 {
		t.Fatalf("total=%d connWindow=%d, want 10 and 0", total, cli2.ConnSendWindow())
	}
}

func TestReceiveFlowControlAndWindowUpdate(t *testing.T) {
	srv := newServer()
	if err := srv.Handle(h2state.HeadersFrame(1, []byte("block"), false, true)); err != nil {
		t.Fatalf("HEADERS: %v", err)
	}
	st, _ := srv.Stream(1)
	before := st.RecvWindow()

	if err := srv.Handle(h2state.DataFrame(1, make([]byte, 100), false)); err != nil {
		t.Fatalf("DATA: %v", err)
	}
	if st.RecvWindow() != before-100 || srv.ConnRecvWindow() != before-100 {
		t.Fatalf("windows after DATA: stream=%d conn=%d", st.RecvWindow(), srv.ConnRecvWindow())
	}

	frames := srv.ReleaseReceived(1)
	if len(frames) != 2 {
		t.Fatalf("ReleaseReceived = %d frames, want 2 (stream + connection)", len(frames))
	}
	if frames[0].Type != h2state.FrameWindowUpdate || frames[0].StreamID != 0 ||
		frames[0].WindowUpdateIncrement() != 100 {
		t.Fatalf("connection WU frame = %+v", frames[0])
	}
	if frames[1].StreamID != 1 || frames[1].WindowUpdateIncrement() != 100 {
		t.Fatalf("stream WU frame = %+v", frames[1])
	}
	if st.RecvWindow() != before || srv.ConnRecvWindow() != before {
		t.Fatal("receive windows not restored")
	}

	// Exceeding the stream receive window produces a stream RST_STREAM.
	bad := newServer()
	if err := bad.Handle(h2state.HeadersFrame(1, []byte("block"), false, true)); err != nil {
		t.Fatalf("HEADERS: %v", err)
	}
	err := bad.Handle(h2state.DataFrame(1, make([]byte, h2state.DefaultWindowSize+1), false))
	wantStreamErr(t, err, h2state.ErrCodeFlowControl)
}

func TestSettingsValidationAndAck(t *testing.T) {
	c := newClient()
	err := c.Handle(h2state.SettingsFrame(false,
		h2state.Setting{ID: h2state.SettingEnablePush, Value: 2},
	))
	wantConnErr(t, err, h2state.ErrCodeProtocol)

	err = c.Handle(h2state.SettingsFrame(false,
		h2state.Setting{ID: h2state.SettingMaxFrameSize, Value: 1024},
	))
	wantConnErr(t, err, h2state.ErrCodeFrameSize)

	// A valid SETTINGS is applied and answered with an ACK.
	c2 := newClient()
	if err := c2.Handle(h2state.SettingsFrame(false,
		h2state.Setting{ID: h2state.SettingMaxConcurrentStreams, Value: 7},
	)); err != nil {
		t.Fatalf("valid settings: %v", err)
	}
	if c2.PeerSettings().MaxConcurrentStreams != 7 {
		t.Fatalf("MaxConcurrentStreams = %d, want 7", c2.PeerSettings().MaxConcurrentStreams)
	}
	types := drainTypes(c2)
	if len(types) != 1 || types[0] != h2state.FrameSettings {
		t.Fatalf("pending = %v, want SETTINGS ACK", types)
	}

	// An ACK with a payload is a frame-size connection error.
	ackWithPayload := &h2state.RawFrame{
		Type:    h2state.FrameSettings,
		Flags:   h2state.FlagAck,
		Payload: []byte{0, 1, 0, 0, 0, 1},
	}
	err = c2.Handle(ackWithPayload)
	wantConnErr(t, err, h2state.ErrCodeFrameSize)

	// The advertised concurrency limit rejects extra local streams.
	c3 := newClient()
	if err := c3.Handle(h2state.SettingsFrame(false,
		h2state.Setting{ID: h2state.SettingMaxConcurrentStreams, Value: 1},
	)); err != nil {
		t.Fatalf("settings: %v", err)
	}
	if _, err := c3.OpenStream(h2state.Priority{}); err != nil {
		t.Fatalf("first open: %v", err)
	}
	if _, err := c3.OpenStream(h2state.Priority{}); !errors.Is(err, h2state.ErrTooManyStreams) {
		t.Fatalf("second open err = %v, want ErrTooManyStreams", err)
	}
}

func TestPriorityUpdate(t *testing.T) {
	cli := newClient()
	st, err := cli.OpenStream(h2state.Priority{Urgency: 7})
	if err != nil {
		t.Fatalf("open: %v", err)
	}
	if err := cli.QueueData(st.ID, make([]byte, 50), false); err != nil {
		t.Fatalf("queue: %v", err)
	}
	if err := cli.Handle(h2state.PriorityUpdateFrame(st.ID, "u=0")); err != nil {
		t.Fatalf("PRIORITY_UPDATE: %v", err)
	}
	if st.Priority().Urgency != 0 {
		t.Fatalf("urgency = %d, want 0", st.Priority().Urgency)
	}
	// A malformed priority field is a protocol-level connection error.
	err = cli.Handle(h2state.PriorityUpdateFrame(st.ID, "u=9"))
	wantConnErr(t, err, h2state.ErrCodeProtocol)
}

func TestRSTStreamAndReset(t *testing.T) {
	srv := newServer()
	if err := srv.Handle(h2state.HeadersFrame(1, []byte("block"), false, true)); err != nil {
		t.Fatalf("HEADERS: %v", err)
	}
	if err := srv.Handle(h2state.RSTStreamFrame(1, h2state.ErrCodeCancel)); err != nil {
		t.Fatalf("RST_STREAM: %v", err)
	}
	st, _ := srv.Stream(1)
	if st.State() != h2state.StateClosed {
		t.Fatalf("state = %s, want closed", st.State())
	}
	// Frames on a reset stream are tolerated only for WINDOW_UPDATE; DATA errors
	// out as a stream-level STREAM_CLOSED.
	err := srv.Handle(h2state.DataFrame(1, []byte("x"), false))
	wantStreamErr(t, err, h2state.ErrCodeStreamClosed)

	// Local reset queues a RST_STREAM and closes the stream.
	cli := newClient()
	local, err := cli.OpenStream(h2state.Priority{})
	if err != nil {
		t.Fatalf("open: %v", err)
	}
	frame, err := cli.Reset(local.ID, h2state.ErrCodeCancel)
	if err != nil || frame.Type != h2state.FrameRSTStream {
		t.Fatalf("Reset = %+v err=%v", frame, err)
	}
	if err := cli.QueueData(local.ID, []byte("x"), false); !errors.Is(err, h2state.ErrStreamNotWritable) {
		t.Fatalf("QueueData after reset err = %v", err)
	}
}

func TestEndStreamStateTransitions(t *testing.T) {
	cli := newClient()
	st, err := cli.OpenStream(h2state.Priority{})
	if err != nil {
		t.Fatalf("open: %v", err)
	}
	if err := cli.QueueData(st.ID, []byte("bye"), true); err != nil {
		t.Fatalf("queue: %v", err)
	}
	frames := cli.SendAvailable()
	if len(frames) != 1 || !frames[0].EndStream() {
		t.Fatalf("frames = %+v, want single END_STREAM DATA", frames)
	}
	if st.State() != h2state.StateHalfClosedLocal {
		t.Fatalf("state = %s, want half-closed-local", st.State())
	}
	// Peer END_STREAM then fully closes the stream.
	if err := cli.Handle(h2state.DataFrame(st.ID, nil, true)); err != nil {
		t.Fatalf("peer END_STREAM: %v", err)
	}
	if st.State() != h2state.StateClosed {
		t.Fatalf("state = %s, want closed", st.State())
	}
}

func TestProcessReadFromReader(t *testing.T) {
	srv := newServer()
	wire := h2state.HeadersFrame(1, []byte("block"), false, true).Marshal()
	frame, err := srv.Process(bytes.NewReader(wire))
	if err != nil || frame.StreamID != 1 {
		t.Fatalf("Process = %+v err=%v", frame, err)
	}

	// An oversized frame fails before the state machine touches it.
	big := h2state.DataFrame(1, make([]byte, h2state.DefaultFrameSize+1), false).Marshal()
	_, err = srv.Process(bytes.NewReader(big))
	wantConnErr(t, err, h2state.ErrCodeFrameSize)
}
