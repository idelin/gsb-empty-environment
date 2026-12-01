package epsagg

import (
	"errors"
	"time"
)

// Sentinel errors returned by the engine.
var (
	// ErrUnknownCluster is returned when an event or heartbeat references a
	// cluster that was never registered.
	ErrUnknownCluster = errors.New("epsagg: unknown cluster")
	// ErrEmptyEndpointKey is returned when an upsert event carries no key.
	ErrEmptyEndpointKey = errors.New("epsagg: endpoint key is empty")
	// ErrUnknownEventType is returned for an event type that is not supported.
	ErrUnknownEventType = errors.New("epsagg: unknown event type")
)

const (
	// DefaultEndpointWeight is used when Endpoint.Weight is zero.
	DefaultEndpointWeight = 100

	defaultLeaseTimeout = 30 * time.Second
	defaultStaleGrace   = 30 * time.Second
	defaultPanicPercent = 50
	defaultMaxEjectPct  = 50
	defaultSameAZWeight = 100
	defaultSameRegionW  = 40
	defaultCrossRegionW = 10
	defaultDegradedPct  = 50
	defaultRetainedPct  = 25
)

// Config tunes the aggregation, topology weighting and ejection policies.
//
// The zero value is not usable directly: NewEngine fills every unset field
// with documented defaults. Durations and percentages are clamped to valid
// ranges where appropriate.
type Config struct {
	// Now supplies the current time. When nil, time.Now is used. In
	// deterministic simulations pass (*FakeClock).Now.
	Now func() time.Time

	// LeaseTimeout is the heartbeat age after which a cluster is marked Stale.
	LeaseTimeout time.Duration
	// StaleGrace is how long a Stale cluster's endpoints remain routed before
	// lease-driven ejection.
	StaleGrace time.Duration

	// PanicThresholdPercent triggers Panic Mode when the healthy endpoint
	// ratio of a region or of the whole table is strictly below
	// threshold/100. The comparison is exact integer arithmetic, so a ratio
	// exactly equal to the threshold does NOT trigger panic.
	PanicThresholdPercent int
	// MaxEjectionPercent caps the fraction of a panic scope's endpoints that
	// may be ejected. The cap is floor(total * percent / 100). Overflow
	// unhealthy endpoints are retained with reduced weight.
	MaxEjectionPercent int

	// SameAZWeight, SameRegionWeight and CrossRegionWeight are the topology
	// tier coefficients multiplied into an endpoint's effective weight.
	SameAZWeight      int
	SameRegionWeight  int
	CrossRegionWeight int

	// DegradedWeightPercent is the health multiplier for degraded endpoints
	// retained under Panic Mode.
	DegradedWeightPercent int
	// PanicRetainedWeightPercent is the health multiplier for unhealthy
	// endpoints kept because the ejection cap was exhausted.
	PanicRetainedWeightPercent int
}

// topologyConfig is the resolved weight configuration used by RouteTable.Select.
type topologyConfig struct {
	sameAZ      int
	sameRegion  int
	crossRegion int
	degradedPct int
	retainedPct int
}

func (c Config) withDefaults() Config {
	if c.Now == nil {
		c.Now = time.Now
	}
	if c.LeaseTimeout <= 0 {
		c.LeaseTimeout = defaultLeaseTimeout
	}
	if c.StaleGrace <= 0 {
		c.StaleGrace = defaultStaleGrace
	}
	if c.PanicThresholdPercent <= 0 {
		c.PanicThresholdPercent = defaultPanicPercent
	} else if c.PanicThresholdPercent > 100 {
		c.PanicThresholdPercent = 100
	}
	if c.MaxEjectionPercent < 0 {
		c.MaxEjectionPercent = defaultMaxEjectPct
	} else if c.MaxEjectionPercent > 100 {
		c.MaxEjectionPercent = 100
	}
	if c.SameAZWeight <= 0 {
		c.SameAZWeight = defaultSameAZWeight
	}
	if c.SameRegionWeight <= 0 {
		c.SameRegionWeight = defaultSameRegionW
	}
	if c.CrossRegionWeight <= 0 {
		c.CrossRegionWeight = defaultCrossRegionW
	}
	if c.DegradedWeightPercent <= 0 {
		c.DegradedWeightPercent = defaultDegradedPct
	} else if c.DegradedWeightPercent > 100 {
		c.DegradedWeightPercent = 100
	}
	if c.PanicRetainedWeightPercent <= 0 {
		c.PanicRetainedWeightPercent = defaultRetainedPct
	} else if c.PanicRetainedWeightPercent > 100 {
		c.PanicRetainedWeightPercent = 100
	}
	return c
}

func (c Config) topology() topologyConfig {
	return topologyConfig{
		sameAZ:      c.SameAZWeight,
		sameRegion:  c.SameRegionWeight,
		crossRegion: c.CrossRegionWeight,
		degradedPct: c.DegradedWeightPercent,
		retainedPct: c.PanicRetainedWeightPercent,
	}
}
