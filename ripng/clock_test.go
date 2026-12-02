package ripng

import (
	"testing"
	"time"
)

func TestVirtualClockDeterministic(t *testing.T) {
	c := NewVirtualClock()
	if !c.Now().Equal(VirtualEpoch) {
		t.Fatalf("initial time = %v, want %v", c.Now(), VirtualEpoch)
	}
	c.Advance(180 * time.Second)
	if !c.Now().Equal(VirtualEpoch.Add(180 * time.Second)) {
		t.Fatalf("time after advance = %v", c.Now())
	}
	c.Set(VirtualEpoch.Add(10 * time.Second)) // backwards moves are ignored
	if !c.Now().Equal(VirtualEpoch.Add(180 * time.Second)) {
		t.Fatal("clock must never move backwards")
	}
	c.Set(VirtualEpoch.Add(200 * time.Second))
	if !c.Now().Equal(VirtualEpoch.Add(200 * time.Second)) {
		t.Fatalf("absolute set failed: %v", c.Now())
	}
}

func TestVirtualClockSleepWakesOnAdvance(t *testing.T) {
	c := NewVirtualClock()
	done := make(chan struct{})
	go func() {
		c.Sleep(120 * time.Second)
		close(done)
	}()

	// Let the sleeping goroutine register on the condition variable.
	time.Sleep(20 * time.Millisecond)
	c.Advance(60 * time.Second)
	select {
	case <-done:
		t.Fatal("sleep returned before enough virtual time elapsed")
	default:
	}
	c.Advance(60 * time.Second)
	select {
	case <-done:
	case <-time.After(time.Second):
		t.Fatal("sleep did not wake after the deadline was reached")
	}
}
