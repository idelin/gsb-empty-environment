package swim

import (
	"errors"
	"math"
	"math/rand"
	"time"
)

// Clock abstracts time so tests can drive a discrete simulation without real
// sleeps.
type Clock interface {
	Now() time.Time
}

// SystemClock uses the wall clock.
type SystemClock struct{}

// Now returns time.Now.
func (SystemClock) Now() time.Time { return time.Now() }

// DogpileConfig controls logarithmic suspicion acceleration.
type DogpileConfig struct {
	// MinTimeout is the fastest allowed suspicion countdown.
	MinTimeout time.Duration
	// MaxTimeout is the countdown used by a lone reporter.
	MaxTimeout time.Duration
	// SaturationConfirmations is the number of distinct reporters at which the
	// logarithmic curve reaches MinTimeout.
	SaturationConfirmations int
}

// DefaultDogpileConfig returns production-oriented conservative bounds.
func DefaultDogpileConfig() DogpileConfig {
	return DogpileConfig{
		MinTimeout:              250 * time.Millisecond,
		MaxTimeout:              2 * time.Second,
		SaturationConfirmations: 8,
	}
}

// Timeout returns the dogpile-aware countdown for n independent confirmers.
// The curve is logarithmic in the confirmation count and always clamped to
// [MinTimeout, MaxTimeout].
func (c DogpileConfig) Timeout(confirmers int) time.Duration {
	if confirmers < 1 {
		confirmers = 1
	}
	minSeconds := c.MinTimeout.Seconds()
	maxSeconds := c.MaxTimeout.Seconds()
	if minSeconds <= 0 {
		minSeconds = DefaultDogpileConfig().MinTimeout.Seconds()
	}
	if maxSeconds <= 0 {
		maxSeconds = DefaultDogpileConfig().MaxTimeout.Seconds()
	}
	if minSeconds > maxSeconds {
		minSeconds, maxSeconds = maxSeconds, minSeconds
	}
	if c.SaturationConfirmations <= 1 {
		return time.Duration(math.Round(minSeconds * float64(time.Second)))
	}
	progress := math.Log(float64(confirmers)) /
		math.Log(float64(c.SaturationConfirmations))
	if progress < 0 {
		progress = 0
	}
	if progress > 1 {
		progress = 1
	}
	seconds := maxSeconds + (minSeconds-maxSeconds)*progress
	return time.Duration(math.Round(seconds * float64(time.Second)))
}

// HealthConfig configures the Local Health Awareness saturating score. A
// higher score means the local node is more degraded and stretches its probe
// interval and timeouts proportionally.
type HealthConfig struct {
	MaxScore              float64
	ProbeTimeoutPenalty   float64
	SelfRefutationPenalty float64
	LateProbePenalty      float64
	ProbeSuccessRecovery  float64
	MaxMultiplier         float64
	LateProbeThreshold    time.Duration
}

// DefaultHealthConfig returns conservative Lifeguard-like tuning.
func DefaultHealthConfig() HealthConfig {
	return HealthConfig{
		MaxScore:              10,
		ProbeTimeoutPenalty:   1,
		SelfRefutationPenalty: 2.5,
		LateProbePenalty:      1.5,
		ProbeSuccessRecovery:  0.5,
		MaxMultiplier:         8,
		LateProbeThreshold:    50 * time.Millisecond,
	}
}

// Config is the engine configuration. Zero duration fields are replaced by
// DefaultConfig values during New.
type Config struct {
	SelfID      string
	Address     string
	Incarnation uint64
	Clock       Clock
	RNG         *rand.Rand

	// TickInterval is how often Run drains the inbox and advances timers.
	TickInterval time.Duration

	// ProbeInterval is the base interval between starting probe rounds.
	ProbeInterval time.Duration
	// ProbeTimeout is the base direct Ping timeout.
	ProbeTimeout time.Duration
	// IndirectTimeout is the base wait for Ping-Req helpers.
	IndirectTimeout time.Duration
	// ProbeK is the number of independent indirect helpers.
	ProbeK int
	// PiggybackBatch is the maximum number of updates attached to one message.
	PiggybackBatch int

	// BroadcastLambda and BroadcastLogBase define the per-update transmission
	// budget ceil(lambda * log_base(N)). Lambda=4 and base=10 approximate the
	// bounded retransmit policy used by common SWIM implementations.
	BroadcastLambda  float64
	BroadcastLogBase float64

	Dogpile DogpileConfig
	Health  HealthConfig

	// OnEvent, when non-nil, is invoked after each Step with observations.
	// The callback runs outside the Engine mutex and may call read-only Engine
	// methods; keep it short because Step waits for callbacks before returning.
	OnEvent func(Event)
}

// DefaultConfig returns a production-oriented configuration for selfID.
func DefaultConfig(selfID string) Config {
	return Config{
		SelfID:           selfID,
		Clock:            SystemClock{},
		TickInterval:     10 * time.Millisecond,
		ProbeInterval:    time.Second,
		ProbeTimeout:     250 * time.Millisecond,
		IndirectTimeout:  250 * time.Millisecond,
		ProbeK:           3,
		PiggybackBatch:   8,
		BroadcastLambda:  1,
		BroadcastLogBase: math.E,
		Dogpile:          DefaultDogpileConfig(),
		Health:           DefaultHealthConfig(),
	}
}

func (c *Config) withDefaults() error {
	if c.SelfID == "" {
		return errors.New("swim: Config.SelfID is required")
	}
	if c.Clock == nil {
		c.Clock = SystemClock{}
	}
	if c.RNG == nil {
		c.RNG = rand.New(rand.NewSource(time.Now().UnixNano()))
	}
	if c.TickInterval <= 0 {
		c.TickInterval = 10 * time.Millisecond
	}
	if c.ProbeInterval <= 0 {
		c.ProbeInterval = time.Second
	}
	if c.ProbeTimeout <= 0 {
		c.ProbeTimeout = 250 * time.Millisecond
	}
	if c.IndirectTimeout <= 0 {
		c.IndirectTimeout = 250 * time.Millisecond
	}
	if c.ProbeK <= 0 {
		c.ProbeK = 3
	}
	if c.PiggybackBatch <= 0 {
		c.PiggybackBatch = 8
	}
	if c.BroadcastLambda <= 0 {
		c.BroadcastLambda = 1
	}
	if c.BroadcastLogBase <= 1 {
		c.BroadcastLogBase = math.E
	}
	if c.Dogpile.MinTimeout <= 0 || c.Dogpile.MaxTimeout <= 0 {
		c.Dogpile = DefaultDogpileConfig()
	}
	if c.Dogpile.SaturationConfirmations <= 1 {
		c.Dogpile.SaturationConfirmations = DefaultDogpileConfig().SaturationConfirmations
	}
	if c.Health.MaxScore <= 0 {
		c.Health = DefaultHealthConfig()
	}
	if c.Health.MaxMultiplier < 1 {
		c.Health.MaxMultiplier = 8
	}
	if c.Health.LateProbeThreshold <= 0 {
		c.Health.LateProbeThreshold = 50 * time.Millisecond
	}
	return nil
}

// BroadcastTransmissionLimit returns the finite transmission budget for one
// gossip update in a cluster of n members: ceil(lambda * log_base(n)), with
// a minimum of one transmission.
func BroadcastTransmissionLimit(n int, lambda, logBase float64) int {
	if n <= 1 {
		return 1
	}
	if lambda <= 0 {
		lambda = 1
	}
	if logBase <= 1 {
		logBase = math.E
	}
	raw := lambda * math.Log(float64(n)) / math.Log(logBase)
	limit := int(math.Ceil(raw - 1e-12))
	if limit < 1 {
		return 1
	}
	return limit
}
