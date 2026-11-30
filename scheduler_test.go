package h2flow_test

import (
	"context"
	"errors"
	"testing"
	"time"

	h2flow "prescreen.local/ps-39f880829e"
)

func TestSchedulerControlPriority(t *testing.T) {
	scheduler := h2flow.NewScheduler(2)
	if err := scheduler.Admit(1); err != nil {
		t.Fatal(err)
	}
	if err := scheduler.EnqueueData(1, []byte("payload")); err != nil {
		t.Fatal(err)
	}
	if err := scheduler.EnqueueControl(h2flow.PingFrame(42, false)); err != nil {
		t.Fatal(err)
	}
	frame, ok, err := scheduler.TryNext()
	if err != nil || !ok {
		t.Fatalf("TryNext = %+v, %v, %v", frame, ok, err)
	}
	if frame.Type != h2flow.FramePing || frame.PingData != 42 {
		t.Fatalf("first frame = %+v, want PING", frame)
	}
	frame, ok, err = scheduler.TryNext()
	if err != nil || !ok {
		t.Fatalf("second TryNext = %+v, %v, %v", frame, ok, err)
	}
	if frame.Type != h2flow.FrameData || string(frame.Data) != "payload" {
		t.Fatalf("second frame = %+v, want DATA", frame)
	}
}

func TestSchedulerMaxConcurrentStreams(t *testing.T) {
	scheduler := h2flow.NewScheduler(2)
	if err := scheduler.Admit(1); err != nil {
		t.Fatal(err)
	}
	if err := scheduler.Admit(2); err != nil {
		t.Fatal(err)
	}
	err := scheduler.Admit(3)
	if !errors.Is(err, h2flow.ErrTooManyStreams) {
		t.Fatalf("third admission error = %v, want ErrTooManyStreams", err)
	}
	scheduler.CloseStream(2)
	if err := scheduler.Admit(3); err != nil {
		t.Fatalf("admission after close: %v", err)
	}
}

func TestSchedulerBlockedStreamDoesNotConsumeRound(t *testing.T) {
	flow := h2flow.NewSendFlowController(10, 10)
	scheduler := h2flow.NewScheduler(2, flow)
	if err := scheduler.Admit(1); err != nil {
		t.Fatal(err)
	}
	if err := scheduler.Admit(2); err != nil {
		t.Fatal(err)
	}
	if err := flow.SendData(1, 10); err != nil {
		t.Fatal(err)
	}
	if err := scheduler.EnqueueData(1, []byte("a")); err != nil {
		t.Fatal(err)
	}
	if err := scheduler.EnqueueData(2, []byte("b")); err != nil {
		t.Fatal(err)
	}

	frame, ok, err := scheduler.TryNext()
	if err != nil || !ok {
		t.Fatalf("TryNext = %+v, %v, %v", frame, ok, err)
	}
	if frame.StreamID != 2 || string(frame.Data) != "b" {
		t.Fatalf("scheduled stream %d data %q, want stream 2", frame.StreamID, frame.Data)
	}
	if !scheduler.Suspended(1) {
		t.Fatal("zero-window stream was not suspended")
	}
	if err := scheduler.OnWindowUpdate(1, 5); err != nil {
		t.Fatal(err)
	}
	if scheduler.Suspended(1) {
		t.Fatal("stream remained suspended after WINDOW_UPDATE")
	}
	frame, ok, err = scheduler.TryNext()
	if err != nil || !ok {
		t.Fatalf("resumed TryNext = %+v, %v, %v", frame, ok, err)
	}
	if frame.StreamID != 1 || string(frame.Data) != "a" {
		t.Fatalf("resumed frame = %+v, want stream 1", frame)
	}
}

func TestSchedulerSettingsCanResumeNegativeStream(t *testing.T) {
	flow := h2flow.NewSendFlowController(100, 100)
	scheduler := h2flow.NewScheduler(1, flow)
	if err := scheduler.Admit(1); err != nil {
		t.Fatal(err)
	}
	if err := flow.SendData(1, 100); err != nil {
		t.Fatal(err)
	}
	if err := scheduler.OnInitialWindowSize(0); err != nil {
		t.Fatal(err)
	}
	if window, _ := flow.StreamWindow(1); window != -100 {
		t.Fatalf("window = %d, want -100", window)
	}
	if err := scheduler.EnqueueData(1, make([]byte, 60)); err != nil {
		t.Fatal(err)
	}
	if frame, ok, err := scheduler.TryNext(); err != nil || ok {
		t.Fatalf("negative stream scheduled: %+v ok=%v err=%v", frame, ok, err)
	}
	if !scheduler.Suspended(1) {
		t.Fatal("negative-window stream not suspended")
	}
	if err := scheduler.OnInitialWindowSize(150); err != nil {
		t.Fatal(err)
	}
	frame, ok, err := scheduler.TryNext()
	if err != nil || !ok {
		t.Fatalf("TryNext after SETTINGS = %+v, %v, %v", frame, ok, err)
	}
	if frame.StreamID != 1 || len(frame.Data) != 50 {
		t.Fatalf("frame = stream %d len %d, want stream 1 len 50", frame.StreamID, len(frame.Data))
	}
}

func TestSchedulerWeightedRoundRobinFairness(t *testing.T) {
	flow := h2flow.NewSendFlowController(65535, 1)
	scheduler := h2flow.NewScheduler(0, flow)
	for id := uint32(1); id <= 3; id++ {
		if err := scheduler.Admit(id, 1); err != nil {
			t.Fatal(err)
		}
	}
	for i := 0; i < 30; i++ {
		id := uint32(i%3 + 1)
		if err := scheduler.EnqueueData(id, []byte{byte(i)}); err != nil {
			t.Fatal(err)
		}
	}
	counts := map[uint32]int{}
	for i := 0; i < 30; i++ {
		frame, ok, err := scheduler.TryNext()
		if err != nil || !ok {
			t.Fatalf("TryNext %d = %+v, %v, %v", i, frame, ok, err)
		}
		counts[frame.StreamID]++
	}
	for id := uint32(1); id <= 3; id++ {
		if counts[id] != 10 {
			t.Fatalf("stream %d got %d frames, want 10 (counts=%v)", id, counts[id], counts)
		}
	}
}

func TestSchedulerWeightRatio(t *testing.T) {
	flow := h2flow.NewSendFlowController(65535, 1)
	scheduler := h2flow.NewScheduler(0, flow)
	if err := scheduler.Admit(1, 3); err != nil {
		t.Fatal(err)
	}
	if err := scheduler.Admit(2, 1); err != nil {
		t.Fatal(err)
	}
	for i := 0; i < 40; i++ {
		if err := scheduler.EnqueueData(1, []byte{1}); err != nil {
			t.Fatal(err)
		}
		if err := scheduler.EnqueueData(2, []byte{2}); err != nil {
			t.Fatal(err)
		}
	}
	counts := map[uint32]int{}
	for i := 0; i < 20; i++ {
		frame, ok, err := scheduler.TryNext()
		if err != nil || !ok {
			t.Fatalf("TryNext = %+v, %v, %v", frame, ok, err)
		}
		counts[frame.StreamID]++
	}
	if counts[1] != 15 || counts[2] != 5 {
		t.Fatalf("weighted counts = %v, want 15:5", counts)
	}
}

func TestSchedulerNextWakesForControlFrame(t *testing.T) {
	scheduler := h2flow.NewScheduler(1)
	go func() {
		time.Sleep(20 * time.Millisecond)
		_ = scheduler.EnqueueControl(h2flow.PingFrame(7, false))
	}()
	ctx, cancel := context.WithTimeout(context.Background(), time.Second)
	defer cancel()
	frame, err := scheduler.Next(ctx)
	if err != nil {
		t.Fatal(err)
	}
	if frame.Type != h2flow.FramePing {
		t.Fatalf("frame = %+v, want PING", frame)
	}
}
