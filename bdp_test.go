package h2flow_test

import (
	"testing"
	"time"

	h2flow "prescreen.local/ps-39f880829e"
)

func TestBDPGrowsOnHighBandwidthHighLatency(t *testing.T) {
	const (
		minWindow = 64 << 10
		maxWindow = 8 << 20
	)
	estimator := h2flow.NewBDPEstimator(h2flow.BDPConfig{
		MinWindow: minWindow,
		MaxWindow: maxWindow,
		Gain:      2,
		Smoothing: 0.5,
	})
	start := time.Unix(100, 0)
	estimator.SetWindowLimited(true, start)

	previous := estimator.TargetWindow()
	for i := 0; i < 4; i++ {
		id := uint64(i + 1)
		sent := start.Add(time.Duration(i) * time.Second)
		if !estimator.PingSent(id, sent) {
			t.Fatalf("ping %d was not sampled", id)
		}
		estimator.ObserveData(h2flow.DirectionReceive, 4<<20, sent.Add(50*time.Millisecond), true)
		update, ok := estimator.PingAck(id, sent.Add(100*time.Millisecond))
		if !ok {
			t.Fatalf("ping %d produced no BDP sample", id)
		}
		if update.TargetWindow < previous {
			t.Fatalf("target shrank from %d to %d", previous, update.TargetWindow)
		}
		if update.TargetWindow > maxWindow {
			t.Fatalf("target %d exceeds max %d", update.TargetWindow, maxWindow)
		}
		previous = update.TargetWindow
	}
	if got := estimator.TargetWindow(); got <= minWindow {
		t.Fatalf("target = %d, want growth above %d", got, minWindow)
	}
	if got := estimator.TargetWindow(); got != maxWindow {
		t.Fatalf("target = %d, want max %d for 4 MiB per 100ms RTT", got, maxWindow)
	}
}

func TestBDPDoesNotSampleWithoutContinuousWindowLimit(t *testing.T) {
	estimator := h2flow.NewBDPEstimator(h2flow.BDPConfig{
		MinWindow: 64 << 10,
		MaxWindow: 8 << 20,
	})
	start := time.Unix(200, 0)
	if estimator.PingSent(1, start) {
		t.Fatal("PING without a window-limited connection should not sample")
	}
	estimator.ObserveData(h2flow.DirectionSend, 4<<20, start.Add(50*time.Millisecond), false)
	if update, ok := estimator.PingAck(1, start.Add(100*time.Millisecond)); ok {
		t.Fatalf("unexpected BDP update: %+v", update)
	}
	if got := estimator.TargetWindow(); got != 64<<10 {
		t.Fatalf("target changed to %d without a valid sample", got)
	}
}

func TestBDPTargetNeverShrinks(t *testing.T) {
	estimator := h2flow.NewBDPEstimator(h2flow.BDPConfig{
		MinWindow: 64 << 10,
		MaxWindow: 8 << 20,
		Gain:      2,
		Smoothing: 1,
	})
	start := time.Unix(300, 0)
	estimator.SetWindowLimited(true, start)
	if !estimator.PingSent(1, start) {
		t.Fatal("first ping not sampled")
	}
	estimator.ObserveData(h2flow.DirectionReceive, 4<<20, start.Add(10*time.Millisecond), true)
	if _, ok := estimator.PingAck(1, start.Add(100*time.Millisecond)); !ok {
		t.Fatal("first ping ack rejected")
	}
	high := estimator.TargetWindow()

	if !estimator.PingSent(2, start.Add(time.Second)) {
		t.Fatal("second ping not sampled")
	}
	estimator.ObserveData(h2flow.DirectionReceive, 1, start.Add(time.Second+10*time.Millisecond), true)
	if _, ok := estimator.PingAck(2, start.Add(2*time.Second)); !ok {
		t.Fatal("second ping ack rejected")
	}
	if got := estimator.TargetWindow(); got < high {
		t.Fatalf("target shrank from %d to %d", high, got)
	}
}

func TestBDPAdjustReceiveWindowsEmitsSettingsAndUpdates(t *testing.T) {
	estimator := h2flow.NewBDPEstimator(h2flow.BDPConfig{
		MinWindow: 64 << 10,
		MaxWindow: 8 << 20,
		Gain:      2,
		Smoothing: 1,
	})
	receiver := h2flow.NewReceiveFlowController(100)
	if err := receiver.OpenStream(7); err != nil {
		t.Fatal(err)
	}
	start := time.Unix(400, 0)
	estimator.SetWindowLimited(true, start)
	if !estimator.PingSent(1, start) {
		t.Fatal("ping not sampled")
	}
	estimator.ObserveData(h2flow.DirectionReceive, 4<<20, start.Add(10*time.Millisecond), true)
	update, ok := estimator.PingAck(1, start.Add(100*time.Millisecond))
	if !ok || !update.Changed {
		t.Fatalf("BDP update = %+v, ok=%v", update, ok)
	}

	frames, err := estimator.AdjustReceiveWindows(receiver)
	if err != nil {
		t.Fatal(err)
	}
	if len(frames) != 3 {
		t.Fatalf("adjustment frames = %d, want settings+connection+stream", len(frames))
	}
	if frames[0].Type != h2flow.FrameSettings {
		t.Fatalf("first frame type = %d, want SETTINGS", frames[0].Type)
	}
	if frames[1].Type != h2flow.FrameWindowUpdate || frames[1].StreamID != 0 {
		t.Fatalf("second frame = %+v, want connection WINDOW_UPDATE", frames[1])
	}
	if frames[2].Type != h2flow.FrameWindowUpdate || frames[2].StreamID != 7 {
		t.Fatalf("third frame = %+v, want stream WINDOW_UPDATE", frames[2])
	}
	if got := receiver.InitialWindowSize(); got != update.TargetWindow {
		t.Fatalf("initial window = %d, want %d", got, update.TargetWindow)
	}
	if got := receiver.ConnectionWindow(); got != int64(update.TargetWindow) {
		t.Fatalf("connection window = %d, want %d", got, update.TargetWindow)
	}
	if got, _ := receiver.StreamWindow(7); got != int64(update.TargetWindow) {
		t.Fatalf("stream window = %d, want %d", got, update.TargetWindow)
	}
}
