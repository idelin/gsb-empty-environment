package happyeyeballs

import "time"

const (
	// DefaultResolutionDelay is the RFC 8305 recommended wait for the
	// missing address family after the first family's answers arrive.
	DefaultResolutionDelay = 50 * time.Millisecond

	// DefaultConnectionAttemptDelay is the RFC 8305 recommended stagger
	// between consecutive connection attempts.
	DefaultConnectionAttemptDelay = 250 * time.Millisecond

	// DefaultMaxConsecutiveSameFamily selects strict family alternation
	// (one IPv6 candidate followed by one IPv4 candidate when available).
	DefaultMaxConsecutiveSameFamily = 1

	defaultMinAttemptDelay = time.Millisecond
	defaultMaxAttemptDelay = 10 * time.Second
)

// Config holds the tunable scheduling parameters and injected abstractions.
type Config struct {
	// ResolutionDelay bounds the wait for a missing address family when
	// only A records have arrived. Zero disables the gate.
	ResolutionDelay time.Duration

	// AttemptDelay is the fixed stagger between launched attempts.
	AttemptDelay time.Duration

	// MinAttemptDelay and MaxAttemptDelay clamp AttemptDelay.
	MinAttemptDelay time.Duration
	MaxAttemptDelay time.Duration

	// MaxSameFamily bounds consecutive same-family candidates emitted by
	// the alternation reordering while the other family still has
	// candidates. Zero means DefaultMaxConsecutiveSameFamily; negative
	// disables alternation and keeps pure RFC 6724 order.
	MaxSameFamily int

	// Resolver is the DNS abstraction. nil selects NetResolver.
	Resolver DNSResolver

	// Dialer is the connection abstraction. nil selects NetDialer.
	Dialer Dialer

	// FastFail classifies immediate failures that advance the schedule at
	// once. nil selects IsConnectionRefused.
	FastFail FastFailureClassifier
}

// Option mutates a Config during New.
type Option func(*Config)

// WithResolutionDelay sets the maximum wait for the missing address family
// after only A (IPv4) answers have arrived.
func WithResolutionDelay(d time.Duration) Option {
	return func(c *Config) { c.ResolutionDelay = d }
}

// WithConnectionAttemptDelay sets the fixed stagger between attempts. The
// value is clamped to the configured attempt-delay bounds.
func WithConnectionAttemptDelay(d time.Duration) Option {
	return func(c *Config) { c.AttemptDelay = d }
}

// WithAttemptDelayBounds configures the inclusive lower and upper bounds
// used to clamp WithConnectionAttemptDelay. The bounds are normalized so
// min <= max.
func WithAttemptDelayBounds(min, max time.Duration) Option {
	return func(c *Config) {
		c.MinAttemptDelay = min
		c.MaxAttemptDelay = max
	}
}

// WithMaxConsecutiveSameFamily sets the alternation run cap. n >= 1 bounds
// same-family runs; n == 0 restores the default (strict alternation);
// n < 0 disables family alternation entirely.
func WithMaxConsecutiveSameFamily(n int) Option {
	return func(c *Config) { c.MaxSameFamily = n }
}

// WithResolver injects the DNS resolver abstraction.
func WithResolver(r DNSResolver) Option {
	return func(c *Config) { c.Resolver = r }
}

// WithDialer injects the single-endpoint dial abstraction.
func WithDialer(d Dialer) Option {
	return func(c *Config) { c.Dialer = d }
}

// WithFastFailureClassifier overrides the immediate-failure predicate.
func WithFastFailureClassifier(classifier FastFailureClassifier) Option {
	return func(c *Config) { c.FastFail = classifier }
}

func defaultConfig() Config {
	return Config{
		ResolutionDelay: DefaultResolutionDelay,
		AttemptDelay:    DefaultConnectionAttemptDelay,
		MinAttemptDelay: defaultMinAttemptDelay,
		MaxAttemptDelay: defaultMaxAttemptDelay,
		MaxSameFamily:   DefaultMaxConsecutiveSameFamily,
		Resolver:        NetResolver{},
		Dialer:          NetDialer{},
		FastFail:        IsConnectionRefused,
	}
}

func clampDuration(d, min, max time.Duration) time.Duration {
	if d < min {
		return min
	}
	if d > max {
		return max
	}
	return d
}

// normalize fills defaults and enforces clamping/invariants.
func (c *Config) normalize() {
	if c.ResolutionDelay < 0 {
		c.ResolutionDelay = DefaultResolutionDelay
	}
	if c.MinAttemptDelay < 0 {
		c.MinAttemptDelay = 0
	}
	if c.MaxAttemptDelay <= 0 {
		c.MaxAttemptDelay = defaultMaxAttemptDelay
	}
	if c.MinAttemptDelay > c.MaxAttemptDelay {
		c.MinAttemptDelay, c.MaxAttemptDelay = c.MaxAttemptDelay, c.MinAttemptDelay
	}
	c.AttemptDelay = clampDuration(c.AttemptDelay, c.MinAttemptDelay, c.MaxAttemptDelay)
	if c.MaxSameFamily == 0 {
		c.MaxSameFamily = DefaultMaxConsecutiveSameFamily
	}
	if c.Resolver == nil {
		c.Resolver = NetResolver{}
	}
	if c.Dialer == nil {
		c.Dialer = NetDialer{}
	}
	if c.FastFail == nil {
		c.FastFail = IsConnectionRefused
	}
}
