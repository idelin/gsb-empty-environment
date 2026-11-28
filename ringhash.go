package xdsbalancer

import (
	"fmt"
	"sort"
	"strconv"
	"sync"
)

// RingEndpoint is one weighted leaf on a ring-hash ring. Health and Ejected are
// read on every lookup, so health changes do not force a ring rebuild.
type RingEndpoint struct {
	ID      string
	Address string
	Weight  int
	Health  HealthStatus
	Ejected bool
	HashKey string
}

func (e RingEndpoint) key() string {
	if e.HashKey != "" {
		return e.HashKey
	}
	if e.ID != "" {
		return e.ID
	}
	return e.Address
}

func (e RingEndpoint) available(allowDegraded bool) bool {
	if e.Ejected {
		return false
	}
	status := NormalizeHealth(e.Health)
	if status == HealthHealthy {
		return true
	}
	return allowDegraded && status == HealthDegraded
}

// RingHashConfig controls ring construction. RingSize is an optional exact
// size; otherwise the size starts at max(MinRingSize, endpoints*WeightScale)
// and is clamped to [MinRingSize, MaxRingSize]. Rebuilds retain the existing
// size so membership changes do not remap the entire ring unnecessarily.
type RingHashConfig struct {
	MinRingSize int
	MaxRingSize int
	RingSize    int
	WeightScale int
	Endpoints   []RingEndpoint
}

// RingPoint is an immutable snapshot of one virtual node.
type RingPoint struct {
	Hash       uint64
	EndpointID string
	Replica    int
}

type ringPoint struct {
	hash       uint64
	endpoint   int
	replica    int
	endpointID string
}

// RingHash is a deterministic weighted consistent-hash ring. It is safe for
// concurrent lookup and health updates.
type RingHash struct {
	mu          sync.RWMutex
	endpoints   []RingEndpoint
	points      []ringPoint
	minSize     int
	maxSize     int
	weightScale int
	ringSize    int
}

// NewRingHash builds a ring from cfg.
func NewRingHash(cfg RingHashConfig) (*RingHash, error) {
	minSize := cfg.MinRingSize
	if minSize <= 0 {
		minSize = DefaultMinRingSize
	}
	maxSize := cfg.MaxRingSize
	if maxSize <= 0 {
		maxSize = DefaultMaxRingSize
	}
	if maxSize < minSize {
		return nil, fmt.Errorf("%w: max ring size %d is smaller than min ring size %d", ErrInvalidConfiguration, maxSize, minSize)
	}
	weightScale := cfg.WeightScale
	if weightScale <= 0 {
		weightScale = 128
	}

	ring := &RingHash{
		minSize:     minSize,
		maxSize:     maxSize,
		weightScale: weightScale,
	}
	if err := ring.rebuildLocked(cfg.Endpoints, cfg.RingSize); err != nil {
		return nil, err
	}
	return ring, nil
}

// Rebuild replaces ring membership while retaining a stable ring size and the
// virtual-node hashes of unchanged endpoints. This minimizes key movement.
func (r *RingHash) Rebuild(endpoints []RingEndpoint) error {
	r.mu.Lock()
	defer r.mu.Unlock()
	return r.rebuildLocked(endpoints, r.ringSize)
}

func (r *RingHash) rebuildLocked(endpoints []RingEndpoint, requestedSize int) error {
	if len(endpoints) == 0 {
		r.endpoints = nil
		r.points = nil
		r.ringSize = 0
		return nil
	}

	copies := make([]RingEndpoint, len(endpoints))
	seen := make(map[string]struct{}, len(endpoints))
	for i, endpoint := range endpoints {
		key := endpoint.key()
		if key == "" {
			return fmt.Errorf("%w: ring endpoint %d has no ID, address, or hash key", ErrInvalidConfiguration, i)
		}
		if _, exists := seen[key]; exists {
			return fmt.Errorf("%w: duplicate ring endpoint %q", ErrInvalidConfiguration, key)
		}
		seen[key] = struct{}{}
		copies[i] = endpoint
	}

	size := r.chooseSize(len(copies), requestedSize)
	if size < len(copies) {
		return fmt.Errorf("%w: ring size %d cannot give every one of %d endpoints a virtual node", ErrInvalidConfiguration, size, len(copies))
	}

	weights := make([]int, len(copies))
	for i, endpoint := range copies {
		if endpoint.Weight <= 0 {
			weights[i] = 1
		} else {
			weights[i] = endpoint.Weight
		}
	}
	counts := apportionPoints(size, weights)

	points := make([]ringPoint, 0, size)
	for endpointIndex, count := range counts {
		key := []byte(copies[endpointIndex].key())
		for replica := 0; replica < count; replica++ {
			buf := append(append([]byte(nil), key...), 0)
			buf = strconv.AppendInt(buf, int64(replica), 10)
			points = append(points, ringPoint{
				hash:       XXHash64(buf),
				endpoint:   endpointIndex,
				replica:    replica,
				endpointID: copies[endpointIndex].key(),
			})
		}
	}

	sort.Slice(points, func(i, j int) bool {
		if points[i].hash != points[j].hash {
			return points[i].hash < points[j].hash
		}
		if points[i].endpointID != points[j].endpointID {
			return points[i].endpointID < points[j].endpointID
		}
		return points[i].replica < points[j].replica
	})

	r.endpoints = copies
	r.points = points
	r.ringSize = size
	return nil
}

func (r *RingHash) chooseSize(endpointCount, requested int) int {
	size := 0
	if requested > 0 {
		size = clampInt(requested, r.minSize, r.maxSize)
	} else if r.ringSize > 0 {
		size = clampInt(r.ringSize, r.minSize, r.maxSize)
	} else {
		desired := endpointCount * r.weightScale
		if desired < r.minSize {
			desired = r.minSize
		}
		size = clampInt(desired, r.minSize, r.maxSize)
	}
	if size < endpointCount && r.maxSize >= endpointCount {
		size = endpointCount
	}
	return size
}

func clampInt(value, minValue, maxValue int) int {
	if value < minValue {
		return minValue
	}
	if value > maxValue {
		return maxValue
	}
	return value
}

// apportionPoints assigns exactly total virtual nodes in proportion to weights.
// Every endpoint receives at least one node when total >= len(weights).
func apportionPoints(total int, weights []int) []int {
	counts := make([]int, len(weights))
	if total <= 0 || len(weights) == 0 {
		return counts
	}
	sum := 0
	for _, weight := range weights {
		if weight < 1 {
			weight = 1
		}
		sum += weight
	}

	type remainder struct {
		index    int
		fraction float64
	}
	remainders := make([]remainder, 0, len(weights))
	assigned := 0
	for i, weight := range weights {
		if weight < 1 {
			weight = 1
		}
		exact := float64(total) * float64(weight) / float64(sum)
		base := int(exact)
		if base < 1 {
			base = 1
		}
		counts[i] = base
		assigned += base
		remainders = append(remainders, remainder{
			index:    i,
			fraction: exact - float64(int(exact)),
		})
	}

	sort.SliceStable(remainders, func(i, j int) bool {
		if remainders[i].fraction != remainders[j].fraction {
			return remainders[i].fraction > remainders[j].fraction
		}
		return remainders[i].index < remainders[j].index
	})

	cursor := 0
	for assigned < total {
		counts[remainders[cursor%len(remainders)].index]++
		assigned++
		cursor++
	}
	for assigned > total {
		trimmed := false
		for i := len(remainders) - 1; i >= 0; i-- {
			index := remainders[i].index
			if counts[index] > 1 {
				counts[index]--
				assigned--
				trimmed = true
				if assigned == total {
					break
				}
			}
		}
		if !trimmed {
			break
		}
	}
	return counts
}

// Pick looks up key and returns the first HEALTHY, non-ejected endpoint
// clockwise from the key hash.
func (r *RingHash) Pick(key string) (RingEndpoint, error) {
	return r.PickWithFilter(key, func(endpoint RingEndpoint) bool {
		return endpoint.available(false)
	})
}

// PickServing is like Pick but treats DEGRADED endpoints as eligible.
func (r *RingHash) PickServing(key string) (RingEndpoint, error) {
	return r.PickWithFilter(key, func(endpoint RingEndpoint) bool {
		return endpoint.available(true)
	})
}

// PickHealthy is an alias for Pick.
func (r *RingHash) PickHealthy(key string) (RingEndpoint, error) {
	return r.Pick(key)
}

// PickWithFilter scans clockwise from xxHash64(key) and returns the first
// endpoint accepted by filter. Scanning wraps once around the ring.
func (r *RingHash) PickWithFilter(key string, filter func(RingEndpoint) bool) (RingEndpoint, error) {
	return r.PickHashWithFilter(XXHash64String(key), filter)
}

// PickHashWithFilter is the hash-level form of PickWithFilter.
func (r *RingHash) PickHashWithFilter(hash uint64, filter func(RingEndpoint) bool) (RingEndpoint, error) {
	r.mu.RLock()
	defer r.mu.RUnlock()

	if len(r.points) == 0 {
		return RingEndpoint{}, ErrNoEndpoint
	}
	if filter == nil {
		filter = func(endpoint RingEndpoint) bool {
			return endpoint.available(false)
		}
	}

	start := sort.Search(len(r.points), func(i int) bool {
		return r.points[i].hash >= hash
	})
	if start == len(r.points) {
		start = 0
	}

	for offset := 0; offset < len(r.points); offset++ {
		point := r.points[(start+offset)%len(r.points)]
		endpoint := r.endpoints[point.endpoint]
		if filter(endpoint) {
			return endpoint, nil
		}
	}
	return RingEndpoint{}, ErrNoHealthyEndpoint
}

// UpdateHealth changes an endpoint's health without rebuilding virtual nodes.
func (r *RingHash) UpdateHealth(id string, status HealthStatus) bool {
	r.mu.Lock()
	defer r.mu.Unlock()
	for i := range r.endpoints {
		if r.endpoints[i].key() == id || r.endpoints[i].ID == id {
			r.endpoints[i].Health = status
			return true
		}
	}
	return false
}

// SetEjected changes an endpoint's ejection state without rebuilding virtual
// nodes.
func (r *RingHash) SetEjected(id string, ejected bool) bool {
	r.mu.Lock()
	defer r.mu.Unlock()
	for i := range r.endpoints {
		if r.endpoints[i].key() == id || r.endpoints[i].ID == id {
			r.endpoints[i].Ejected = ejected
			return true
		}
	}
	return false
}

// RingSize returns the number of virtual nodes currently on the ring.
func (r *RingHash) RingSize() int {
	r.mu.RLock()
	defer r.mu.RUnlock()
	return r.ringSize
}

// Endpoints returns a copy of the ring's endpoint set.
func (r *RingHash) Endpoints() []RingEndpoint {
	r.mu.RLock()
	defer r.mu.RUnlock()
	out := make([]RingEndpoint, len(r.endpoints))
	copy(out, r.endpoints)
	return out
}

// Snapshot returns the sorted virtual nodes for diagnostics and churn tests.
func (r *RingHash) Snapshot() []RingPoint {
	r.mu.RLock()
	defer r.mu.RUnlock()
	out := make([]RingPoint, len(r.points))
	for i, point := range r.points {
		out[i] = RingPoint{
			Hash:       point.hash,
			EndpointID: point.endpointID,
			Replica:    point.replica,
		}
	}
	return out
}

// EqualMembership reports whether two ring endpoint sets have identical stable
// IDs, weights, and hash keys.
func EqualMembership(a, b []RingEndpoint) bool {
	if len(a) != len(b) {
		return false
	}
	left := append([]RingEndpoint(nil), a...)
	right := append([]RingEndpoint(nil), b...)
	sort.Slice(left, func(i, j int) bool { return left[i].key() < left[j].key() })
	sort.Slice(right, func(i, j int) bool { return right[i].key() < right[j].key() })
	for i := range left {
		if left[i].key() != right[i].key() || left[i].Weight != right[i].Weight {
			return false
		}
		if left[i].Address != right[i].Address {
			return false
		}
	}
	return true
}

// Lookup is the byte-slice form of PickWithFilter.
func (r *RingHash) Lookup(key []byte, filter func(RingEndpoint) bool) (RingEndpoint, error) {
	return r.PickHashWithFilter(XXHash64(key), filter)
}
