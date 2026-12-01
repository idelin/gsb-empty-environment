package gcra

import (
	"fmt"
	"time"
)

// Config is the exact integer-nanosecond GCRA configuration.
//
// EmissionInterval is the spacing between one token/cell. DelayVariationTolerance
// is the maximum permitted TAT delay beyond the current arrival time. With
// interval T and tolerance tau, the conventional instantaneous burst capacity
// is floor(tau/T)+1 cells.
type Config struct {
	EmissionInterval        time.Duration `json:"emission_interval"`
	DelayVariationTolerance time.Duration `json:"delay_variation_tolerance"`
}

// NewConfig validates and returns a GCRA configuration.
func NewConfig(emissionInterval, delayVariationTolerance time.Duration) (Config, error) {
	cfg := Config{
		EmissionInterval:        emissionInterval,
		DelayVariationTolerance: delayVariationTolerance,
	}
	return cfg, cfg.Validate()
}

// MustConfig returns cfg or panics when it is invalid. It is intended for
// package initialization and tests with compile-time-known values.
func MustConfig(emissionInterval, delayVariationTolerance time.Duration) Config {
	cfg, err := NewConfig(emissionInterval, delayVariationTolerance)
	if err != nil {
		panic(err)
	}
	return cfg
}

// ConfigFromBurstTokens builds a configuration whose burst capacity is at
// least burstTokens. The tolerance is exactly (burstTokens-1)*interval.
func ConfigFromBurstTokens(emissionInterval time.Duration, burstTokens int64) (Config, error) {
	if emissionInterval <= 0 {
		return Config{}, fmt.Errorf("%w: emission interval must be positive", ErrInvalidConfig)
	}
	if burstTokens < 1 {
		return Config{}, fmt.Errorf("%w: burst tokens must be at least 1", ErrInvalidConfig)
	}
	if burstTokens-1 > int64(time.Duration(^uint64(0)>>1))/int64(emissionInterval) {
		return Config{}, fmt.Errorf("%w: burst tolerance product overflows", ErrInvalidConfig)
	}
	tolerance := emissionInterval * time.Duration(burstTokens-1)
	return NewConfig(emissionInterval, tolerance)
}

// MustConfigFromBurstTokens is the panic-on-error variant of
// ConfigFromBurstTokens.
func MustConfigFromBurstTokens(emissionInterval time.Duration, burstTokens int64) Config {
	cfg, err := ConfigFromBurstTokens(emissionInterval, burstTokens)
	if err != nil {
		panic(err)
	}
	return cfg
}

// ConfigFromRate builds an integer-nanosecond interval from an integer tokens
// per second rate. Rounding the interval down to whole nanoseconds makes the
// configured rate slightly conservative when one second is not divisible by
// the requested rate.
func ConfigFromRate(tokensPerSecond, burstTokens int64) (Config, error) {
	if tokensPerSecond <= 0 {
		return Config{}, fmt.Errorf("%w: tokens per second must be positive", ErrInvalidConfig)
	}
	interval := time.Duration(int64(time.Second) / tokensPerSecond)
	if interval <= 0 {
		return Config{}, fmt.Errorf("%w: rate %d tokens/s is too high for nanosecond intervals", ErrInvalidConfig, tokensPerSecond)
	}
	return ConfigFromBurstTokens(interval, burstTokens)
}

// Validate checks the nanosecond durations.
func (c Config) Validate() error {
	if c.EmissionInterval <= 0 {
		return fmt.Errorf("%w: EmissionInterval must be positive", ErrInvalidConfig)
	}
	if c.DelayVariationTolerance < 0 {
		return fmt.Errorf("%w: DelayVariationTolerance must be non-negative", ErrInvalidConfig)
	}
	return nil
}

// BurstCapacity returns floor(tolerance/interval)+1.
func (c Config) BurstCapacity() int64 {
	if c.Validate() != nil {
		return 0
	}
	return int64(c.DelayVariationTolerance)/int64(c.EmissionInterval) + 1
}
