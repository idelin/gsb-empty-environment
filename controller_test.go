package taint

import (
	"sync"
	"testing"
	"time"
)

type fakeClock struct {
	mu     sync.Mutex
	now    time.Time
	timers []*fakeTimer
}

type fakeTimer struct {
	clock    *fakeClock
	deadline time.Time
	channel  chan time.Time

	mu      sync.Mutex
	stopped bool
	fired   bool
}

func newFakeClock(start time.Time) *fakeClock {
	return &fakeClock{now: start}
}

func (clock *fakeClock) Now() time.Time {
	clock.mu.Lock()
	defer clock.mu.Unlock()
	return clock.now
}

func (clock *fakeClock) NewTimer(duration time.Duration) Timer {
	clock.mu.Lock()
	defer clock.mu.Unlock()
	timer := &fakeTimer{
		clock:    clock,
		deadline: clock.now.Add(duration),
		channel:  make(chan time.Time, 1),
	}
	clock.timers = append(clock.timers, timer)
	return timer
}

func (clock *fakeClock) Advance(duration time.Duration) {
	clock.mu.Lock()
	target := clock.now.Add(duration)
	clock.mu.Unlock()

	for {
		clock.mu.Lock()
		if !clock.now.Before(target) {
			clock.now = target
			clock.mu.Unlock()
			return
		}

		next := target
		var due []*fakeTimer
		for _, timer := range clock.timers {
			timer.mu.Lock()
			active := !timer.stopped && !timer.fired
			deadline := timer.deadline
			timer.mu.Unlock()
			if !active || deadline.Before(clock.now) || deadline.After(target) {
				continue
			}
			if deadline.Before(next) {
				next = deadline
				due = due[:0]
			}
			if deadline.Equal(next) {
				due = append(due, timer)
			}
		}

		if len(due) == 0 {
			clock.now = target
			clock.mu.Unlock()
			return
		}
		clock.now = next
		clock.mu.Unlock()

		for _, timer := range due {
			timer.fire(next)
		}
	}
}

func (timer *fakeTimer) C() <-chan time.Time {
	return timer.channel
}

func (timer *fakeTimer) Stop() bool {
	timer.mu.Lock()
	defer timer.mu.Unlock()
	if timer.stopped || timer.fired {
		return false
	}
	timer.stopped = true
	return true
}

func (timer *fakeTimer) fire(now time.Time) {
	timer.mu.Lock()
	if timer.stopped || timer.fired {
		timer.mu.Unlock()
		return
	}
	timer.fired = true
	timer.mu.Unlock()
	timer.channel <- now
}

func waitForEvent(t *testing.T, events <-chan EvictionEvent) EvictionEvent {
	t.Helper()
	select {
	case event := <-events:
		return event
	case <-time.After(2 * time.Second):
		t.Fatal("timed out waiting for eviction")
		return EvictionEvent{}
	}
}

func assertNoEvent(t *testing.T, events <-chan EvictionEvent) {
	t.Helper()
	select {
	case event := <-events:
		t.Fatalf("unexpected eviction: %#v", event)
	case <-time.After(75 * time.Millisecond):
	}
}

func eventChannel(buffer int) (chan EvictionEvent, func(EvictionEvent)) {
	events := make(chan EvictionEvent, buffer)
	return events, func(event EvictionEvent) {
		events <- event
	}
}

func TestControllerExtendsGraceFromOriginalTaintTime(t *testing.T) {
	base := time.Unix(10_000, 0)
	clock := newFakeClock(base)
	events, handler := eventChannel(1)
	controller := NewController(WithClock(clock), WithEvictionHandler(handler))
	defer controller.Stop()

	taints := []Taint{{Key: "spot", Effect: EffectNoExecute}}
	tolerations := []Toleration{
		{Key: "spot", Operator: TolerationOpExists, Effect: EffectNoExecute, TolerationSeconds: seconds(10)},
	}

	decision := controller.Update(taints, tolerations)
	assertDeadline(t, decision, base.Add(10*time.Second))

	clock.Advance(5 * time.Second)
	tolerations[0].TolerationSeconds = seconds(20)
	decision = controller.Update(taints, tolerations)
	assertDeadline(t, decision, base.Add(20*time.Second))

	clock.Advance(5 * time.Second)
	assertNoEvent(t, events)

	clock.Advance(10 * time.Second)
	event := waitForEvent(t, events)
	if event.Reason != ReasonGracePeriodElapsed {
		t.Fatalf("reason = %q, want grace elapsed", event.Reason)
	}
	if !event.At.Equal(base.Add(20 * time.Second)) {
		t.Fatalf("eviction time = %v, want %v", event.At, base.Add(20*time.Second))
	}
	if !controller.Evicted() {
		t.Fatal("controller did not mark Pod evicted")
	}
}

func TestControllerShortensGraceUsingOriginalTaintTime(t *testing.T) {
	base := time.Unix(11_000, 0)
	clock := newFakeClock(base)
	events, handler := eventChannel(1)
	controller := NewController(WithClock(clock), WithEvictionHandler(handler))
	defer controller.Stop()

	taints := []Taint{{Key: "spot", Effect: EffectNoExecute}}
	tolerations := []Toleration{
		{Key: "spot", Operator: TolerationOpExists, Effect: EffectNoExecute, TolerationSeconds: seconds(30)},
	}
	controller.Update(taints, tolerations)

	clock.Advance(4 * time.Second)
	tolerations[0].TolerationSeconds = seconds(5)
	decision := controller.Update(taints, tolerations)
	assertDeadline(t, decision, base.Add(5*time.Second))

	clock.Advance(time.Second)
	event := waitForEvent(t, events)
	if !event.At.Equal(base.Add(5 * time.Second)) {
		t.Fatalf("eviction time = %v, want %v", event.At, base.Add(5*time.Second))
	}
}

func TestControllerCancelsAndRestartsAfterTaintChurn(t *testing.T) {
	base := time.Unix(12_000, 0)
	clock := newFakeClock(base)
	events, handler := eventChannel(1)
	controller := NewController(WithClock(clock), WithEvictionHandler(handler))
	defer controller.Stop()

	tolerations := []Toleration{
		{Key: "spot", Operator: TolerationOpExists, Effect: EffectNoExecute, TolerationSeconds: seconds(5)},
	}
	taint := Taint{Key: "spot", Effect: EffectNoExecute}

	controller.Update([]Taint{taint}, tolerations)
	clock.Advance(2 * time.Second)
	controller.Update(nil, tolerations)
	clock.Advance(3 * time.Second)
	assertNoEvent(t, events)

	clock.Advance(time.Second)
	decision := controller.Update([]Taint{taint}, tolerations)
	assertDeadline(t, decision, base.Add(11*time.Second))

	clock.Advance(4 * time.Second)
	assertNoEvent(t, events)
	clock.Advance(time.Second)
	event := waitForEvent(t, events)
	if !event.At.Equal(base.Add(11 * time.Second)) {
		t.Fatalf("eviction time = %v, want %v", event.At, base.Add(11*time.Second))
	}
}

func TestControllerUntoleratedNoExecuteEvictsImmediately(t *testing.T) {
	base := time.Unix(13_000, 0)
	clock := newFakeClock(base)
	events, handler := eventChannel(1)
	controller := NewController(WithClock(clock), WithEvictionHandler(handler))
	defer controller.Stop()

	decision := controller.Update(
		[]Taint{
			{Key: "known", Effect: EffectNoExecute},
			{Key: "unknown", Effect: EffectNoExecute},
		},
		[]Toleration{
			{Key: "known", Operator: TolerationOpExists, Effect: EffectNoExecute, TolerationSeconds: seconds(60)},
		},
	)
	if decision.NoExecute.Action != NoExecuteEvictNow {
		t.Fatalf("action = %v, want immediate", decision.NoExecute.Action)
	}
	event := waitForEvent(t, events)
	if event.Reason != ReasonUntoleratedNoExecute {
		t.Fatalf("reason = %q, want untolerated", event.Reason)
	}
	if len(event.Violations) != 1 || event.Violations[0].Key != "unknown" {
		t.Fatalf("violations = %#v", event.Violations)
	}
}

func TestControllerTolerationUpdateEvictsAndCancelsOldTimer(t *testing.T) {
	base := time.Unix(13_500, 0)
	clock := newFakeClock(base)
	events, handler := eventChannel(1)
	controller := NewController(WithClock(clock), WithEvictionHandler(handler))
	defer controller.Stop()

	taints := []Taint{{Key: "spot", Effect: EffectNoExecute}}
	tolerations := []Toleration{
		{Key: "spot", Operator: TolerationOpExists, Effect: EffectNoExecute, TolerationSeconds: seconds(10)},
	}
	controller.Update(taints, tolerations)
	clock.Advance(2 * time.Second)

	decision := controller.Update(taints, nil)
	if decision.NoExecute.Action != NoExecuteEvictNow {
		t.Fatalf("action = %v, want immediate", decision.NoExecute.Action)
	}
	event := waitForEvent(t, events)
	if event.Reason != ReasonUntoleratedNoExecute {
		t.Fatalf("reason = %q, want untolerated", event.Reason)
	}

	clock.Advance(20 * time.Second)
	assertNoEvent(t, events)
}

func TestControllerHonorsExplicitTimeAdded(t *testing.T) {
	base := time.Unix(13_750, 0)
	clock := newFakeClock(base)
	events, handler := eventChannel(1)
	controller := NewController(WithClock(clock), WithEvictionHandler(handler))
	defer controller.Stop()

	taints := []Taint{{
		Key:       "spot",
		Effect:    EffectNoExecute,
		TimeAdded: timePointer(base.Add(-5 * time.Second)),
	}}
	tolerations := []Toleration{
		{Key: "spot", Operator: TolerationOpExists, Effect: EffectNoExecute, TolerationSeconds: seconds(10)},
	}
	decision := controller.Update(taints, tolerations)
	assertDeadline(t, decision, base.Add(5*time.Second))

	clock.Advance(5 * time.Second)
	event := waitForEvent(t, events)
	if !event.At.Equal(base.Add(5 * time.Second)) {
		t.Fatalf("eviction time = %v, want %v", event.At, base.Add(5*time.Second))
	}
}

func TestControllerTaintRecoveryAvoidsFalseEviction(t *testing.T) {
	base := time.Unix(14_000, 0)
	clock := newFakeClock(base)
	events, handler := eventChannel(1)
	controller := NewController(WithClock(clock), WithEvictionHandler(handler))
	defer controller.Stop()

	taints := []Taint{
		{Key: "a", Effect: EffectNoExecute},
		{Key: "b", Effect: EffectNoExecute},
	}
	tolerations := []Toleration{
		{Key: "a", Operator: TolerationOpExists, Effect: EffectNoExecute, TolerationSeconds: seconds(4)},
		{Key: "b", Operator: TolerationOpExists, Effect: EffectNoExecute, TolerationSeconds: seconds(9)},
	}
	controller.Update(taints, tolerations)
	clock.Advance(2 * time.Second)

	controller.Update(nil, tolerations)
	clock.Advance(2 * time.Second)
	assertNoEvent(t, events)

	taints = []Taint{
		{Key: "a", Effect: EffectNoExecute},
		{Key: "b", Effect: EffectNoExecute},
	}
	controller.Update(taints, tolerations)
	clock.Advance(3 * time.Second)
	assertNoEvent(t, events)

	clock.Advance(time.Second)
	event := waitForEvent(t, events)
	if !event.At.Equal(base.Add(8 * time.Second)) {
		t.Fatalf("eviction time = %v, want %v", event.At, base.Add(8*time.Second))
	}
}

func TestControllerStopCancelsPendingTimer(t *testing.T) {
	base := time.Unix(16_000, 0)
	clock := newFakeClock(base)
	events, handler := eventChannel(1)
	controller := NewController(WithClock(clock), WithEvictionHandler(handler))

	controller.Update(
		[]Taint{{Key: "spot", Effect: EffectNoExecute}},
		[]Toleration{{Key: "spot", Operator: TolerationOpExists, Effect: EffectNoExecute, TolerationSeconds: seconds(5)}},
	)
	controller.Stop()
	clock.Advance(5 * time.Second)
	assertNoEvent(t, events)
}

func assertDeadline(t *testing.T, decision Decision, expected time.Time) {
	t.Helper()
	if decision.NoExecute.Action != NoExecuteSchedule {
		t.Fatalf("action = %v, want schedule", decision.NoExecute.Action)
	}
	if !decision.NoExecute.Deadline.Equal(expected) {
		t.Fatalf("deadline = %v, want %v", decision.NoExecute.Deadline, expected)
	}
}
