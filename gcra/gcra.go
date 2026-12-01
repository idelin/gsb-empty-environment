package gcra

import (
	"fmt"
	"math"
	"math/big"
	"sync"
	"time"
)

// Decision is the exact result of one GCRA scheduling attempt.
type Decision struct {
	Allowed         bool
	RetryAfter      time.Duration
	RetryAfterNanos int64
	At              time.Time
	TAT             time.Time
	TATNanos        int64
	ConfigVersion   uint64
}

// Snapshot is a concurrency-safe point-in-time view of a GCRA state.
type Snapshot struct {
	Config        Config
	ConfigVersion uint64
	TAT           time.Time
	TATNanos      int64
	Initialized   bool
}

// GCRA is a mutex-protected exact integer-nanosecond Generic Cell Rate
// Algorithm limiter. Its zero value is not usable; use NewGCRA.
type GCRA struct {
	mu          sync.Mutex
	cfg         Config
	version     uint64
	tatNanos    int64
	initialized bool
}

// NewGCRA creates a limiter with cfg.
func NewGCRA(cfg Config) (*GCRA, error) {
	if err := cfg.Validate(); err != nil {
		return nil, err
	}
	return &GCRA{cfg: cfg, version: 1}, nil
}

// MustNewGCRA creates a limiter or panics on invalid configuration.
func MustNewGCRA(cfg Config) *GCRA {
	g, err := NewGCRA(cfg)
	if err != nil {
		panic(err)
	}
	return g
}

// Config returns the current configuration.
func (g *GCRA) Config() Config {
	g.mu.Lock()
	defer g.mu.Unlock()
	return g.cfg
}

// ConfigVersion returns the current configuration version, starting at one.
func (g *GCRA) ConfigVersion() uint64 {
	g.mu.Lock()
	defer g.mu.Unlock()
	return g.version
}

// Snapshot returns the current TAT and configuration.
func (g *GCRA) Snapshot() Snapshot {
	g.mu.Lock()
	defer g.mu.Unlock()
	snap := Snapshot{
		Config:        g.cfg,
		ConfigVersion: g.version,
		Initialized:   g.initialized,
		TATNanos:      g.tatNanos,
	}
	if g.initialized {
		snap.TAT = time.Unix(0, g.tatNanos)
	}
	return snap
}

// Allow is the one-token convenience method.
func (g *GCRA) Allow(now time.Time) bool {
	decision, err := g.Consume(1, now)
	return err == nil && decision.Allowed
}

// Consume atomically charges tokens units. A rejected attempt does not mutate
// TAT. RetryAfter is the exact integer-nanosecond wait until the current
// schedule becomes admissible.
func (g *GCRA) Consume(tokens int64, now time.Time) (Decision, error) {
	if tokens <= 0 {
		return Decision{}, fmt.Errorf("%w: tokens=%d", ErrInvalidQuantity, tokens)
	}
	if err := g.cfg.Validate(); err != nil {
		return Decision{}, err
	}
	nowNanos := now.UnixNano()

	g.mu.Lock()
	defer g.mu.Unlock()
	nextTAT, decision, err := applyReservation(g.tatNanos, g.initialized, nowNanos, g.cfg, tokens, g.version)
	if err != nil {
		return Decision{}, err
	}
	if decision.Allowed {
		g.tatNanos = nextTAT
		g.initialized = true
	}
	return decision, nil
}

// Rollback returns previously reserved units. TAT is never moved before the
// current time, so refunds cannot create a negative virtual schedule.
func (g *GCRA) Rollback(tokens int64, now time.Time) error {
	if tokens <= 0 {
		return fmt.Errorf("%w: tokens=%d", ErrInvalidQuantity, tokens)
	}
	if err := g.cfg.Validate(); err != nil {
		return err
	}
	step, ok := checkedMultiply(tokens, int64(g.cfg.EmissionInterval))
	if !ok {
		return fmt.Errorf("%w: rollback %d tokens", ErrOverflow, tokens)
	}

	g.mu.Lock()
	defer g.mu.Unlock()
	if !g.initialized {
		return nil
	}
	nextTAT := g.tatNanos - step
	if nowNanos := now.UnixNano(); nextTAT < nowNanos {
		nextTAT = nowNanos
	}
	g.tatNanos = nextTAT
	return nil
}

// UpdateConfig hot-reconfigures the rate and burst tolerance. The residual TAT
// delay is scaled by the new/old emission interval ratio, rounded up, and
// anchored at now. This keeps TAT finite and never below the current time.
func (g *GCRA) UpdateConfig(cfg Config, now time.Time) error {
	if err := cfg.Validate(); err != nil {
		return err
	}
	nowNanos := now.UnixNano()

	g.mu.Lock()
	defer g.mu.Unlock()
	oldConfig := g.cfg
	g.version++

	if !g.initialized {
		g.cfg = cfg
		return nil
	}

	if g.tatNanos <= nowNanos {
		g.tatNanos = nowNanos
	} else {
		oldInterval := int64(oldConfig.EmissionInterval)
		newInterval := int64(cfg.EmissionInterval)
		scaledDelay, err := ceilScaled(g.tatNanos-nowNanos, newInterval, oldInterval)
		if err != nil {
			return err
		}
		nextTAT, ok := checkedAdd(nowNanos, scaledDelay)
		if !ok {
			return fmt.Errorf("%w: reconfigured TAT", ErrOverflow)
		}
		g.tatNanos = nextTAT
	}

	g.cfg = cfg
	return nil
}

// Reservation is a tentative consumption handle. Reserve applies the GCRA
// schedule; Commit marks it settled without changing TAT; Rollback reverses
// the charged units.
type Reservation struct {
	g      *GCRA
	tokens int64
	mu     sync.Mutex
	active bool
}

// Reserve attempts a tentative reservation of tokens. On rejection it returns
// a nil reservation and the exact decision.
func (g *GCRA) Reserve(tokens int64, now time.Time) (*Reservation, Decision, error) {
	decision, err := g.Consume(tokens, now)
	if err != nil {
		return nil, Decision{}, err
	}
	if !decision.Allowed {
		return nil, decision, nil
	}
	return &Reservation{g: g, tokens: tokens, active: true}, decision, nil
}

// Tokens returns the reserved quantity.
func (r *Reservation) Tokens() int64 { return r.tokens }

// Commit marks the reservation as permanently consumed.
func (r *Reservation) Commit() {
	r.mu.Lock()
	defer r.mu.Unlock()
	r.active = false
}

// Rollback returns the reserved quantity to the GCRA schedule.
func (r *Reservation) Rollback(now time.Time) error {
	r.mu.Lock()
	defer r.mu.Unlock()
	if !r.active {
		return ErrReservationClosed
	}
	r.active = false
	return r.g.Rollback(r.tokens, now)
}

func applyReservation(tatNanos int64, initialized bool, nowNanos int64, cfg Config, tokens int64, version uint64) (int64, Decision, error) {
	interval := int64(cfg.EmissionInterval)
	tolerance := int64(cfg.DelayVariationTolerance)

	baseTAT := nowNanos
	if initialized && tatNanos > nowNanos {
		baseTAT = tatNanos
	}
	delay := baseTAT - nowNanos
	if delay > tolerance {
		retryAfter := delay - tolerance
		return tatNanos, Decision{
			Allowed:         false,
			RetryAfter:      time.Duration(retryAfter),
			RetryAfterNanos: retryAfter,
			At:              time.Unix(0, nowNanos),
			TAT:             time.Unix(0, tatNanos),
			TATNanos:        tatNanos,
			ConfigVersion:   version,
		}, nil
	}

	step, ok := checkedMultiply(tokens, interval)
	if !ok {
		return 0, Decision{}, fmt.Errorf("%w: quantity %d with interval %d", ErrOverflow, tokens, interval)
	}
	nextTAT, ok := checkedAdd(baseTAT, step)
	if !ok {
		return 0, Decision{}, fmt.Errorf("%w: TAT %d + step %d", ErrOverflow, baseTAT, step)
	}

	return nextTAT, Decision{
		Allowed:         true,
		RetryAfter:      0,
		RetryAfterNanos: 0,
		At:              time.Unix(0, nowNanos),
		TAT:             time.Unix(0, nextTAT),
		TATNanos:        nextTAT,
		ConfigVersion:   version,
	}, nil
}

func checkedMultiply(a, b int64) (int64, bool) {
	if a <= 0 || b <= 0 {
		return 0, false
	}
	if a > math.MaxInt64/b {
		return 0, false
	}
	return a * b, true
}

func checkedAdd(a, b int64) (int64, bool) {
	if b > math.MaxInt64-a {
		return 0, false
	}
	return a + b, true
}

func ceilScaled(value, numerator, denominator int64) (int64, error) {
	if value < 0 || numerator <= 0 || denominator <= 0 {
		return 0, fmt.Errorf("%w: invalid scaling arguments", ErrOverflow)
	}
	product := new(big.Int).Mul(big.NewInt(value), big.NewInt(numerator))
	den := big.NewInt(denominator)
	quotient, remainder := new(big.Int).QuoRem(product, den, new(big.Int))
	if remainder.Sign() != 0 {
		quotient.Add(quotient, big.NewInt(1))
	}
	if !quotient.IsInt64() {
		return 0, fmt.Errorf("%w: scaled TAT delay does not fit int64", ErrOverflow)
	}
	return quotient.Int64(), nil
}
