package h2state_test

import (
	"testing"

	"prescreen.local/ps-234535a0f1/h2state"
)

func TestConnectionWindowUpdateOverflowGoAway(t *testing.T) {
	cli := newClient()
	// Fill the connection window to the ceiling, then overflow by one byte.
	if err := cli.Handle(h2state.WindowUpdateFrame(0, uint32(h2state.MaxWindowSize)-h2state.DefaultWindowSize)); err != nil {
		t.Fatalf("fill window: %v", err)
	}
	err := cli.Handle(h2state.WindowUpdateFrame(0, 1))
	wantConnErr(t, err, h2state.ErrCodeFlowControl)
	types := drainTypes(cli)
	if len(types) != 1 || types[0] != h2state.FrameGoAway {
		t.Fatalf("pending = %v, want GOAWAY", types)
	}

	// A zero increment on the connection is a PROTOCOL_ERROR, not flow control.
	cli2 := newClient()
	err = cli2.Handle(&h2state.RawFrame{
		Type: h2state.FrameWindowUpdate, StreamID: 0, Payload: []byte{0, 0, 0, 0},
	})
	wantConnErr(t, err, h2state.ErrCodeProtocol)
}
