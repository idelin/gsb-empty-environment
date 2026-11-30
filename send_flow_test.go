package h2flow_test

import (
	"errors"
	"testing"

	h2flow "prescreen.local/ps-39f880829e"
)

func TestSendWindowNegativeThenRecovers(t *testing.T) {
	flow := h2flow.NewSendFlowController(100, 100)
	if err := flow.OpenStream(1); err != nil {
		t.Fatalf("OpenStream: %v", err)
	}
	if err := flow.SendData(1, 100); err != nil {
		t.Fatalf("SendData: %v", err)
	}
	if err := flow.UpdateInitialWindowSize(0); err != nil {
		t.Fatalf("UpdateInitialWindowSize: %v", err)
	}
	if window, _ := flow.StreamWindow(1); window != -100 {
		t.Fatalf("negative window = %d, want -100", window)
	}
	if flow.Available(1) != 0 {
		t.Fatalf("negative stream must not be sendable")
	}
	if _, err := flow.Grant(1, 10); !errors.Is(err, h2flow.ErrBlocked) {
		t.Fatalf("Grant while negative error = %v, want blocked", err)
	}
	if err := flow.UpdateWindow(1, 130); err != nil {
		t.Fatalf("WINDOW_UPDATE recovery: %v", err)
	}
	if window, _ := flow.StreamWindow(1); window != 30 {
		t.Fatalf("recovered window = %d, want 30", window)
	}
	granted, err := flow.Grant(1, 50)
	if err != nil {
		t.Fatalf("Grant after recovery: %v", err)
	}
	if granted != 30 {
		t.Fatalf("granted = %d, want 30", granted)
	}
}

func TestSendGrantUsesSmallestLimit(t *testing.T) {
	flow := h2flow.NewSendFlowController(100, 7)
	if err := flow.OpenStream(1); err != nil {
		t.Fatal(err)
	}
	granted, err := flow.Grant(1, 100)
	if err != nil {
		t.Fatal(err)
	}
	if granted != 7 {
		t.Fatalf("granted = %d, want max frame size 7", granted)
	}
	if err := flow.SendData(1, 8); !errors.Is(err, h2flow.ErrFrameTooLarge) {
		t.Fatalf("SendData oversized error = %v, want ErrFrameTooLarge", err)
	}
}

func TestSendConnectionWindowConstraint(t *testing.T) {
	flow, err := h2flow.NewSendFlowControllerWithConfig(h2flow.SendConfig{
		InitialWindowSize: 100,
		ConnectionWindow:  5,
		MaxFrameSize:      100,
	})
	if err != nil {
		t.Fatal(err)
	}
	if err := flow.OpenStream(1); err != nil {
		t.Fatal(err)
	}
	granted, err := flow.Grant(1, 100)
	if err != nil {
		t.Fatal(err)
	}
	if granted != 5 {
		t.Fatalf("granted = %d, want connection window 5", granted)
	}
	if _, err := flow.Grant(1, 1); !errors.Is(err, h2flow.ErrBlocked) {
		t.Fatalf("Grant after connection exhaustion = %v, want blocked", err)
	}
	if err := flow.UpdateWindow(0, 5); err != nil {
		t.Fatal(err)
	}
	granted, err = flow.Grant(1, 100)
	if err != nil || granted != 5 {
		t.Fatalf("grant after connection update = %d, %v; want 5, nil", granted, err)
	}
}

func TestSendFlowControlOverflowIsRejected(t *testing.T) {
	t.Run("stream window update", func(t *testing.T) {
		flow := h2flow.NewSendFlowController(100)
		if err := flow.OpenStream(1); err != nil {
			t.Fatal(err)
		}
		err := flow.UpdateWindow(1, uint32(h2flow.MaxWindowSize))
		var fce *h2flow.FlowControlError
		if !errors.As(err, &fce) {
			t.Fatalf("error = %v, want FlowControlError", err)
		}
		if !errors.Is(err, h2flow.ErrFlowControl) {
			t.Fatalf("error does not wrap ErrFlowControl")
		}
		if fce.Level != h2flow.LevelStream || fce.StreamID != 1 {
			t.Fatalf("error level/stream = %s/%d, want stream/1", fce.Level, fce.StreamID)
		}
	})

	t.Run("connection window update", func(t *testing.T) {
		flow := h2flow.NewSendFlowController(100)
		err := flow.UpdateWindow(0, uint32(h2flow.MaxWindowSize))
		var fce *h2flow.FlowControlError
		if !errors.As(err, &fce) {
			t.Fatalf("error = %v, want FlowControlError", err)
		}
		if fce.Level != h2flow.LevelConnection {
			t.Fatalf("level = %s, want connection", fce.Level)
		}
	})

	t.Run("increment above max", func(t *testing.T) {
		flow := h2flow.NewSendFlowController(100)
		if err := flow.OpenStream(1); err != nil {
			t.Fatal(err)
		}
		err := flow.UpdateWindow(1, uint32(h2flow.MaxWindowSize)+1)
		if !errors.Is(err, h2flow.ErrFlowControl) {
			t.Fatalf("error = %v, want flow-control error", err)
		}
	})

	t.Run("settings initial window overflow", func(t *testing.T) {
		flow := h2flow.NewSendFlowController(100)
		if err := flow.OpenStream(1); err != nil {
			t.Fatal(err)
		}
		if err := flow.UpdateWindow(1, uint32(h2flow.MaxWindowSize)-100); err != nil {
			t.Fatalf("prepare max stream window: %v", err)
		}
		err := flow.UpdateInitialWindowSize(101)
		var fce *h2flow.FlowControlError
		if !errors.As(err, &fce) {
			t.Fatalf("error = %v, want FlowControlError", err)
		}
		if fce.Level != h2flow.LevelConnection {
			t.Fatalf("level = %s, want connection", fce.Level)
		}
		if window, _ := flow.StreamWindow(1); window != h2flow.MaxWindowSize {
			t.Fatalf("overflowing SETTINGS mutated window to %d", window)
		}
	})

	t.Run("zero increment", func(t *testing.T) {
		flow := h2flow.NewSendFlowController(100)
		if err := flow.OpenStream(1); err != nil {
			t.Fatal(err)
		}
		err := flow.UpdateWindow(1, 0)
		var perr *h2flow.ProtocolError
		if !errors.As(err, &perr) {
			t.Fatalf("error = %v, want ProtocolError", err)
		}
		if perr.Code != h2flow.CodeProtocolError {
			t.Fatalf("code = %d, want PROTOCOL_ERROR", perr.Code)
		}
	})
}

func TestSettingsDeltaAppliesToOpenAndHalfClosedStreams(t *testing.T) {
	flow := h2flow.NewSendFlowController(100)
	if err := flow.OpenStream(1); err != nil {
		t.Fatal(err)
	}
	if err := flow.OpenStream(2); err != nil {
		t.Fatal(err)
	}
	if err := flow.HalfCloseRemote(2); err != nil {
		t.Fatal(err)
	}
	if err := flow.UpdateInitialWindowSize(250); err != nil {
		t.Fatal(err)
	}
	for _, id := range []uint32{1, 2} {
		window, ok := flow.StreamWindow(id)
		if !ok || window != 250 {
			t.Fatalf("stream %d window = %d, want 250", id, window)
		}
	}
	if got := flow.InitialWindowSize(); got != 250 {
		t.Fatalf("initial window = %d, want 250", got)
	}
}
