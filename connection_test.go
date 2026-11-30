package http2

import (
	"bytes"
	"testing"
)

func requireConnectionError(t *testing.T, err error, code ErrorCode) *Error {
	t.Helper()
	e, ok := AsError(err)
	if !ok {
		t.Fatalf("expected *Error, got %T: %v", err, err)
	}
	if !e.IsConnection() {
		t.Fatalf("expected connection error, got %v", e)
	}
	if e.Code != code {
		t.Fatalf("expected error code %s, got %s (%v)", code, e.Code, e)
	}
	return e
}

func requireStreamError(t *testing.T, err error, streamID uint32, code ErrorCode) *Error {
	t.Helper()
	e, ok := AsError(err)
	if !ok {
		t.Fatalf("expected *Error, got %T: %v", err, err)
	}
	if !e.IsStream() {
		t.Fatalf("expected stream error, got %v", e)
	}
	if e.StreamID != streamID {
		t.Fatalf("expected stream %d, got %d", streamID, e.StreamID)
	}
	if e.Code != code {
		t.Fatalf("expected error code %s, got %s (%v)", code, e.Code, e)
	}
	return e
}

func mustFrame(t *testing.T, err error) {
	t.Helper()
	if err != nil {
		t.Fatalf("unexpected frame error: %v", err)
	}
}

func mustStream(t *testing.T, conn *Conn, streamID uint32, endStream bool) *Stream {
	t.Helper()
	stream, err := conn.OpenStream(streamID, endStream)
	if err != nil {
		t.Fatalf("OpenStream(%d): %v", streamID, err)
	}
	return stream
}

func TestContinuationInterruptionIsConnectionError(t *testing.T) {
	frameTypes := []Frame{
		PingF(false, make([]byte, 8)),
		SettingsF(Setting{ID: SettingMaxConcurrentStreams, Value: 10}),
		RSTStreamF(3, ErrCodeCancel), // Another stream does not make it legal.
		DataF(1, 0, []byte("body")),
	}

	for _, interrupt := range frameTypes {
		t.Run(interrupt.Type.String(), func(t *testing.T) {
			conn := NewServerConn()
			mustFrame(t, conn.ProcessFrame(HeadersF(1, 0, []byte("a"))))
			if !conn.PendingHeaderBlock() {
				t.Fatal("header block should be pending")
			}

			err := conn.ProcessFrame(interrupt)
			requireConnectionError(t, err, ErrCodeProtocol)
			if conn.Err() == nil {
				t.Fatal("connection error must be terminal")
			}
			if err2 := conn.ProcessFrame(ContinuationF(1, true, nil)); err2 == nil {
				t.Fatal("subsequent frame succeeded after connection error")
			}
		})
	}
}

func TestContinuationSequenceCompletesAtomically(t *testing.T) {
	conn := NewServerConn()
	mustFrame(t, conn.ProcessFrame(HeadersF(3, 0, []byte("one"))))
	if got := conn.StreamState(3); got != StateOpen {
		t.Fatalf("state after partial HEADERS = %s, want open", got)
	}
	mustFrame(t, conn.ProcessFrame(ContinuationF(3, false, []byte("two"))))
	mustFrame(t, conn.ProcessFrame(ContinuationF(3, true, []byte("three"))))

	blocks := conn.TakeHeaderBlocks()
	if len(blocks) != 1 {
		t.Fatalf("got %d header blocks, want 1", len(blocks))
	}
	if got, want := blocks[0].Fragments, []byte("onetwothree"); !bytes.Equal(got, want) {
		t.Fatalf("header block = %q, want %q", got, want)
	}
	if conn.PendingHeaderBlock() {
		t.Fatal("header block should be complete")
	}
}

func TestContinuationWrongStreamIsConnectionError(t *testing.T) {
	conn := NewServerConn()
	mustFrame(t, conn.ProcessFrame(HeadersF(1, 0, nil)))
	requireConnectionError(t, conn.ProcessFrame(ContinuationF(3, true, nil)), ErrCodeProtocol)
}

func TestContinuationWithoutOpenBlockIsConnectionError(t *testing.T) {
	conn := NewServerConn()
	requireConnectionError(t, conn.ProcessFrame(ContinuationF(1, true, nil)), ErrCodeProtocol)
}

func TestSettingsInitialWindowDeltaCanFreezeAndResume(t *testing.T) {
	conn := NewClientConn()
	stream := mustStream(t, conn, 1, false)
	if got := stream.SendWindow(); got != DefaultInitialWindowSize {
		t.Fatalf("initial send window = %d", got)
	}
	mustFrame(t, conn.SendData(1, make([]byte, 1000), false))
	if got := conn.ConnectionSendWindow(); got != DefaultInitialWindowSize-1000 {
		t.Fatalf("connection send window = %d", got)
	}

	mustFrame(t, conn.ProcessFrame(SettingsF(
		Setting{ID: SettingInitialWindowSize, Value: 0},
	)))
	if got := stream.SendWindow(); got != -1000 {
		t.Fatalf("stream send window after settings = %d, want -1000", got)
	}
	if got := conn.ConnectionSendWindow(); got != DefaultInitialWindowSize-1000 {
		t.Fatalf("SETTINGS changed connection send window to %d", got)
	}

	err := conn.SendData(1, []byte("blocked"), false)
	requireStreamError(t, err, 1, ErrCodeFlowControl)
	if stream.State() != StateOpen {
		t.Fatalf("flow-control pause closed stream: %s", stream.State())
	}
	if conn.Err() != nil {
		t.Fatalf("stream flow-control pause terminated connection: %v", conn.Err())
	}

	mustFrame(t, conn.ProcessFrame(WindowUpdateF(1, 500)))
	if got := stream.SendWindow(); got != -500 {
		t.Fatalf("window after partial update = %d, want -500", got)
	}
	requireStreamError(t, conn.SendData(1, []byte("still blocked"), false), 1, ErrCodeFlowControl)

	mustFrame(t, conn.ProcessFrame(WindowUpdateF(1, 1500)))
	if got := stream.SendWindow(); got != 1000 {
		t.Fatalf("window after recovery update = %d, want 1000", got)
	}
	mustFrame(t, conn.SendData(1, make([]byte, 500), false))
	if got := stream.SendWindow(); got != 500 {
		t.Fatalf("stream send window = %d, want 500", got)
	}
	if got := conn.ConnectionSendWindow(); got != DefaultInitialWindowSize-1500 {
		t.Fatalf("connection send window = %d, want %d", got, DefaultInitialWindowSize-1500)
	}

	late := mustStream(t, conn, 3, false)
	if got := late.SendWindow(); got != 0 {
		t.Fatalf("new stream send window = %d, want 0", got)
	}
}

func TestSettingsInitialWindowOnlyAdjustsEligibleStreams(t *testing.T) {
	conn := NewClientConn()
	open := mustStream(t, conn, 1, false)
	halfClosedRemote := mustStream(t, conn, 3, false)
	mustFrame(t, conn.ProcessFrame(DataF(3, FlagEndStream, nil)))
	halfClosedLocal := mustStream(t, conn, 5, true)
	closed := mustStream(t, conn, 7, false)
	mustFrame(t, conn.SendRSTStream(7, ErrCodeCancel))

	mustFrame(t, conn.ProcessFrame(SettingsF(
		Setting{ID: SettingInitialWindowSize, Value: 1000},
	)))

	for _, tc := range []struct {
		name   string
		stream *Stream
		state  StreamState
	}{
		{"open", open, StateOpen},
		{"half-closed-remote", halfClosedRemote, StateHalfClosedRemote},
		{"half-closed-local", halfClosedLocal, StateHalfClosedLocal},
		{"closed", closed, StateClosed},
	} {
		t.Run(tc.name, func(t *testing.T) {
			if got := tc.stream.State(); got != tc.state {
				t.Fatalf("state = %s, want %s", got, tc.state)
			}
		})
	}

	if got := open.SendWindow(); got != 1000 {
		t.Fatalf("open send window = %d, want 1000", got)
	}
	if got := halfClosedRemote.SendWindow(); got != 1000 {
		t.Fatalf("half-closed(remote) send window = %d, want 1000", got)
	}
	if got := halfClosedLocal.SendWindow(); got != DefaultInitialWindowSize {
		t.Fatalf("half-closed(local) send window changed to %d", got)
	}
	if got := closed.SendWindow(); got != DefaultInitialWindowSize {
		t.Fatalf("closed send window changed to %d", got)
	}
}

func TestWindowOverflowAndInvalidUpdates(t *testing.T) {
	t.Run("stream window update overflow", func(t *testing.T) {
		conn := NewClientConn()
		stream := mustStream(t, conn, 1, false)
		mustFrame(t, conn.ProcessFrame(SettingsF(
			Setting{ID: SettingInitialWindowSize, Value: uint32(MaxWindowSize)},
		)))
		if got := stream.SendWindow(); got != MaxWindowSize {
			t.Fatalf("send window = %d, want max", got)
		}
		err := conn.ProcessFrame(WindowUpdateF(1, 1))
		requireStreamError(t, err, 1, ErrCodeFlowControl)
		if conn.Err() != nil {
			t.Fatalf("stream overflow terminated connection: %v", conn.Err())
		}
	})

	t.Run("connection window update overflow", func(t *testing.T) {
		conn := NewClientConn(WithConnectionSendWindow(uint32(MaxWindowSize)))
		requireConnectionError(t, conn.ProcessFrame(WindowUpdateF(0, 1)), ErrCodeFlowControl)
	})

	t.Run("settings value overflow", func(t *testing.T) {
		conn := NewClientConn()
		requireConnectionError(t, conn.ProcessFrame(SettingsF(
			Setting{ID: SettingInitialWindowSize, Value: 0x80000000},
		)), ErrCodeFlowControl)
	})

	t.Run("settings delta overflow", func(t *testing.T) {
		conn := NewClientConn()
		mustStream(t, conn, 1, false)
		mustFrame(t, conn.ProcessFrame(WindowUpdateF(1, 65535)))
		requireConnectionError(t, conn.ProcessFrame(SettingsF(
			Setting{ID: SettingInitialWindowSize, Value: uint32(MaxWindowSize)},
		)), ErrCodeFlowControl)
	})

	t.Run("zero increment", func(t *testing.T) {
		conn := NewClientConn()
		mustStream(t, conn, 1, false)
		requireStreamError(t, conn.ProcessFrame(WindowUpdateF(1, 0)), 1, ErrCodeProtocol)

		conn = NewClientConn()
		requireConnectionError(t, conn.ProcessFrame(WindowUpdateF(0, 0)), ErrCodeProtocol)
	})
}

func TestImplicitCloseOfLowerIdleStreams(t *testing.T) {
	t.Run("peer direction", func(t *testing.T) {
		conn := NewServerConn()
		mustFrame(t, conn.ProcessFrame(HeadersF(3, FlagEndHeaders, nil)))
		if got := conn.StreamState(1); got != StateClosed {
			t.Fatalf("stream 1 state = %s, want closed", got)
		}
		if stream := conn.Stream(1); stream == nil || stream.State() != StateClosed {
			t.Fatalf("implicitly closed stream lookup = %#v", stream)
		}
		if got := conn.StreamState(2); got != StateIdle {
			t.Fatalf("opposite-direction stream 2 state = %s, want idle", got)
		}
		err := conn.ProcessFrame(HeadersF(1, FlagEndHeaders, nil))
		requireConnectionError(t, err, ErrCodeProtocol)
	})

	t.Run("local direction", func(t *testing.T) {
		conn := NewClientConn()
		mustStream(t, conn, 3, false)
		if got := conn.StreamState(1); got != StateClosed {
			t.Fatalf("stream 1 state = %s, want closed", got)
		}
		if _, err := conn.OpenStream(1, false); err == nil {
			t.Fatal("opening lower stream ID succeeded")
		}
	})

	t.Run("open lower stream is not implicitly closed", func(t *testing.T) {
		conn := NewClientConn()
		first := mustStream(t, conn, 1, false)
		mustStream(t, conn, 3, false)
		if first.State() != StateOpen {
			t.Fatalf("open stream 1 changed to %s", first.State())
		}
	})
}

func TestStreamIDParityAndMonotonicity(t *testing.T) {
	server := NewServerConn()
	requireConnectionError(t, server.ProcessFrame(HeadersF(2, FlagEndHeaders, nil)), ErrCodeProtocol)

	client := NewClientConn()
	if _, err := client.OpenStream(2, false); !IsConnectionError(err) {
		t.Fatalf("client opened even stream: %v", err)
	}
	mustStream(t, client, 1, false)
	if _, err := client.OpenStream(1, false); !IsConnectionError(err) {
		t.Fatalf("reused stream ID: %v", err)
	}
}

func TestClosedAndIdleFrameErrorClassification(t *testing.T) {
	t.Run("idle DATA is connection error", func(t *testing.T) {
		conn := NewServerConn()
		requireConnectionError(t, conn.ProcessFrame(DataF(1, 0, []byte("x"))), ErrCodeProtocol)
	})

	t.Run("idle RST_STREAM is connection error", func(t *testing.T) {
		conn := NewServerConn()
		requireConnectionError(t, conn.ProcessFrame(RSTStreamF(1, ErrCodeCancel)), ErrCodeProtocol)
	})

	t.Run("idle WINDOW_UPDATE is connection error", func(t *testing.T) {
		conn := NewServerConn()
		requireConnectionError(t, conn.ProcessFrame(WindowUpdateF(1, 1)), ErrCodeProtocol)
	})

	t.Run("idle PRIORITY is allowed", func(t *testing.T) {
		conn := NewServerConn()
		mustFrame(t, conn.ProcessFrame(PriorityF(1, 0, 16, false)))
		if got := conn.StreamState(1); got != StateIdle {
			t.Fatalf("PRIORITY opened stream: %s", got)
		}
	})

	t.Run("closed DATA and HEADERS are stream errors", func(t *testing.T) {
		conn := NewServerConn()
		mustFrame(t, conn.ProcessFrame(HeadersF(1, FlagEndHeaders|FlagEndStream, nil)))
		requireStreamError(t, conn.ProcessFrame(DataF(1, 0, []byte("x"))), 1, ErrCodeStreamClosed)
		requireStreamError(t, conn.ProcessFrame(HeadersF(1, FlagEndHeaders, nil)), 1, ErrCodeStreamClosed)
		if conn.Err() != nil {
			t.Fatalf("stream error terminated connection: %v", conn.Err())
		}
	})

	t.Run("late RST_STREAM and WINDOW_UPDATE are ignored", func(t *testing.T) {
		conn := NewServerConn()
		mustFrame(t, conn.ProcessFrame(HeadersF(1, FlagEndHeaders|FlagEndStream, nil)))
		mustFrame(t, conn.ProcessFrame(RSTStreamF(1, ErrCodeCancel)))
		mustFrame(t, conn.ProcessFrame(WindowUpdateF(1, 10)))
	})

	t.Run("local reset tolerates in-flight DATA", func(t *testing.T) {
		conn := NewServerConn()
		mustFrame(t, conn.ProcessFrame(HeadersF(1, FlagEndHeaders, nil)))
		before := conn.ConnectionReceiveWindow()
		mustFrame(t, conn.SendRSTStream(1, ErrCodeCancel))
		mustFrame(t, conn.ProcessFrame(DataF(1, 0, []byte("in flight"))))
		if got := conn.ConnectionReceiveWindow(); got != before-9 {
			t.Fatalf("discarded DATA was not flow-controlled: window %d, want %d", got, before-9)
		}
	})

	t.Run("local reset tolerates in-flight fragmented HEADERS", func(t *testing.T) {
		conn := NewServerConn()
		mustFrame(t, conn.ProcessFrame(HeadersF(1, FlagEndHeaders, nil)))
		conn.TakeHeaderBlocks()
		mustFrame(t, conn.SendRSTStream(1, ErrCodeCancel))
		mustFrame(t, conn.ProcessFrame(HeadersF(1, 0, []byte("late"))))
		mustFrame(t, conn.ProcessFrame(ContinuationF(1, true, []byte("headers"))))
		if blocks := conn.TakeHeaderBlocks(); len(blocks) != 0 {
			t.Fatalf("discarded header block was delivered: %#v", blocks)
		}
	})

	t.Run("received reset then DATA is stream error", func(t *testing.T) {
		conn := NewServerConn()
		mustFrame(t, conn.ProcessFrame(HeadersF(1, FlagEndHeaders, nil)))
		mustFrame(t, conn.ProcessFrame(RSTStreamF(1, ErrCodeCancel)))
		requireStreamError(t, conn.ProcessFrame(DataF(1, 0, []byte("late"))), 1, ErrCodeStreamClosed)
	})

	t.Run("reset tolerance can be disabled", func(t *testing.T) {
		conn := NewServerConn(WithResetInFlightTolerance(0))
		mustFrame(t, conn.ProcessFrame(HeadersF(1, FlagEndHeaders, nil)))
		mustFrame(t, conn.SendRSTStream(1, ErrCodeCancel))
		requireStreamError(t, conn.ProcessFrame(DataF(1, 0, []byte("late"))), 1, ErrCodeStreamClosed)
	})
}

func TestFlowControlViolationScope(t *testing.T) {
	t.Run("stream window", func(t *testing.T) {
		conn := NewServerConn(WithReceiveInitialWindowSize(10))
		mustFrame(t, conn.ProcessFrame(HeadersF(1, FlagEndHeaders, nil)))
		err := conn.ProcessFrame(DataF(1, 0, make([]byte, 11)))
		requireStreamError(t, err, 1, ErrCodeFlowControl)
		if conn.Err() != nil {
			t.Fatalf("stream window violation terminated connection: %v", conn.Err())
		}
		if got := conn.ConnectionReceiveWindow(); got != DefaultInitialWindowSize {
			t.Fatalf("connection receive window changed to %d", got)
		}
	})

	t.Run("connection window", func(t *testing.T) {
		conn := NewServerConn(WithConnectionReceiveWindow(10))
		mustFrame(t, conn.ProcessFrame(HeadersF(1, FlagEndHeaders, nil)))
		requireConnectionError(t, conn.ProcessFrame(DataF(1, 0, make([]byte, 11))), ErrCodeFlowControl)
	})
}

func TestGoAwayDrainAndMonotonicDecrease(t *testing.T) {
	t.Run("multiple GOAWAY values decrease", func(t *testing.T) {
		conn := NewServerConn()
		mustFrame(t, conn.ProcessFrame(GoAwayF(5, ErrCodeNoError, nil)))
		if !conn.GoAwayReceived() || conn.PeerGoAwayLastStreamID() != 5 {
			t.Fatalf("GOAWAY state = %t/%d", conn.GoAwayReceived(), conn.PeerGoAwayLastStreamID())
		}
		mustFrame(t, conn.ProcessFrame(GoAwayF(3, ErrCodeNoError, nil)))
		if got := conn.PeerGoAwayLastStreamID(); got != 3 {
			t.Fatalf("last stream ID = %d, want 3", got)
		}
		requireConnectionError(t, conn.ProcessFrame(GoAwayF(4, ErrCodeNoError, nil)), ErrCodeProtocol)
	})

	t.Run("existing stream at or below limit completes", func(t *testing.T) {
		conn := NewServerConn()
		mustFrame(t, conn.ProcessFrame(HeadersF(1, FlagEndHeaders, nil)))
		mustFrame(t, conn.ProcessFrame(HeadersF(3, FlagEndHeaders, nil)))
		mustFrame(t, conn.ProcessFrame(GoAwayF(3, ErrCodeNoError, nil)))
		mustFrame(t, conn.ProcessFrame(DataF(3, FlagEndStream, []byte("ok"))))
		if got := conn.StreamState(3); got != StateHalfClosedRemote {
			t.Fatalf("stream 3 state = %s", got)
		}
	})

	t.Run("new stream above limit is rejected", func(t *testing.T) {
		conn := NewServerConn()
		mustFrame(t, conn.ProcessFrame(GoAwayF(3, ErrCodeNoError, nil)))
		requireConnectionError(t, conn.ProcessFrame(HeadersF(5, FlagEndHeaders, nil)), ErrCodeProtocol)
	})

	t.Run("local stream opening obeys received GOAWAY", func(t *testing.T) {
		conn := NewClientConn()
		mustStream(t, conn, 1, false)
		mustFrame(t, conn.ProcessFrame(GoAwayF(1, ErrCodeNoError, nil)))
		if _, err := conn.OpenStream(3, false); !IsStreamError(err) {
			t.Fatalf("new stream above GOAWAY: %v", err)
		}
		mustFrame(t, conn.SendData(1, []byte("ok"), false))
	})

	t.Run("sent GOAWAY is monotonic", func(t *testing.T) {
		conn := NewServerConn()
		mustFrame(t, conn.SendGoAway(5, ErrCodeNoError, nil))
		mustFrame(t, conn.SendGoAway(3, ErrCodeNoError, nil))
		requireConnectionError(t, conn.SendGoAway(4, ErrCodeNoError, nil), ErrCodeProtocol)
	})
}

func TestAllStreamStatesAndTransitions(t *testing.T) {
	t.Run("idle open half-closed closed", func(t *testing.T) {
		conn := NewClientConn()
		if got := conn.StreamState(1); got != StateIdle {
			t.Fatalf("initial state = %s", got)
		}
		stream := mustStream(t, conn, 1, false)
		if stream.State() != StateOpen {
			t.Fatalf("state = %s, want open", stream.State())
		}
		mustFrame(t, conn.SendData(1, nil, true))
		if stream.State() != StateHalfClosedLocal {
			t.Fatalf("state = %s, want half-closed(local)", stream.State())
		}
		mustFrame(t, conn.ProcessFrame(DataF(1, FlagEndStream, []byte("end"))))
		if stream.State() != StateClosed {
			t.Fatalf("state = %s, want closed", stream.State())
		}
	})

	t.Run("peer end then local end", func(t *testing.T) {
		conn := NewClientConn()
		stream := mustStream(t, conn, 1, false)
		mustFrame(t, conn.ProcessFrame(DataF(1, FlagEndStream, []byte("end"))))
		if stream.State() != StateHalfClosedRemote {
			t.Fatalf("state = %s, want half-closed(remote)", stream.State())
		}
		mustFrame(t, conn.SendData(1, nil, true))
		if stream.State() != StateClosed {
			t.Fatalf("state = %s, want closed", stream.State())
		}
	})

	t.Run("reserved local", func(t *testing.T) {
		conn := NewServerConn()
		mustFrame(t, conn.ProcessFrame(HeadersF(1, FlagEndHeaders, nil)))
		mustFrame(t, conn.SendPushPromise(1, 2, true, nil))
		promised := conn.Stream(2)
		if promised == nil || promised.State() != StateReservedLocal {
			t.Fatalf("promised stream state = %v", promised)
		}
		mustFrame(t, conn.SendHeaders(2, FlagEndHeaders, nil))
		if promised.State() != StateHalfClosedRemote {
			t.Fatalf("state = %s, want half-closed(remote)", promised.State())
		}
		mustFrame(t, conn.SendData(2, nil, true))
		if promised.State() != StateClosed {
			t.Fatalf("state = %s, want closed", promised.State())
		}
	})

	t.Run("reserved remote", func(t *testing.T) {
		conn := NewClientConn()
		mustStream(t, conn, 1, false)
		mustFrame(t, conn.ProcessFrame(PushPromiseF(1, 2, true, nil)))
		promised := conn.Stream(2)
		if promised == nil || promised.State() != StateReservedRemote {
			t.Fatalf("promised stream state = %v", promised)
		}
		mustFrame(t, conn.ProcessFrame(HeadersF(2, FlagEndHeaders, nil)))
		if promised.State() != StateHalfClosedLocal {
			t.Fatalf("state = %s, want half-closed(local)", promised.State())
		}
		mustFrame(t, conn.ProcessFrame(DataF(2, FlagEndStream, []byte("push"))))
		if promised.State() != StateClosed {
			t.Fatalf("state = %s, want closed", promised.State())
		}
	})

	t.Run("RST closes open stream", func(t *testing.T) {
		conn := NewServerConn()
		mustFrame(t, conn.ProcessFrame(HeadersF(1, FlagEndHeaders, nil)))
		mustFrame(t, conn.ProcessFrame(RSTStreamF(1, ErrCodeCancel)))
		if got := conn.StreamState(1); got != StateClosed {
			t.Fatalf("state = %s, want closed", got)
		}
	})
}
