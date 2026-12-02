package alertrouter

import (
	"errors"
	"math"
	"time"
)

// FlapOutcome is the result of feeding one status observation to a detector.
type FlapOutcome struct {
	// Started reports that the detector entered the flapping regime on this
	// observation.
	Started bool
	// Recovered reports that the detector left the flapping regime on this
	// observation, which can only happen below the low threshold.
	Recovered bool
	// Flapping is the detector state after the observation.
	Flapping bool
	// Rate is the current flip rate, in flips per minute.
	Rate float64
}

// FlapDetector tracks the status flip rate of one alert instance and applies
// a two-threshold hysteresis: enter the flapping regime at or above HighRate
// and leave it only at or below LowRate.
type FlapDetector interface {
	// Observe records a status observation. flipped indicates whether the
	// status differs from the previous observation (the first observation
	// never counts as a flip). now is the observation timestamp.
	Observe(status AlertStatus, flipped bool, now time.Time) FlapOutcome
	// Decay recomputes the rate without adding a flip. Sliding-window
	// implementations prune expired flips; EWMA implementations age the
	// estimate using the elapsed time. It returns the post-decay state.
	Decay(now time.Time) FlapOutcome
	// Rate returns the current flip rate in flips per minute.
	Rate() float64
	// IsFlapping reports the current hysteresis state.
	IsFlapping() bool
}

func validateThresholds(low, high float64) error {
	if low < 0 || high < 0 {
		return errors.New("alertrouter: flap thresholds must be non-negative")
	}
	if low >= high {
		return errors.New("alertrouter: low flap threshold must be below high threshold")
	}
	return nil
}

// WindowFlapDetector counts status flips inside a sliding time window.
//
// The rate is the number of flips within Window, normalized to flips per
// minute. On every observation and every Decay call, flips older than Window
// are pruned, so an alert that stops flipping naturally cools down without
// any further traffic.
type WindowFlapDetector struct {
	window   time.Duration
	lowRate  float64
	highRate float64
	flips    []time.Time
	flapping bool
	lastRate float64
}

// NewWindowFlapDetector builds a sliding-window detector. highRate is the
// entry threshold and lowRate the exit threshold, both in flips per minute;
// lowRate must be strictly below highRate.
func NewWindowFlapDetector(window time.Duration, lowRate, highRate float64) (*WindowFlapDetector, error) {
	if window <= 0 {
		return nil, errors.New("alertrouter: flap window must be positive")
	}
	if err := validateThresholds(lowRate, highRate); err != nil {
		return nil, err
	}
	return &WindowFlapDetector{
		window:   window,
		lowRate:  lowRate,
		highRate: highRate,
	}, nil
}

func (d *WindowFlapDetector) prune(now time.Time) {
	cutoff := now.Add(-d.window)
	keep := d.flips[:0]
	for _, t := range d.flips {
		if t.After(cutoff) {
			keep = append(keep, t)
		}
	}
	d.flips = keep
}

func (d *WindowFlapDetector) computeRate() float64 {
	minutes := d.window.Minutes()
	return float64(len(d.flips)) / minutes
}

func (d *WindowFlapDetector) transition(now time.Time) FlapOutcome {
	d.prune(now)
	d.lastRate = d.computeRate()
	outcome := FlapOutcome{Flapping: d.flapping, Rate: d.lastRate}
	if !d.flapping && d.lastRate >= d.highRate {
		d.flapping = true
		outcome.Started = true
	} else if d.flapping && d.lastRate <= d.lowRate {
		d.flapping = false
		outcome.Recovered = true
	}
	outcome.Flapping = d.flapping
	return outcome
}

// Observe implements FlapDetector.
func (d *WindowFlapDetector) Observe(_ AlertStatus, flipped bool, now time.Time) FlapOutcome {
	if flipped {
		d.flips = append(d.flips, now)
	}
	return d.transition(now)
}

// Decay implements FlapDetector.
func (d *WindowFlapDetector) Decay(now time.Time) FlapOutcome {
	return d.transition(now)
}

// Rate implements FlapDetector.
func (d *WindowFlapDetector) Rate() float64 { return d.lastRate }

// IsFlapping implements FlapDetector.
func (d *WindowFlapDetector) IsFlapping() bool { return d.flapping }

// EWMAFlapDetector estimates the flip rate with an exponentially weighted
// moving average.
//
// Each flip contributes an instantaneous impulse; between flips the estimate
// decays with half-life HalfLife, so rate(t) = rate * 2^(-elapsed/HalfLife).
// The same hysteresis as the window detector is applied on top of the
// estimate.
type EWMAFlapDetector struct {
	halfLife time.Duration
	lowRate  float64
	highRate float64

	flapping bool
	rate     float64
	last     time.Time
}

// NewEWMAFlapDetector builds an EWMA detector. Thresholds are flips per
// minute and lowRate must be strictly below highRate.
func NewEWMAFlapDetector(halfLife time.Duration, lowRate, highRate float64) (*EWMAFlapDetector, error) {
	if halfLife <= 0 {
		return nil, errors.New("alertrouter: ewma half-life must be positive")
	}
	if err := validateThresholds(lowRate, highRate); err != nil {
		return nil, err
	}
	return &EWMAFlapDetector{
		halfLife: halfLife,
		lowRate:  lowRate,
		highRate: highRate,
	}, nil
}

func (d *EWMAFlapDetector) age(now time.Time) {
	if d.last.IsZero() {
		d.last = now
		return
	}
	if !now.After(d.last) {
		return
	}
	elapsed := now.Sub(d.last).Seconds()
	halfLives := elapsed / d.halfLife.Seconds()
	// Equivalent to 2^(-halfLives): exp(-ln(2) * halfLives).
	d.rate = d.rate * math.Exp(-math.Ln2*halfLives)
	d.last = now
	if d.rate < 1e-9 {
		d.rate = 0
	}
}

func (d *EWMAFlapDetector) step(now time.Time) FlapOutcome {
	d.age(now)
	outcome := FlapOutcome{Flapping: d.flapping, Rate: d.rate}
	if !d.flapping && d.rate >= d.highRate {
		d.flapping = true
		outcome.Started = true
	} else if d.flapping && d.rate <= d.lowRate {
		d.flapping = false
		outcome.Recovered = true
	}
	outcome.Flapping = d.flapping
	return outcome
}

// Observe implements FlapDetector.
func (d *EWMAFlapDetector) Observe(_ AlertStatus, flipped bool, now time.Time) FlapOutcome {
	d.age(now)
	if flipped {
		// One flip per minute is the unit impulse; repeated flips stack.
		d.rate += 1
	}
	return d.step(now)
}

// Decay implements FlapDetector.
func (d *EWMAFlapDetector) Decay(now time.Time) FlapOutcome {
	return d.step(now)
}

// Rate implements FlapDetector.
func (d *EWMAFlapDetector) Rate() float64 { return d.rate }

// IsFlapping implements FlapDetector.
func (d *EWMAFlapDetector) IsFlapping() bool { return d.flapping }
