// Package wlb implements an Envoy-style weighted least-request load balancer
// combining power-of-two-choices (P2C) sampling, slow-start weight ramping,
// panic-threshold circuit breaking and priority-level spillover.
//
// The balancer is safe for concurrent use. Active-request tracking is
// lock-free; picks never block on other in-flight requests.
package wlb

import "time"

// SlowStartConfig controls how freshly healthy (or freshly connected) hosts
// ramp their effective participation weight to avoid thundering-herd
// overload of cold instances.
//
// While a host is inside its slow-start window its effective weight is
//
//	weight * clamp((elapsed/window)^(1/aggression), minWeightPercent/100, 1)
//
// so it rises continuously from the floor to the full weight over the window.
type SlowStartConfig struct {
	// Window is the slow-start duration. Zero disables slow start.
	Window time.Duration
	// Aggression shapes the ramp curve; the exponent is 1/Aggression.
	// Values > 1 make the ramp steeper early on. Defaults to 1 (linear).
	Aggression float64
	// MinWeightPercent is the floor, in percent of full weight, applied at
	// the very start of the window. Defaults to 10.
	MinWeightPercent float64
}

func (c SlowStartConfig) withDefaults() SlowStartConfig {
	if c.Aggression <= 0 {
		c.Aggression = 1
	}
	if c.MinWeightPercent <= 0 {
		c.MinWeightPercent = 10
	}
	if c.MinWeightPercent > 100 {
		c.MinWeightPercent = 100
	}
	return c
}

// Config tunes a Balancer.
type Config struct {
	// PanicThreshold is the healthy-host percentage below which a priority
	// level stops filtering by health and routes to all of its hosts.
	// Defaults to 50 (percent).
	PanicThreshold float64
	// ChoiceCount is the number of distinct candidates sampled per pick
	// (the smoothing factor of the P2C family). Defaults to 2.
	ChoiceCount int
	// WeightBias is the exponent applied to the effective weight in the
	// least-request score active_requests / effective_weight^bias.
	// Defaults to 1.
	WeightBias float64
	// OverprovisioningFactor scales the traffic share a partially healthy
	// priority level may keep before spilling to lower-priority levels.
	// Defaults to 1.4.
	OverprovisioningFactor float64
	// SlowStart configures the warm-up ramp for newly healthy hosts.
	SlowStart SlowStartConfig
	// Now supplies the clock. Defaults to time.Now; tests may inject a
	// fake clock.
	Now func() time.Time
}

func (c Config) withDefaults() Config {
	if c.PanicThreshold <= 0 {
		c.PanicThreshold = 50
	}
	if c.ChoiceCount <= 0 {
		c.ChoiceCount = 2
	}
	if c.WeightBias <= 0 {
		c.WeightBias = 1
	}
	if c.OverprovisioningFactor <= 0 {
		c.OverprovisioningFactor = 1.4
	}
	c.SlowStart = c.SlowStart.withDefaults()
	if c.Now == nil {
		c.Now = time.Now
	}
	return c
}
