package siptrans

import (
	"testing"
	"time"
)

func TestClockFiresInOrder(t *testing.T) {
	c := NewClock()
	var fired []TimerID
	c.Schedule(3*time.Second, TimerB, func() { fired = append(fired, TimerB) })
	c.Schedule(1*time.Second, TimerA, func() { fired = append(fired, TimerA) })
	c.Schedule(2*time.Second, TimerE, func() { fired = append(fired, TimerE) })

	c.Advance(1500 * time.Millisecond)
	if len(fired) != 1 || fired[0] != TimerA {
		t.Fatalf("after 1.5s want [A], got %v", fired)
	}
	c.Advance(2 * time.Second)
	if len(fired) != 3 || fired[1] != TimerE || fired[2] != TimerB {
		t.Fatalf("after 3.5s want [A E B], got %v", fired)
	}
	if c.Now() != 3500*time.Millisecond {
		t.Fatalf("clock at %v, want 3.5s", c.Now())
	}
}

func TestClockCancel(t *testing.T) {
	c := NewClock()
	fired := false
	tm := c.Schedule(time.Second, TimerA, func() { fired = true })
	tm.Cancel()
	c.Advance(2 * time.Second)
	if fired {
		t.Fatal("cancelled timer fired")
	}
}

func TestClockRescheduleWithinAdvance(t *testing.T) {
	c := NewClock()
	fires := 0
	var again func()
	again = func() {
		fires++
		if fires < 3 {
			c.Schedule(time.Second, TimerA, again)
		}
	}
	c.Schedule(time.Second, TimerA, again)
	c.Advance(2500 * time.Millisecond)
	if fires != 2 {
		t.Fatalf("want 2 fires within 2.5s, got %d", fires)
	}
	c.Advance(time.Second)
	if fires != 3 {
		t.Fatalf("want 3 fires within 3.5s, got %d", fires)
	}
}

func TestClockZeroDelayFiresImmediately(t *testing.T) {
	c := NewClock()
	fired := false
	c.Schedule(0, TimerD, func() { fired = true })
	if !fired {
		t.Fatal("zero-delay timer did not fire synchronously")
	}
	if c.Pending() != 0 {
		t.Fatalf("want no pending timers, got %d", c.Pending())
	}
}
