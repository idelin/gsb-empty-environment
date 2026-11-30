package h2flow_test

import (
	"errors"
	"testing"

	h2flow "prescreen.local/ps-39f880829e"
)

func TestReceiveDelayedWindowUpdateAtQuarterThreshold(t *testing.T) {
	receiver, err := h2flow.NewReceiveFlowControllerWithConfig(h2flow.ReceiveConfig{
		InitialWindowSize:      100,
		ConnectionWindow:       100,
		MaxStreamWindow:        100,
		MaxConnectionWindow:    100,
		UpdateThresholdDivisor: 4,
	})
	if err != nil {
		t.Fatal(err)
	}
	if err := receiver.OpenStream(1); err != nil {
		t.Fatal(err)
	}
	if err := receiver.ReceiveData(1, 60); err != nil {
		t.Fatal(err)
	}
	if got := receiver.Unconsumed(1); got != 60 {
		t.Fatalf("unconsumed = %d, want 60", got)
	}
	if window, _ := receiver.StreamWindow(1); window != 40 {
		t.Fatalf("receive window = %d, want 40", window)
	}

	frames, err := receiver.Consume(1, 20)
	if err != nil {
		t.Fatal(err)
	}
	if len(frames) != 0 {
		t.Fatalf("early consume emitted %d updates, want 0", len(frames))
	}
	if got := receiver.PendingUpdate(1); got != 20 {
		t.Fatalf("pending update = %d, want 20", got)
	}

	frames, err = receiver.Consume(1, 5)
	if err != nil {
		t.Fatal(err)
	}
	if len(frames) != 2 {
		t.Fatalf("threshold consume emitted %d updates, want stream+connection", len(frames))
	}
	if frames[0].Type != h2flow.FrameWindowUpdate || frames[0].StreamID != 1 || frames[0].Increment != 25 {
		t.Fatalf("stream update = %+v", frames[0])
	}
	if frames[1].Type != h2flow.FrameWindowUpdate || frames[1].StreamID != 0 || frames[1].Increment != 25 {
		t.Fatalf("connection update = %+v", frames[1])
	}
	if window, _ := receiver.StreamWindow(1); window != 65 {
		t.Fatalf("stream window after update = %d, want 65", window)
	}
	if got := receiver.PendingUpdate(1); got != 0 {
		t.Fatalf("pending update after emit = %d, want 0", got)
	}
	if got := receiver.Unconsumed(1); got != 35 {
		t.Fatalf("unconsumed after consume = %d, want 35", got)
	}
}

func TestReceiveRejectsOverflowWithoutConsumingQuota(t *testing.T) {
	t.Run("stream", func(t *testing.T) {
		receiver, err := h2flow.NewReceiveFlowControllerWithConfig(h2flow.ReceiveConfig{
			InitialWindowSize:   50,
			ConnectionWindow:    100,
			MaxStreamWindow:     100,
			MaxConnectionWindow: 100,
		})
		if err != nil {
			t.Fatal(err)
		}
		if err := receiver.OpenStream(1); err != nil {
			t.Fatal(err)
		}
		err = receiver.ReceiveData(1, 51)
		var fce *h2flow.FlowControlError
		if !errors.As(err, &fce) {
			t.Fatalf("error = %v, want FlowControlError", err)
		}
		if fce.Level != h2flow.LevelStream || fce.StreamID != 1 {
			t.Fatalf("level/stream = %s/%d, want stream/1", fce.Level, fce.StreamID)
		}
		if window, _ := receiver.StreamWindow(1); window != 50 {
			t.Fatalf("window changed to %d after rejected DATA", window)
		}
		if got := receiver.Unconsumed(1); got != 0 {
			t.Fatalf("unconsumed = %d after rejected DATA", got)
		}
	})

	t.Run("connection", func(t *testing.T) {
		receiver, err := h2flow.NewReceiveFlowControllerWithConfig(h2flow.ReceiveConfig{
			InitialWindowSize:   100,
			ConnectionWindow:    20,
			MaxStreamWindow:     100,
			MaxConnectionWindow: 20,
		})
		if err != nil {
			t.Fatal(err)
		}
		if err := receiver.OpenStream(1); err != nil {
			t.Fatal(err)
		}
		err = receiver.ReceiveData(1, 21)
		var fce *h2flow.FlowControlError
		if !errors.As(err, &fce) {
			t.Fatalf("error = %v, want FlowControlError", err)
		}
		if fce.Level != h2flow.LevelConnection {
			t.Fatalf("level = %s, want connection", fce.Level)
		}
		if got := receiver.ConnectionWindow(); got != 20 {
			t.Fatalf("connection window = %d after rejected DATA", got)
		}
	})
}

func TestReceiveDynamicWindowGrowth(t *testing.T) {
	receiver, err := h2flow.NewReceiveFlowControllerWithConfig(h2flow.ReceiveConfig{
		InitialWindowSize:   100,
		ConnectionWindow:    100,
		MaxStreamWindow:     4096,
		MaxConnectionWindow: 4096,
	})
	if err != nil {
		t.Fatal(err)
	}
	if err := receiver.OpenStream(1); err != nil {
		t.Fatal(err)
	}
	if err := receiver.ReceiveData(1, 100); err != nil {
		t.Fatal(err)
	}
	frames, err := receiver.Consume(1, 100)
	if err != nil {
		t.Fatal(err)
	}
	if len(frames) != 2 {
		t.Fatalf("consume updates = %d, want 2", len(frames))
	}

	frame, ok, err := receiver.GrowStreamWindow(1, 4096)
	if err != nil {
		t.Fatal(err)
	}
	if !ok || frame.Increment != 3996 {
		t.Fatalf("stream growth = %+v, ok=%v; want increment 3996", frame, ok)
	}
	if window, _ := receiver.StreamWindow(1); window != 4096 {
		t.Fatalf("stream window = %d, want 4096", window)
	}
	if _, ok, err := receiver.GrowStreamWindow(1, 2048); err != nil || ok {
		t.Fatalf("shrink must not emit update: ok=%v err=%v", ok, err)
	}
}

func TestReceiveFlushAll(t *testing.T) {
	receiver := h2flow.NewReceiveFlowController(100)
	if err := receiver.OpenStream(2); err != nil {
		t.Fatal(err)
	}
	if err := receiver.OpenStream(1); err != nil {
		t.Fatal(err)
	}
	if err := receiver.ReceiveData(1, 10); err != nil {
		t.Fatal(err)
	}
	if err := receiver.ReceiveData(2, 10); err != nil {
		t.Fatal(err)
	}
	if _, err := receiver.Consume(1, 10); err != nil {
		t.Fatal(err)
	}
	if _, err := receiver.Consume(2, 10); err != nil {
		t.Fatal(err)
	}
	frames := receiver.FlushAll()
	if len(frames) != 3 {
		t.Fatalf("flush frames = %d, want 3", len(frames))
	}
	if frames[0].StreamID != 1 || frames[1].StreamID != 2 || frames[2].StreamID != 0 {
		t.Fatalf("flush order = %d,%d,%d, want 1,2,0",
			frames[0].StreamID, frames[1].StreamID, frames[2].StreamID)
	}
}
