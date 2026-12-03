package changebuffer

// WaterLevel is the four-tier free-space water mark recorded in the
// IBUF_BITMAP page for each leaf page. Lower values mean less free space.
type WaterLevel uint8

const (
	// WaterCritical: free space is below 1/8 of page capacity. Such pages are
	// strictly rejected by the admission filter and forced to synchronous read.
	WaterCritical WaterLevel = 0
	// WaterLow: free space is in [1/8, 1/4) of capacity.
	WaterLow WaterLevel = 1
	// WaterMedium: free space is in [1/4, 1/2) of capacity.
	WaterMedium WaterLevel = 2
	// WaterHigh: free space is at least 1/2 of capacity.
	WaterHigh WaterLevel = 3
)

// String returns the tier name.
func (w WaterLevel) String() string {
	switch w {
	case WaterCritical:
		return "Critical"
	case WaterLow:
		return "Low"
	case WaterMedium:
		return "Medium"
	case WaterHigh:
		return "High"
	default:
		return "Unknown"
	}
}

// ClassifyFree maps an exact free-byte count to the four-tier bitmap level
// using integer boundary arithmetic (free*8 < capacity is the Critical gate).
func ClassifyFree(free, capacity int) WaterLevel {
	if capacity <= 0 || free <= 0 {
		return WaterCritical
	}
	switch {
	case free*8 < capacity: // free < capacity/8
		return WaterCritical
	case free*4 < capacity: // free < capacity/4
		return WaterLow
	case free*2 < capacity: // free < capacity/2
		return WaterMedium
	default:
		return WaterHigh
	}
}

// WaterBoundary returns the minimum free byte count that classifies a page at
// the given level or above. atLeast must be one of WaterLow, WaterMedium or
// WaterHigh; WaterCritical returns 0.
func WaterBoundary(capacity int, atLeast WaterLevel) int {
	switch atLeast {
	case WaterLow:
		return (capacity + 7) / 8 // ceil(capacity/8)
	case WaterMedium:
		return (capacity + 3) / 4 // ceil(capacity/4)
	case WaterHigh:
		return (capacity + 1) / 2 // ceil(capacity/2)
	default:
		return 0
	}
}

// pageWater is the per-page bitmap entry: a coarse four-tier level plus the
// last observed exact free-byte estimate. For cold pages the estimate is
// stale until the next merge, so the filter subtracts pending buffered cost.
type pageWater struct {
	level WaterLevel
	free  int
	cap   int
}

// Bitmap is the in-memory model of the IBUF_BITMAP page: one water entry per
// leaf page. It is safe for single-goroutine use; the Engine serializes all
// access with its mutex.
type Bitmap struct {
	pages map[PageKey]pageWater
}

// NewBitmap creates an empty IBUF_BITMAP.
func NewBitmap() *Bitmap {
	return &Bitmap{pages: make(map[PageKey]pageWater)}
}

// Observe records the current free-space tier of a resident leaf page.
func (b *Bitmap) Observe(p *Page) {
	if b == nil || p == nil || !p.IsLeaf() {
		return
	}
	b.pages[PageKey{Space: p.Space, Page: p.ID}] = pageWater{
		level: ClassifyFree(p.Free(), p.Capacity),
		free:  p.Free(),
		cap:   p.Capacity,
	}
}

// Set installs an explicit bitmap entry (used by tests and by tooling that
// reconstructs bitmap state).
func (b *Bitmap) Set(pk PageKey, level WaterLevel, free, capacity int) {
	b.pages[pk] = pageWater{level: level, free: free, cap: capacity}
}

// Get returns the level, last observed free bytes and presence flag.
func (b *Bitmap) Get(pk PageKey) (WaterLevel, int, bool) {
	w, ok := b.pages[pk]
	if !ok {
		return WaterHigh, 0, false
	}
	return w.level, w.free, true
}

// Level returns the recorded tier, defaulting to WaterHigh for unknown pages.
func (b *Bitmap) Level(pk PageKey) WaterLevel {
	if w, ok := b.pages[pk]; ok {
		return w.level
	}
	return WaterHigh
}

// FreeEstimate returns the last observed free-byte estimate.
func (b *Bitmap) FreeEstimate(pk PageKey) (int, bool) {
	w, ok := b.pages[pk]
	if !ok {
		return 0, false
	}
	return w.free, true
}

// Len returns the number of tracked pages.
func (b *Bitmap) Len() int { return len(b.pages) }

// Count returns how many tracked pages sit at the given level.
func (b *Bitmap) Count(level WaterLevel) int {
	n := 0
	for _, w := range b.pages {
		if w.level == level {
			n++
		}
	}
	return n
}

// Snapshot returns a copy of the page -> level mapping.
func (b *Bitmap) Snapshot() map[PageKey]WaterLevel {
	out := make(map[PageKey]WaterLevel, len(b.pages))
	for k, w := range b.pages {
		out[k] = w.level
	}
	return out
}

// FilterConfig tunes the admission filter.
type FilterConfig struct {
	// ReserveBytes is extra free space reserved per admitted operation
	// (page header/flag growth margin).
	ReserveBytes int
	// BlockLevel is the hardest water gate: pages whose level is <= BlockLevel
	// are rejected. Defaults to WaterCritical, i.e. only space-critical pages
	// are hard-blocked by the bitmap tier.
	BlockLevel WaterLevel
}

// DefaultFilterConfig returns the production-like filter configuration.
func DefaultFilterConfig() FilterConfig {
	return FilterConfig{ReserveBytes: 0, BlockLevel: WaterCritical}
}

// DecisionReason explains an admission decision.
type DecisionReason string

const (
	// DecisionAdmitted means the increment may enter the Change Buffer.
	DecisionAdmitted DecisionReason = "admitted"
	// ReasonUniqueIndex means unique indexes always require a synchronous read.
	ReasonUniqueIndex DecisionReason = "unique-index-must-sync"
	// ReasonSpaceCritical means the bitmap tier is at/under the hard block level.
	ReasonSpaceCritical DecisionReason = "bitmap-space-critical"
	// ReasonFreeSpaceInsufficient means the estimated free space after pending
	// buffered cost cannot hold the operation.
	ReasonFreeSpaceInsufficient DecisionReason = "estimated-free-space-insufficient"
)

// Admission is the filter verdict for one candidate increment.
type Admission struct {
	Allowed bool
	Reason  DecisionReason
	// Level is the bitmap tier of the target page.
	Level WaterLevel
	// ObservedFree is the last exact free-byte estimate from the bitmap.
	ObservedFree int
	// PendingCost is the leaf space already reserved by buffered ops for page.
	PendingCost int
	// Required is the space this operation needs on the physical page.
	Required int
	// EstimatedFree is ObservedFree - PendingCost.
	EstimatedFree int
}

// Filter is the Change Buffer admission screen backed by IBUF_BITMAP.
type Filter struct {
	Bitmap *Bitmap
	Config FilterConfig
}

// NewFilter builds a filter. A zero Config is replaced by defaults.
func NewFilter(bm *Bitmap, cfg FilterConfig) *Filter {
	if cfg.BlockLevel > WaterHigh {
		cfg.BlockLevel = WaterCritical
	}
	return &Filter{Bitmap: bm, Config: cfg}
}

// Admit evaluates one operation against the index spec and the page bitmap.
// pendingCost is the sum of PageCost of operations already buffered for pk.
func (f *Filter) Admit(spec IndexSpec, pk PageKey, op *Op, pendingCost int) Admission {
	required := op.PageCost() + f.Config.ReserveBytes
	level, observedFree, known := f.Bitmap.Get(pk)
	if !known {
		// Unknown pages are treated conservatively as High tier with no exact
		// estimate; the engine always observes pages at creation/merge.
		level = WaterHigh
		observedFree = 0
	}
	est := observedFree - pendingCost
	decision := Admission{
		Level:         level,
		ObservedFree:  observedFree,
		PendingCost:   pendingCost,
		Required:      required,
		EstimatedFree: est,
	}

	// Rule 1: unique indexes can only be mutated after reading the physical
	// page so duplicate-key constraints can be checked. Buffering is forbidden.
	if spec.Unique {
		decision.Reason = ReasonUniqueIndex
		return decision
	}

	// Rule 2: space-critical water tier is a hard intercept.
	if level <= f.Config.BlockLevel {
		decision.Reason = ReasonSpaceCritical
		return decision
	}

	// Rule 3: the coarse bitmap estimate minus already-buffered cost must fit
	// the new operation. Otherwise degrade to a synchronous page read/merge.
	if required > 0 && est < required {
		decision.Reason = ReasonFreeSpaceInsufficient
		return decision
	}

	decision.Allowed = true
	decision.Reason = DecisionAdmitted
	return decision
}
