package h2state_test

import (
	"errors"
	"testing"

	"prescreen.local/ps-234535a0f1/h2state"
)

func TestLocalAdvertiseAndWindowUpdate(t *testing.T) {
	cli := newClient()
	st, err := cli.OpenStream(h2state.Priority{})
	if err != nil {
		t.Fatalf("open: %v", err)
	}

	// Advertising a larger local initial window enlarges receive windows.
	before := st.RecvWindow()
	frame := cli.AdvertiseSettings(
		h2state.Setting{ID: h2state.SettingInitialWindowSize, Value: uint32(before) + 1000},
		h2state.Setting{ID: h2state.SettingMaxConcurrentStreams, Value: 32},
	)
	if frame.Type != h2state.FrameSettings || frame.Ack() {
		t.Fatalf("advertise frame = %+v", frame)
	}
	if st.RecvWindow() != before+1000 {
		t.Fatalf("recv window = %d, want %d", st.RecvWindow(), before+1000)
	}
	if cli.LocalSettings().MaxConcurrentStreams != 32 {
		t.Fatalf("local settings not applied")
	}
	if cli.Role() != h2state.RoleClient || !cli.GoAwaySent() == cli.GoAwayReceived() {
		t.Fatal("accessor mismatch")
	}

	// Local WINDOW_UPDATE refills receive windows and queues frames.
	wu, err := cli.GrantLocalWindowUpdate(st.ID, 500)
	if err != nil || wu.Type != h2state.FrameWindowUpdate || wu.StreamID != st.ID {
		t.Fatalf("stream WU = %+v err=%v", wu, err)
	}
	wu, err = cli.GrantLocalWindowUpdate(0, 500)
	if err != nil || wu.StreamID != 0 {
		t.Fatalf("conn WU = %+v err=%v", wu, err)
	}

	// Zero increments and overflow are rejected.
	if _, err := cli.GrantLocalWindowUpdate(0, 0); err == nil {
		t.Fatal("zero increment accepted")
	}
	if _, err := cli.GrantLocalWindowUpdate(0, uint32(h2state.MaxWindowSize)); err == nil {
		t.Fatal("receive window overflow accepted")
	}

	// SetPriority moves the scheduler entry and validates urgency.
	if err := cli.SetPriority(st.ID, h2state.Priority{Urgency: 3, Incremental: true}); err != nil {
		t.Fatalf("SetPriority: %v", err)
	}
	if st.Priority().Urgency != 3 || !st.Priority().Incremental {
		t.Fatalf("priority = %+v", st.Priority())
	}
	if err := cli.SetPriority(st.ID, h2state.Priority{Urgency: 8}); err == nil {
		t.Fatal("out-of-range urgency accepted")
	}

	if active := cli.ActiveStreams(); len(active) != 1 || active[0].ID != st.ID {
		t.Fatalf("active streams = %+v", active)
	}
	if st.PendingData() != 0 || st.WantsEndStream() {
		t.Fatal("fresh stream must have no queued data")
	}
}

func TestRefusedStreamEmitsRST(t *testing.T) {
	// Limit the server to one peer stream, then exceed it.
	settings := h2state.DefaultSettings()
	settings.MaxConcurrentStreams = 1
	srv := h2state.NewConn(h2state.RoleServer, settings)
	if err := srv.Handle(h2state.HeadersFrame(1, make([]byte, 5), false, true)); err != nil {
		t.Fatalf("first stream: %v", err)
	}
	err := srv.Handle(h2state.HeadersFrame(3, make([]byte, 5), false, true))
	wantStreamErr(t, err, h2state.ErrCodeRefusedStream)
	types := drainTypes(srv)
	if len(types) != 1 || types[0] != h2state.FrameRSTStream {
		t.Fatalf("pending = %v, want RST_STREAM", types)
	}
}

func TestErrorCodeAndStateErrorStrings(t *testing.T) {
	if h2state.ErrCodeFlowControl.String() != "FLOW_CONTROL_ERROR" {
		t.Fatalf("string = %q", h2state.ErrCodeFlowControl.String())
	}
	if h2state.ErrorCode(99).String() == "" {
		t.Fatal("unknown code must still stringify")
	}
	err := &h2state.StateError{StreamID: 7, State: h2state.StateClosed, Type: h2state.FrameData}
	if err.Error() == "" {
		t.Fatal("StateError must render a message")
	}
}

func TestPriorityFrameIgnoredAndUnknownFrameSkipped(t *testing.T) {
	srv := newServer()
	if err := srv.Handle(h2state.HeadersFrame(1, make([]byte, 5), false, true)); err != nil {
		t.Fatalf("HEADERS: %v", err)
	}
	// Legacy PRIORITY (RFC 7540) is validated but ignored by RFC 9218.
	priority := &h2state.RawFrame{
		Type: h2state.FramePriority, StreamID: 1,
		Payload: []byte{0, 0, 0, 0, 0},
	}
	if err := srv.Handle(priority); err != nil {
		t.Fatalf("PRIORITY: %v", err)
	}
	// Unknown frame types are ignored without raising an error.
	unknown := &h2state.RawFrame{Type: 0x7f, StreamID: 0, Payload: []byte("x")}
	if err := srv.Handle(unknown); err != nil {
		t.Fatalf("unknown frame: %v", err)
	}
	// A malformed PRIORITY length is a connection frame-size error.
	bad := &h2state.RawFrame{Type: h2state.FramePriority, StreamID: 1, Payload: []byte{1}}
	wantConnErr(t, srv.Handle(bad), h2state.ErrCodeFrameSize)
}

func TestQueueDataStateGuard(t *testing.T) {
	cli := newClient()
	st, err := cli.OpenStream(h2state.Priority{})
	if err != nil {
		t.Fatalf("open: %v", err)
	}
	if _, err := cli.Reset(st.ID, h2state.ErrCodeCancel); err != nil {
		t.Fatalf("reset: %v", err)
	}
	if err := cli.QueueData(st.ID, []byte("x"), false); !errors.Is(err, h2state.ErrStreamNotWritable) {
		t.Fatalf("queue after reset err = %v", err)
	}
	if err := cli.QueueData(999, []byte("x"), false); !errors.Is(err, h2state.ErrStreamNotWritable) {
		t.Fatalf("queue unknown err = %v", err)
	}
}
