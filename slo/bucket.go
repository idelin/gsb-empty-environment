package slo

import (
	"sort"
	"time"
)

// BucketInterval is the fixed aggregation granularity: one ring slot holds
// one UTC-aligned minute of Good/Total counters.
const BucketInterval = time.Minute

const (
	// DefaultGrace is how long a metric point may arrive after the start
	// of its target minute bucket and still be merged into that bucket.
	DefaultGrace = 5 * time.Minute

	// DefaultRingCapacityMinutes is large enough to retain the longest
	// documented window (3d = 4320 minutes) plus grace and slack.
	DefaultRingCapacityMinutes = 7 * 24 * 60
)

// DropReason explains why an ingested point was not merged.
type DropReason string

const (
	// DropExpired means the point arrived after the grace period.
	DropExpired DropReason = "expired"
	// DropInvalid means the counts were malformed (negative or good>total).
	DropInvalid DropReason = "invalid"
)

// IngestReport describes the outcome of one Ingest call.
type IngestReport struct {
	// Accepted is true when the counts were merged into a minute bucket.
	Accepted bool
	// Reason is the drop reason when Accepted is false.
	Reason DropReason
	// Bucket is the UTC minute the point was assigned to.
	Bucket time.Time
	// Late is true when the merged bucket is older than the minute that
	// contains the ingestion instant (an out-of-order delayed point).
	Late bool
}

// StoreMetrics holds cumulative ingestion and ring maintenance counters.
// The dropped counters satisfy the requirement that expired late points
// are discarded and accounted for in metrics.
type StoreMetrics struct {
	PointsAccepted       int64
	PointsLate           int64
	PointsDroppedExpired int64
	PointsDroppedInvalid int64
	EventsAccepted       int64
	EventsDroppedExpired int64
	BucketsEvicted       int64
}

// MinuteBucket is the aggregated Good/Total counters for one minute.
type MinuteBucket struct {
	// Minute is the UTC, minute-truncated start of the bucket interval
	// [Minute, Minute+BucketInterval).
	Minute time.Time
	// Total is the total number of events counted in the minute.
	Total int64
	// Good is the number of successful events counted in the minute.
	Good int64
}

// StoreOption configures a Store.
type StoreOption func(*Store)

// WithGrace sets the maximum arrival lag (clock.Now minus bucket start)
// for a late point to be merged into its historical bucket.
func WithGrace(grace time.Duration) StoreOption {
	return func(s *Store) { s.grace = grace }
}

// WithRingCapacity sets the number of minute slots in the circular ring.
// It must be at least the longest evaluated window in minutes plus grace.
func WithRingCapacity(minutes int) StoreOption {
	return func(s *Store) { s.capacity = minutes }
}

// Store is a minute-granularity circular ring of Good/Total buckets with
// an index for direct historical-bucket lookup.
//
// A Store is not safe for concurrent use by itself; Engine serializes
// access when used through Engine.Ingest/Evaluate.
type Store struct {
	clock    Clock
	grace    time.Duration
	capacity int
	ring     []*MinuteBucket
	byMinute map[int64]*MinuteBucket // key: UTC unix minutes
	metrics  StoreMetrics
}

// NewStore creates an empty ring store driven by clock.
func NewStore(clock Clock, opts ...StoreOption) *Store {
	s := &Store{
		clock:    clock,
		grace:    DefaultGrace,
		capacity: DefaultRingCapacityMinutes,
		byMinute: make(map[int64]*MinuteBucket),
	}
	for _, opt := range opts {
		opt(s)
	}
	if s.capacity < 2 {
		s.capacity = 2
	}
	s.ring = make([]*MinuteBucket, s.capacity)
	return s
}

// Metrics returns a copy of the cumulative store metrics.
func (s *Store) Metrics() StoreMetrics { return s.metrics }

// Grace returns the configured late-arrival grace period.
func (s *Store) Grace() time.Duration { return s.grace }

// Capacity returns the ring slot count.
func (s *Store) Capacity() int { return s.capacity }

// Ingest merges a metric point carrying total/good counts into the UTC
// minute bucket containing ts. Out-of-order points whose bucket is still
// within the grace period are merged into the correct historical bucket;
// points beyond the grace period are dropped and counted.
func (s *Store) Ingest(ts time.Time, total, good int64) IngestReport {
	minute := ts.UTC().Truncate(BucketInterval)
	report := IngestReport{Bucket: minute}

	if total < 0 || good < 0 || good > total {
		s.metrics.PointsDroppedInvalid++
		report.Reason = DropInvalid
		return report
	}

	now := s.clock.Now().UTC()
	// Lateness is measured from the bucket start (the earliest instant the
	// bucket can represent) to the ingestion instant. The boundary is
	// inclusive: arrival exactly at bucketStart+grace is accepted.
	if now.Sub(minute) > s.grace {
		s.metrics.PointsDroppedExpired++
		s.metrics.EventsDroppedExpired += total
		report.Reason = DropExpired
		return report
	}

	bucket := s.bucketFor(minute)
	bucket.Total += total
	bucket.Good += good

	s.metrics.PointsAccepted++
	s.metrics.EventsAccepted += total
	currentMinute := now.Truncate(BucketInterval)
	if minute.Before(currentMinute) {
		s.metrics.PointsLate++
		report.Late = true
	}
	report.Accepted = true
	return report
}

// bucketFor returns the bucket for minute, allocating or reusing a ring
// slot. A ring slot aliased by a newer minute evicts the previous bucket.
func (s *Store) bucketFor(minute time.Time) *MinuteBucket {
	key := minute.Unix() / int64(BucketInterval/time.Second)
	if bucket := s.byMinute[key]; bucket != nil {
		return bucket
	}
	idx := int(key % int64(s.capacity))
	if idx < 0 {
		idx += s.capacity
	}
	bucket := s.ring[idx]
	if bucket != nil && !bucket.Minute.Equal(minute) {
		delete(s.byMinute, bucket.Minute.Unix()/int64(BucketInterval/time.Second))
		s.metrics.BucketsEvicted++
		bucket.Minute = minute
		bucket.Total = 0
		bucket.Good = 0
	} else if bucket == nil {
		bucket = &MinuteBucket{Minute: minute}
		s.ring[idx] = bucket
	}
	s.byMinute[key] = bucket
	return bucket
}

// WindowCounts is the raw aggregation over a query interval.
type WindowCounts struct {
	Start   time.Time
	End     time.Time
	Buckets int
	Total   int64
	Good    int64
}

// WindowCounts sums every minute bucket whose interval
// [m, m+BucketInterval) overlaps the half-open query interval
// [now-window, now). The overlap test is:
//
//	m < now && m+BucketInterval > now-window
//
// At minute-aligned evaluation instants this selects exactly the window
// number of most-recent completed minute buckets.
func (s *Store) WindowCounts(now time.Time, window time.Duration) WindowCounts {
	end := now.UTC()
	start := end.Add(-window)
	result := WindowCounts{Start: start, End: end}
	for _, bucket := range s.ring {
		if bucket == nil {
			continue
		}
		if !bucket.Minute.Before(end) {
			continue
		}
		if !bucket.Minute.Add(BucketInterval).After(start) {
			continue
		}
		result.Buckets++
		result.Total += bucket.Total
		result.Good += bucket.Good
	}
	return result
}

// Bucket returns a copy of the bucket for the given minute (truncated),
// or nil if no bucket exists.
func (s *Store) Bucket(minute time.Time) *MinuteBucket {
	key := minute.UTC().Truncate(BucketInterval).Unix() / int64(BucketInterval/time.Second)
	bucket := s.byMinute[key]
	if bucket == nil {
		return nil
	}
	copy := *bucket
	return &copy
}

// Snapshot returns all live buckets sorted by minute, as value copies.
func (s *Store) Snapshot() []MinuteBucket {
	buckets := make([]MinuteBucket, 0, len(s.byMinute))
	for _, bucket := range s.byMinute {
		buckets = append(buckets, *bucket)
	}
	sort.Slice(buckets, func(i, j int) bool {
		return buckets[i].Minute.Before(buckets[j].Minute)
	})
	return buckets
}
