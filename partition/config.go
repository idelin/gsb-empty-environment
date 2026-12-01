package partition

import "time"

// Config controls segment rotation, ISR write protection and replica lag
// detection. All durations are explicit so callers can drive a deterministic
// clock in tests and production callers can use wall-clock time.
type Config struct {
	// MinInSyncReplicas is the minimum ISR size required to accept a write.
	MinInSyncReplicas int

	// ReplicaLagTimeout is replica.lag.time.max. A follower without a recent
	// Fetch/epoch-protocol contact is removed from the ISR.
	ReplicaLagTimeout time.Duration

	// MaxSegmentRecords rotates a log segment after this many records.
	MaxSegmentRecords int

	// MaxSegmentBytes rotates a log segment once its encoded size exceeds it.
	MaxSegmentBytes int

	// MaxFetchRecords is the default batch size for Fetch requests.
	MaxFetchRecords int
}

// DefaultConfig returns a small, explicit configuration suitable for tests and
// local embedding.
func DefaultConfig() Config {
	return Config{
		MinInSyncReplicas: 2,
		ReplicaLagTimeout: 30 * time.Second,
		MaxSegmentRecords: 64,
		MaxSegmentBytes:   1 << 20,
		MaxFetchRecords:   64,
	}
}

func (c Config) normalized() Config {
	if c.MinInSyncReplicas <= 0 {
		c.MinInSyncReplicas = 2
	}
	if c.ReplicaLagTimeout <= 0 {
		c.ReplicaLagTimeout = 30 * time.Second
	}
	if c.MaxSegmentRecords <= 0 {
		c.MaxSegmentRecords = 1024
	}
	if c.MaxSegmentBytes <= 0 {
		c.MaxSegmentBytes = 1 << 20
	}
	if c.MaxFetchRecords <= 0 {
		c.MaxFetchRecords = 64
	}
	return c
}
