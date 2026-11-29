package ikev2_test

import (
	"errors"
	"net"
	"sync"
	"testing"

	"formal.local/w30-58556b4b3d/ikev2"
)

func TestReplayWindow_BasicAndSliding(t *testing.T) {
	w := ikev2.NewReplayWindow(8)

	for _, id := range []uint32{5, 6, 7} {
		if err := w.CheckAndRecord(id); err != nil {
			t.Fatalf("fresh ID %d rejected: %v", id, err)
		}
	}
	if err := w.CheckAndRecord(6); !errors.Is(err, ikev2.ErrReplay) {
		t.Fatalf("duplicate ID: expected ErrReplay, got %v", err)
	}
	// Out-of-order but in-window arrival is allowed once.
	if err := w.CheckAndRecord(4); err != nil {
		t.Fatalf("late in-window ID rejected: %v", err)
	}
	if err := w.CheckAndRecord(4); !errors.Is(err, ikev2.ErrReplay) {
		t.Fatalf("second late ID should be replay, got %v", err)
	}
	// Advance the window; old IDs fall behind and are rejected.
	for _, id := range []uint32{8, 9, 10, 11, 12, 13} {
		if err := w.CheckAndRecord(id); err != nil {
			t.Fatalf("advance ID %d: %v", id, err)
		}
	}
	if err := w.CheckAndRecord(4); !errors.Is(err, ikev2.ErrReplay) {
		t.Fatalf("expired ID should be replay, got %v", err)
	}
	// A far jump resets the bitmap instead of shifting it forever.
	if err := w.CheckAndRecord(1000); err != nil {
		t.Fatalf("jump ID rejected: %v", err)
	}
	// 999 is now outside the size-8 window relative to 1000: first arrival is
	// accepted, the duplicate is a replay.
	if err := w.CheckAndRecord(999); err != nil {
		t.Fatalf("fresh out-of-window ID should be accepted, got %v", err)
	}
	if err := w.CheckAndRecord(999); !errors.Is(err, ikev2.ErrReplay) {
		t.Fatalf("duplicate out-of-window ID should be replay, got %v", err)
	}
}

func TestReplayWindow_WrapAround(t *testing.T) {
	w := ikev2.NewReplayWindow(16)
	if err := w.CheckAndRecord(0xffffffff); err != nil {
		t.Fatalf("max uint32 ID: %v", err)
	}
	if err := w.CheckAndRecord(0); err != nil {
		t.Fatalf("wrapped ID 0 should be fresh: %v", err)
	}
	if err := w.CheckAndRecord(0xffffffff); !errors.Is(err, ikev2.ErrReplay) {
		t.Fatalf("pre-wrap ID should now be replay, got %v", err)
	}
	if err := w.CheckAndRecord(1); err != nil {
		t.Fatalf("ID 1 after wrap: %v", err)
	}
}

func TestReplayPair_IndependentDirections(t *testing.T) {
	rp := ikev2.NewReplayPair(32)
	// The same numeric ID is valid independently in each direction.
	if err := rp.CheckAndRecord(ikev2.PeerInitiator, 3); err != nil {
		t.Fatalf("initiator ID 3: %v", err)
	}
	if err := rp.CheckAndRecord(ikev2.PeerResponder, 3); err != nil {
		t.Fatalf("responder ID 3 must be independent: %v", err)
	}
	if err := rp.CheckAndRecord(ikev2.PeerInitiator, 3); !errors.Is(err, ikev2.ErrReplay) {
		t.Fatalf("initiator replay: expected ErrReplay, got %v", err)
	}
	if err := rp.CheckAndRecord(ikev2.PeerResponder, 3); !errors.Is(err, ikev2.ErrReplay) {
		t.Fatalf("responder replay: expected ErrReplay, got %v", err)
	}
}

// Concurrent goroutines hammer one window: each ID is accepted exactly once
// and every duplicate submission is reported as a replay.
func TestReplayWindow_Concurrent(t *testing.T) {
	const uniqueIDs = 128
	const copies = 8
	w := ikev2.NewReplayWindow(64)

	var wg sync.WaitGroup
	var mu sync.Mutex
	accepted := make(map[uint32]int)
	start := make(chan struct{})

	for g := 0; g < copies; g++ {
		wg.Add(1)
		go func() {
			defer wg.Done()
			<-start
			for id := uint32(0); id < uniqueIDs; id++ {
				err := w.CheckAndRecord(id)
				if err == nil {
					mu.Lock()
					accepted[id]++
					mu.Unlock()
				} else if !errors.Is(err, ikev2.ErrReplay) {
					t.Errorf("unexpected error for %d: %v", id, err)
					return
				}
			}
		}()
	}
	close(start)
	wg.Wait()

	if len(accepted) != uniqueIDs {
		t.Fatalf("accepted unique IDs = %d, want %d", len(accepted), uniqueIDs)
	}
	for id, count := range accepted {
		if count != 1 {
			t.Fatalf("ID %d accepted %d times", id, count)
		}
	}
}

// Concurrent IKE_AUTH processing through the engine must serialize replay
// checks so a duplicated message ID is accepted exactly once.
func TestEngine_ConcurrentMessageIDReplay(t *testing.T) {
	e := newTestEngine(t, ikev2.WithWindowSize(64))
	initSPI := spi(42)
	src := net.ParseIP("203.0.113.77")
	_, cookieData := firstContact(t, e, initSPI, src)
	res, err := retryWithIssuedCookie(t, e, initSPI, src, cookieData)
	if err != nil {
		t.Fatalf("SA init: %v", err)
	}

	authPacket := ikev2.BuildMessage(ikev2.Header{
		InitiatorSPI: initSPI,
		ResponderSPI: mustResponderSPI(t, res),
		Version:      ikev2.Version,
		ExchangeType: ikev2.ExchangeIKE_AUTH,
		Flags:        ikev2.FlagInitiator,
		MessageID:    1,
	}, nil)

	const attempts = 64
	var wg sync.WaitGroup
	var okCount, replayCount int
	var mu sync.Mutex
	start := make(chan struct{})
	for i := 0; i < attempts; i++ {
		wg.Add(1)
		go func() {
			defer wg.Done()
			<-start
			_, err := e.HandlePacket(authPacket, src)
			mu.Lock()
			defer mu.Unlock()
			switch {
			case err == nil:
				okCount++
			case errors.Is(err, ikev2.ErrReplay):
				replayCount++
			default:
				t.Errorf("unexpected error: %v", err)
			}
		}()
	}
	close(start)
	wg.Wait()

	if okCount != 1 || replayCount != attempts-1 {
		t.Fatalf("ok=%d replay=%d, want 1/%d", okCount, replayCount, attempts-1)
	}
}
