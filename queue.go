package apf

import "time"

const (
	defaultQueues           = 16
	defaultHandSize         = 9
	defaultQueueLengthLimit = 50
	defaultSeatQuantum      = 10 * time.Millisecond
	defaultWorkEstimate     = time.Millisecond
)

// seatLease is one seat allocated from a level's nominal pool. An empty
// lender means the seat belongs to the owning level itself; otherwise lender
// is the name of the level whose nominal pool is borrowed.
type seatLease struct {
	lender string
	seats  int
}

// reqState is the mutable internal record of one request.
type reqState struct {
	id    uint64
	extID string
	req   Request
	cls   Classification
	owner *levelState
	seq   uint64

	width    int
	duration time.Duration
	// work is the SBFQ virtual work in seat-work units (nanoseconds of one
	// seat): width * estimated duration.
	work int64

	state      RequestState
	queueIdx   int
	enqueuedAt time.Duration
	startedAt  time.Duration
	finishedAt time.Duration
	finishAt   time.Duration

	attempts int
	reason   RejectReason
	errText  string

	leases []seatLease
}

// shard is one FIFO shuffle-shard queue with its own virtual dispatch meter.
type shard struct {
	index   int
	waiting []*reqState
	// nextR is the virtual finish meter (seat-work ns) at which the queue's
	// next dispatch boundary sits. The head candidate's virtual finish tag is
	// nextR + head.work.
	nextR int64
}

// levelState bundles a PriorityLevel's shard set, fair meters and seat ledger.
type levelState struct {
	cfg    PriorityLevelConfig
	sel    *ShardSelector
	shards []*shard

	// Seat ledger against the level's NominalSeats pool.
	ownUsed  int // own requests occupying own-pool seats
	borrowed int // seats this level borrows from other pools
	lent     int // seats of this pool lent to other levels

	peakSeatsInUse int
	peakBorrowed   int
	peakLent       int

	running map[uint64]*reqState
}

func (lv *levelState) waitingCount() int {
	n := 0
	for _, q := range lv.shards {
		n += len(q.waiting)
	}
	return n
}

func (lv *levelState) runningCount() int { return len(lv.running) }

func (lv *levelState) seatsInUse() int {
	total := 0
	for _, r := range lv.running {
		total += r.width
	}
	return total
}

func (lv *levelState) backlogs() []int {
	out := make([]int, len(lv.shards))
	for i, q := range lv.shards {
		out[i] = len(q.waiting)
	}
	return out
}

// pickCandidate returns the shard head with the smallest virtual finish tag
// among shards not blocked in the current dispatch pass. Ties resolve by
// queue index and then arrival sequence for deterministic scheduling.
func (lv *levelState) pickCandidate(blocked map[int]bool) *reqState {
	var best *reqState
	var bestTag int64
	for _, q := range lv.shards {
		if blocked[q.index] || len(q.waiting) == 0 {
			continue
		}
		head := q.waiting[0]
		tag := q.nextR + head.work
		if best == nil || tag < bestTag ||
			(tag == bestTag && (q.index < best.queueIdx ||
				(q.index == best.queueIdx && head.seq < best.seq))) {
			best = head
			bestTag = tag
		}
	}
	return best
}

func (lv *levelState) removeWaiter(r *reqState) {
	q := lv.shards[r.queueIdx]
	for i, candidate := range q.waiting {
		if candidate == r {
			q.waiting = append(q.waiting[:i], q.waiting[i+1:]...)
			return
		}
	}
}

// deriveSeats resolves the request's seat width and effective estimated
// duration. WorkEstimate is quantized into SeatQuantum-sized seat widths, with
// InitialSeats as the mandatory baseline ("initial seat tolerance") and an
// optional per-request cap. An explicit Request.Seats overrides the estimate.
func deriveSeats(req Request, q QueuingConfig) (int, time.Duration) {
	duration := req.WorkEstimate
	if duration <= 0 {
		duration = defaultWorkEstimate
	}
	width := req.Seats
	if width <= 0 {
		quantum := q.SeatQuantum
		if quantum <= 0 {
			quantum = defaultSeatQuantum
		}
		width = int((int64(duration) + int64(quantum) - 1) / int64(quantum))
	}
	if q.InitialSeats > 0 && width < q.InitialSeats {
		width = q.InitialSeats
	}
	if width < 1 {
		width = 1
	}
	if q.MaxSeatsPerRequest > 0 && width > q.MaxSeatsPerRequest {
		width = q.MaxSeatsPerRequest
	}
	return width, duration
}

// roundPercent resolves a percentage of a nominal seat count using
// round-half-up, matching the APF LendableCL/BorrowingCL definitions.
func roundPercent(nominal, percent int) int {
	if percent <= 0 || nominal <= 0 {
		return 0
	}
	return (nominal*percent + 50) / 100
}

func normalizeQueuing(q QueuingConfig, levelName string) QueuingConfig {
	if q.Queues <= 0 {
		q.Queues = defaultQueues
	}
	if q.HandSize <= 0 {
		q.HandSize = min(defaultHandSize, q.Queues)
	}
	if q.HandSize > q.Queues {
		q.HandSize = q.Queues
	}
	if q.QueueLengthLimit <= 0 {
		q.QueueLengthLimit = defaultQueueLengthLimit
	}
	if q.SeatQuantum <= 0 {
		q.SeatQuantum = defaultSeatQuantum
	}
	if q.InitialSeats <= 0 {
		q.InitialSeats = 1
	}
	if q.ShardSeed == 0 {
		q.ShardSeed = fnv1a64WithSeed(levelName, 0x5EED_4A7E_5EED_0002)
	}
	return q
}

func maxInt(a, b int) int {
	if a > b {
		return a
	}
	return b
}

func minInt(a, b int) int {
	if a < b {
		return a
	}
	return b
}
