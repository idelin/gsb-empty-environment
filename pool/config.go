package pool

import (
	"errors"
	"fmt"
	"time"
)

// Sentinel errors returned by the controller.
var (
	ErrInvalidConfig             = errors.New("pool: invalid function config")
	ErrUnknownFunction           = errors.New("pool: unknown function")
	ErrFunctionAlreadyRegistered = errors.New("pool: function already registered")
	ErrDuplicateRequest          = errors.New("pool: duplicate request id")
	ErrRequestNotFound           = errors.New("pool: request not found")
	ErrRequestNotRunning         = errors.New("pool: request is not running")
)

// DefaultPeakWindow is the sliding-window length used when Config.PeakWindow
// is left zero.
const DefaultPeakWindow = 10 * time.Second

// Config describes the concurrency and scaling policy of one function.
//
// A Manager hosts one independent Pool per registered function (or
// tenant/function pair); all limits are enforced per function.
type Config struct {
	// FunctionID uniquely identifies the function inside the Manager.
	FunctionID string

	// Tenant is an optional label for multi-tenant accounting and inspection.
	Tenant string

	// MaxConcurrency is the maximum number of concurrent requests a single
	// instance may serve. Must be >= 1.
	MaxConcurrency int

	// MinInstances is the number of resident Active instances that are kept
	// even at zero traffic. Must be >= 0 and <= MaxInstances.
	MinInstances int

	// MaxInstances is the hard upper bound on live instances
	// (starting + active + warm + draining). The controller never creates
	// more instances. Must be >= 1.
	MaxInstances int

	// WarmPoolSize is the target number of ready, idle standby instances
	// maintained in the warm pool. A borrowed warm instance is promoted to
	// Active and the pool is replenished up to this target, subject to
	// MaxInstances.
	WarmPoolSize int

	// ColdStartDuration is the time a newly created instance spends
	// starting before it can serve requests. Zero means instant readiness.
	ColdStartDuration time.Duration

	// ScaleDownCooldown is the minimum interval that must elapse after a
	// traffic-driven scale-up and after the previous scale-down wave before
	// another scale-down is allowed. Zero disables the cooldown gate.
	ScaleDownCooldown time.Duration

	// PeakWindow is the sliding window over which peak total concurrency is
	// measured for scale-down decisions. Zero defaults to DefaultPeakWindow.
	PeakWindow time.Duration
}

// normalized returns a copy with defaults applied and validates the policy.
func (c Config) normalized() (Config, error) {
	if c.FunctionID == "" {
		return c, fmt.Errorf("%w: FunctionID is required", ErrInvalidConfig)
	}
	if c.MaxConcurrency < 1 {
		return c, fmt.Errorf("%w: MaxConcurrency must be >= 1, got %d", ErrInvalidConfig, c.MaxConcurrency)
	}
	if c.MinInstances < 0 {
		return c, fmt.Errorf("%w: MinInstances must be >= 0, got %d", ErrInvalidConfig, c.MinInstances)
	}
	if c.MaxInstances < 1 {
		return c, fmt.Errorf("%w: MaxInstances must be >= 1, got %d", ErrInvalidConfig, c.MaxInstances)
	}
	if c.MaxInstances < c.MinInstances {
		return c, fmt.Errorf("%w: MaxInstances(%d) must be >= MinInstances(%d)", ErrInvalidConfig, c.MaxInstances, c.MinInstances)
	}
	if c.WarmPoolSize < 0 {
		return c, fmt.Errorf("%w: WarmPoolSize must be >= 0, got %d", ErrInvalidConfig, c.WarmPoolSize)
	}
	if c.ColdStartDuration < 0 {
		return c, fmt.Errorf("%w: ColdStartDuration must be >= 0", ErrInvalidConfig)
	}
	if c.ScaleDownCooldown < 0 {
		return c, fmt.Errorf("%w: ScaleDownCooldown must be >= 0", ErrInvalidConfig)
	}
	if c.PeakWindow < 0 {
		return c, fmt.Errorf("%w: PeakWindow must be >= 0", ErrInvalidConfig)
	}
	if c.PeakWindow == 0 {
		c.PeakWindow = DefaultPeakWindow
	}
	return c, nil
}
