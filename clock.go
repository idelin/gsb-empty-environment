package taint

import "time"

// Timer is the cancelable timer used by Controller.
type Timer interface {
	C() <-chan time.Time
	Stop() bool
}

// Clock supplies time and timers. It can be replaced to make the controller
// deterministic in tests.
type Clock interface {
	Now() time.Time
	NewTimer(time.Duration) Timer
}

// SystemClock is the default wall-clock implementation.
var SystemClock Clock = realClock{}

type realClock struct{}

func (realClock) Now() time.Time {
	return time.Now()
}

func (realClock) NewTimer(duration time.Duration) Timer {
	return &realTimer{timer: time.NewTimer(duration)}
}

type realTimer struct {
	timer *time.Timer
}

func (timer *realTimer) C() <-chan time.Time {
	return timer.timer.C
}

func (timer *realTimer) Stop() bool {
	return timer.timer.Stop()
}
