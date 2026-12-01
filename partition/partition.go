package partition

import (
	"fmt"
	"sort"
	"sync"
	"time"
)

type replicaProgress struct {
	confirmedLEO   int64
	lastFetchAt    time.Time
	lastAckAt      time.Time
	lastCaughtUpAt time.Time
	fetchCount     int64
	ackCount       int64
}

// Partition coordinates one partition's replicas, leader epoch, ISR and HW.
// The in-process implementation models the broker protocol and deterministic
// failure behavior without network or external dependencies.
type Partition struct {
	mu                      sync.Mutex
	id                      string
	cfg                     Config
	replicas                map[string]*Replica
	order                   []string
	leaderID                string
	epoch                   int32
	hw                      int64
	isr                     map[string]struct{}
	progress                map[string]*replicaProgress
	epochGateOpen           bool
	currentEpochFirstOffset int64
	events                  []Event
}

// NewPartition creates a partition with the supplied replica IDs. The first
// leader is installed explicitly with Bootstrap or ElectLeader.
func NewPartition(id string, cfg Config, replicaIDs ...string) (*Partition, error) {
	cfg = cfg.normalized()
	if id == "" {
		return nil, fmt.Errorf("partition: id is required")
	}
	if len(replicaIDs) == 0 {
		return nil, fmt.Errorf("partition: at least one replica is required")
	}
	if cfg.MinInSyncReplicas > len(replicaIDs) {
		return nil, fmt.Errorf("partition: min.insync.replicas %d exceeds replica count %d",
			cfg.MinInSyncReplicas, len(replicaIDs))
	}

	seen := make(map[string]struct{}, len(replicaIDs))
	replicas := make(map[string]*Replica, len(replicaIDs))
	order := make([]string, 0, len(replicaIDs))
	progress := make(map[string]*replicaProgress, len(replicaIDs))
	for _, replicaID := range replicaIDs {
		if replicaID == "" {
			return nil, fmt.Errorf("partition: replica id must not be empty")
		}
		if _, duplicate := seen[replicaID]; duplicate {
			return nil, fmt.Errorf("partition: duplicate replica id %q", replicaID)
		}
		seen[replicaID] = struct{}{}
		order = append(order, replicaID)
		replicas[replicaID] = NewReplica(replicaID, cfg)
		progress[replicaID] = &replicaProgress{}
	}

	return &Partition{
		id:       id,
		cfg:      cfg,
		replicas: replicas,
		order:    order,
		epoch:    -1,
		hw:       0,
		isr:      make(map[string]struct{}),
		progress: progress,
	}, nil
}

// ID returns the partition identifier.
func (p *Partition) ID() string { return p.id }

// Config returns the normalized configuration.
func (p *Partition) Config() Config { return p.cfg }

// Leader returns the current leader replica ID, or "".
func (p *Partition) Leader() string {
	p.mu.Lock()
	defer p.mu.Unlock()
	return p.leaderID
}

// Epoch returns the current monotonic leader epoch.
func (p *Partition) Epoch() int32 {
	p.mu.Lock()
	defer p.mu.Unlock()
	return p.epoch
}

// HighWatermark returns the exclusive committed offset frontier. Records with
// offset < HW are committed and readable by consumers.
func (p *Partition) HighWatermark() int64 {
	p.mu.Lock()
	defer p.mu.Unlock()
	return p.hw
}

// ISR returns the current in-sync replica IDs in configured order.
func (p *Partition) ISR() []string {
	p.mu.Lock()
	defer p.mu.Unlock()
	return p.isrListLocked()
}

func (p *Partition) isrListLocked() []string {
	out := make([]string, 0, len(p.isr))
	for _, id := range p.order {
		if _, ok := p.isr[id]; ok {
			out = append(out, id)
		}
	}
	return out
}

// Replica returns the named replica.
func (p *Partition) Replica(id string) (*Replica, error) {
	p.mu.Lock()
	defer p.mu.Unlock()
	replica, ok := p.replicas[id]
	if !ok {
		return nil, fmt.Errorf("%w: %s", ErrNotFound, id)
	}
	return replica, nil
}

// Events returns a copy of coordination events.
func (p *Partition) Events() []Event {
	p.mu.Lock()
	defer p.mu.Unlock()
	return append([]Event(nil), p.events...)
}

// Snapshot returns a complete deterministic state snapshot.
func (p *Partition) Snapshot() PartitionState {
	p.mu.Lock()
	defer p.mu.Unlock()

	state := PartitionState{
		ID:            p.id,
		Leader:        p.leaderID,
		Epoch:         p.epoch,
		HighWatermark: p.hw,
		ISR:           p.isrListLocked(),
		Replicas:      make([]ReplicaState, 0, len(p.order)),
		Events:        append([]Event(nil), p.events...),
	}
	for _, id := range p.order {
		state.Replicas = append(state.Replicas, p.replicas[id].Snapshot())
	}
	return state
}

func (p *Partition) addEventLocked(now time.Time, eventType, replica string, epoch int32, offset int64, message string) {
	if now.IsZero() {
		now = time.Now()
	}
	p.events = append(p.events, Event{
		At:      now,
		Type:    eventType,
		Replica: replica,
		Epoch:   epoch,
		Offset:  offset,
		Message: message,
	})
}

// Bootstrap installs the initial leader and initializes the full replica set
// as the initial ISR. It is used by deterministic simulation and tests.
func (p *Partition) Bootstrap(leaderID string, now time.Time) error {
	if now.IsZero() {
		now = time.Now()
	}
	p.mu.Lock()
	defer p.mu.Unlock()
	if p.leaderID != "" {
		return fmt.Errorf("partition: already bootstrapped at epoch %d", p.epoch)
	}
	return p.electLocked(leaderID, now, true)
}

// ElectLeader performs a safe leader epoch transition. The candidate must be
// alive, in the current ISR and contain the committed HW prefix.
func (p *Partition) ElectLeader(leaderID string, now time.Time) error {
	if now.IsZero() {
		now = time.Now()
	}
	p.mu.Lock()
	defer p.mu.Unlock()
	return p.electLocked(leaderID, now, false)
}

func (p *Partition) electLocked(leaderID string, now time.Time, bootstrap bool) error {
	candidate, ok := p.replicas[leaderID]
	if !ok {
		return fmt.Errorf("%w: %s", ErrNotFound, leaderID)
	}
	if candidate.Crashed() {
		return fmt.Errorf("%w: %s", ErrReplicaCrashed, leaderID)
	}
	if candidate.LEO() < p.hw {
		return fmt.Errorf("%w: %s LEO %d < HW %d", ErrUnsafeElection, leaderID, candidate.LEO(), p.hw)
	}
	if !bootstrap {
		if _, inISR := p.isr[leaderID]; !inISR {
			return fmt.Errorf("%w: %s", ErrCandidateNotInISR, leaderID)
		}
		if p.leaderID == leaderID {
			return fmt.Errorf("partition: %s is already leader at epoch %d", leaderID, p.epoch)
		}
	}

	if oldLeaderID := p.leaderID; oldLeaderID != "" && oldLeaderID != leaderID {
		p.replicas[oldLeaderID].setRole(RoleFollower)
	}

	p.epoch++
	if err := candidate.becomeLeader(p.epoch); err != nil {
		p.epoch--
		return err
	}
	candidate.setHighWatermark(p.hw)

	p.leaderID = leaderID
	p.epochGateOpen = false
	p.currentEpochFirstOffset = candidate.LEO()

	if bootstrap {
		p.isr = make(map[string]struct{}, len(p.order))
		for _, id := range p.order {
			p.isr[id] = struct{}{}
			progress := p.progress[id]
			progress.confirmedLEO = 0
			progress.lastFetchAt = now
			progress.lastAckAt = now
			progress.lastCaughtUpAt = time.Time{}
		}
	} else {
		for _, id := range p.order {
			progress := p.progress[id]
			progress.lastFetchAt = now
			progress.lastCaughtUpAt = time.Time{}
			if id == leaderID {
				progress.confirmedLEO = candidate.LEO()
				progress.lastAckAt = now
			} else {
				// Confirmations from the old leader epoch cannot validate
				// records in the new epoch. Followers re-ack after Fetch.
				progress.confirmedLEO = 0
			}
		}
	}

	p.addEventLocked(now, "leader-elected", leaderID, p.epoch, p.currentEpochFirstOffset,
		fmt.Sprintf("leader=%s epoch=%d start=%d", leaderID, p.epoch, p.currentEpochFirstOffset))
	return nil
}

// CrashReplica simulates a process crash. The durable log and epoch cache are
// retained; the replica is removed from the ISR and rejected by protocol calls.
func (p *Partition) CrashReplica(replicaID string, now time.Time) error {
	if now.IsZero() {
		now = time.Now()
	}
	p.mu.Lock()
	defer p.mu.Unlock()
	replica, ok := p.replicas[replicaID]
	if !ok {
		return fmt.Errorf("%w: %s", ErrNotFound, replicaID)
	}
	replica.setCrashed(true)
	delete(p.isr, replicaID)
	if progress := p.progress[replicaID]; progress != nil {
		progress.lastCaughtUpAt = time.Time{}
	}
	p.addEventLocked(now, "replica-crashed", replicaID, p.epoch, replica.LEO(), "process stopped")
	return nil
}

// RestartReplica simulates process restart. Log state is durable and retained;
// the replica must run OffsetsForLeaderEpoch reconciliation and Fetch again.
func (p *Partition) RestartReplica(replicaID string, now time.Time) error {
	if now.IsZero() {
		now = time.Now()
	}
	p.mu.Lock()
	defer p.mu.Unlock()
	replica, ok := p.replicas[replicaID]
	if !ok {
		return fmt.Errorf("%w: %s", ErrNotFound, replicaID)
	}
	replica.setCrashed(false)
	if progress := p.progress[replicaID]; progress != nil {
		progress.confirmedLEO = 0
		progress.lastFetchAt = now
		progress.lastAckAt = time.Time{}
		progress.lastCaughtUpAt = time.Time{}
	}
	p.addEventLocked(now, "replica-restarted", replicaID, p.epoch, replica.LEO(), "process restarted; reconciliation required")
	return nil
}

// Produce appends one record to the current leader. The write is rejected when
// the current ISR size is below min.insync.replicas. HW is advanced only by
// advanceHWLocked after replication acknowledgements.
func (p *Partition) Produce(now time.Time, key, value []byte) (ProduceResult, error) {
	if now.IsZero() {
		now = time.Now()
	}
	p.mu.Lock()
	defer p.mu.Unlock()

	if p.leaderID == "" {
		return ProduceResult{}, ErrNotLeader
	}
	p.updateISRLocked(now)
	if len(p.isr) < p.cfg.MinInSyncReplicas {
		return ProduceResult{}, fmt.Errorf("%w: isr=%d min=%d",
			ErrMinInSyncReplicas, len(p.isr), p.cfg.MinInSyncReplicas)
	}

	leader := p.replicas[p.leaderID]
	if leader.Crashed() {
		return ProduceResult{}, fmt.Errorf("%w: leader %s", ErrReplicaCrashed, p.leaderID)
	}

	record, err := leader.Log().Append(p.epoch, Record{
		Key:       append([]byte(nil), key...),
		Value:     append([]byte(nil), value...),
		Timestamp: now.UnixMilli(),
	})
	if err != nil {
		return ProduceResult{}, err
	}

	progress := p.progress[p.leaderID]
	progress.confirmedLEO = leader.LEO()
	progress.lastAckAt = now
	progress.lastFetchAt = now

	p.advanceHWLocked(now)
	p.addEventLocked(now, "produce", p.leaderID, p.epoch, record.Offset,
		fmt.Sprintf("offset=%d key=%q", record.Offset, string(key)))

	return ProduceResult{
		Record:        record,
		Epoch:         p.epoch,
		HighWatermark: p.hw,
		ISR:           p.isrListLocked(),
		Committed:     record.Offset < p.hw,
	}, nil
}

// Fetch handles a follower pull request. It returns records after FetchOffset
// and the leader's current HW.
func (p *Partition) Fetch(request FetchRequest) (FetchResponse, error) {
	if request.Now.IsZero() {
		request.Now = time.Now()
	}
	p.mu.Lock()
	defer p.mu.Unlock()
	return p.fetchLocked(request, request.Now)
}

func (p *Partition) fetchLocked(request FetchRequest, now time.Time) (FetchResponse, error) {
	if p.leaderID == "" {
		return FetchResponse{}, ErrNotLeader
	}
	if request.ReplicaID == "" {
		return FetchResponse{}, fmt.Errorf("%w: replica id is required", ErrNotFound)
	}
	replica, ok := p.replicas[request.ReplicaID]
	if !ok {
		return FetchResponse{}, fmt.Errorf("%w: %s", ErrNotFound, request.ReplicaID)
	}
	if replica.Crashed() {
		return FetchResponse{}, fmt.Errorf("%w: %s", ErrReplicaCrashed, request.ReplicaID)
	}
	if request.LeaderEpoch != p.epoch {
		return FetchResponse{}, fmt.Errorf("%w: request epoch %d, current %d",
			ErrStaleLeaderEpoch, request.LeaderEpoch, p.epoch)
	}
	if request.FetchOffset < 0 {
		return FetchResponse{}, fmt.Errorf("%w: negative fetch offset", ErrBadOffset)
	}

	leader := p.replicas[p.leaderID]
	leaderLEO := leader.LEO()
	if request.FetchOffset > leaderLEO {
		return FetchResponse{}, fmt.Errorf("%w: fetch offset %d is ahead of leader LEO %d",
			ErrBadOffset, request.FetchOffset, leaderLEO)
	}

	maxRecords := request.MaxRecords
	if maxRecords <= 0 {
		maxRecords = p.cfg.MaxFetchRecords
	}
	records, err := leader.Log().Read(request.FetchOffset, maxRecords)
	if err != nil {
		return FetchResponse{}, err
	}

	progress := p.progress[request.ReplicaID]
	progress.lastFetchAt = now
	progress.fetchCount++

	return FetchResponse{
		LeaderEpoch:   p.epoch,
		HighWatermark: p.hw,
		Records:       records,
	}, nil
}

// AcknowledgeLEO records that a follower has durably appended through leo. It
// updates ISR membership and then attempts HW advancement.
func (p *Partition) AcknowledgeLEO(replicaID string, leo int64, now time.Time) (int64, error) {
	if now.IsZero() {
		now = time.Now()
	}
	p.mu.Lock()
	defer p.mu.Unlock()
	return p.acknowledgeLocked(replicaID, leo, now)
}

func (p *Partition) acknowledgeLocked(replicaID string, leo int64, now time.Time) (int64, error) {
	replica, ok := p.replicas[replicaID]
	if !ok {
		return 0, fmt.Errorf("%w: %s", ErrNotFound, replicaID)
	}
	if replica.Crashed() {
		return 0, fmt.Errorf("%w: %s", ErrReplicaCrashed, replicaID)
	}
	if leo < 0 {
		return 0, fmt.Errorf("%w: negative ack LEO", ErrBadOffset)
	}
	if leo > replica.LEO() {
		return 0, fmt.Errorf("%w: ack LEO %d exceeds replica LEO %d", ErrBadOffset, leo, replica.LEO())
	}

	progress := p.progress[replicaID]
	if leo > progress.confirmedLEO {
		progress.confirmedLEO = leo
	}
	progress.lastAckAt = now
	progress.ackCount++

	p.updateISRLocked(now)
	p.advanceHWLocked(now)
	return p.hw, nil
}

// PullAndApply performs one deterministic follower pull: Fetch a batch from
// the leader, append it locally, acknowledge the new LEO, and perform a
// zero-progress Fetch so the updated HW is propagated to the follower.
func (p *Partition) PullAndApply(replicaID string, now time.Time, maxRecords int) (FetchResponse, error) {
	if now.IsZero() {
		now = time.Now()
	}
	p.mu.Lock()
	defer p.mu.Unlock()

	replica, ok := p.replicas[replicaID]
	if !ok {
		return FetchResponse{}, fmt.Errorf("%w: %s", ErrNotFound, replicaID)
	}
	if replica.Crashed() {
		return FetchResponse{}, fmt.Errorf("%w: %s", ErrReplicaCrashed, replicaID)
	}
	if replica.LeaderEpoch() != p.epoch {
		return FetchResponse{}, fmt.Errorf("%w: follower %s epoch %d, current %d; reconcile first",
			ErrStaleLeaderEpoch, replicaID, replica.LeaderEpoch(), p.epoch)
	}

	fetchOffset := replica.LEO()
	response, err := p.fetchLocked(FetchRequest{
		ReplicaID:   replicaID,
		LeaderEpoch: p.epoch,
		FetchOffset: fetchOffset,
		MaxRecords:  maxRecords,
		Now:         now,
	}, now)
	if err != nil {
		return FetchResponse{}, err
	}
	if err := replica.ApplyFetch(response); err != nil {
		return FetchResponse{}, err
	}

	if _, err := p.acknowledgeLocked(replicaID, replica.LEO(), now); err != nil {
		return FetchResponse{}, err
	}

	// A second pull at the new LEO has no records but carries the HW advanced
	// by the acknowledgement above.
	hwResponse, err := p.fetchLocked(FetchRequest{
		ReplicaID:   replicaID,
		LeaderEpoch: p.epoch,
		FetchOffset: replica.LEO(),
		MaxRecords:  1,
		Now:         now,
	}, now)
	if err == nil {
		_ = replica.ApplyFetch(hwResponse)
	}
	return response, nil
}

// CatchUpFollower repeatedly pulls until a batch contains no records or the
// batch limit is reached.
func (p *Partition) CatchUpFollower(replicaID string, now time.Time, maxBatches, maxRecords int) (int, error) {
	if maxBatches <= 0 {
		maxBatches = 1024
	}
	for batch := 0; batch < maxBatches; batch++ {
		response, err := p.PullAndApply(replicaID, now, maxRecords)
		if err != nil {
			return batch, err
		}
		if len(response.Records) == 0 {
			return batch + 1, nil
		}
	}
	return maxBatches, fmt.Errorf("partition: follower %s did not catch up within %d batches", replicaID, maxBatches)
}

// OffsetsForLeaderEpoch implements the KIP-101 epoch offset query against the
// current leader's monotonic epoch cache.
func (p *Partition) OffsetsForLeaderEpoch(request EpochOffsetRequest) (EpochOffsetResponse, error) {
	p.mu.Lock()
	defer p.mu.Unlock()
	return p.epochOffsetLocked(request)
}

func (p *Partition) epochOffsetLocked(request EpochOffsetRequest) (EpochOffsetResponse, error) {
	if p.leaderID == "" {
		return EpochOffsetResponse{}, ErrNotLeader
	}
	if _, ok := p.replicas[request.ReplicaID]; !ok {
		return EpochOffsetResponse{}, fmt.Errorf("%w: %s", ErrNotFound, request.ReplicaID)
	}
	if request.Epoch < 0 {
		return EpochOffsetResponse{}, fmt.Errorf("%w: requested epoch %d", ErrBadOffset, request.Epoch)
	}

	leader := p.replicas[p.leaderID]
	entry, ok := leader.EpochCache().Get(request.Epoch)
	if !ok {
		if boundary, found := leader.EpochCache().FirstBoundaryAfter(request.Epoch); found {
			return EpochOffsetResponse{
				LeaderEpoch:    p.epoch,
				RequestedEpoch: request.Epoch,
				EndOffset:      boundary,
				Inferred:       true,
			}, nil
		}
		return EpochOffsetResponse{}, fmt.Errorf("%w: leader %s has no mapping for epoch %d",
			ErrEpochNotFound, p.leaderID, request.Epoch)
	}
	endOffset := leader.EpochCache().EndOffset(request.Epoch, leader.LEO())
	_ = entry

	return EpochOffsetResponse{
		LeaderEpoch:    p.epoch,
		RequestedEpoch: request.Epoch,
		EndOffset:      endOffset,
		Inferred:       false,
	}, nil
}

// ReconcileFollower runs OffsetsForLeaderEpoch with the new leader and truncates
// the follower's divergent tail to the negotiated exact epoch boundary.
func (p *Partition) ReconcileFollower(replicaID string, now time.Time) (ReconcileResult, error) {
	if now.IsZero() {
		now = time.Now()
	}
	p.mu.Lock()
	defer p.mu.Unlock()

	replica, ok := p.replicas[replicaID]
	if !ok {
		return ReconcileResult{}, fmt.Errorf("%w: %s", ErrNotFound, replicaID)
	}
	if replica.Crashed() {
		return ReconcileResult{}, fmt.Errorf("%w: %s", ErrReplicaCrashed, replicaID)
	}
	if p.leaderID == "" {
		return ReconcileResult{}, ErrNotLeader
	}

	requestedEpoch := p.epoch
	if latest, ok := replica.EpochCache().Latest(); ok {
		requestedEpoch = latest.Epoch
	}

	response, err := p.epochOffsetLocked(EpochOffsetRequest{
		ReplicaID:          replicaID,
		CurrentLeaderEpoch: replica.LeaderEpoch(),
		Epoch:              requestedEpoch,
	})
	if err != nil {
		return ReconcileResult{}, err
	}

	if response.EndOffset < replica.HW() {
		return ReconcileResult{}, fmt.Errorf("%w: %s target %d < local HW %d",
			ErrTruncationUnsafe, replicaID, response.EndOffset, replica.HW())
	}

	truncateOffset := response.EndOffset
	if truncateOffset > replica.LEO() {
		// The follower is behind the negotiated boundary rather than ahead.
		// There is no divergent tail to remove; Fetch will fill the prefix.
		truncateOffset = replica.LEO()
	}
	removed, err := replica.TruncateTo(truncateOffset)
	if err != nil {
		return ReconcileResult{}, err
	}
	replica.setLeaderEpoch(p.epoch)

	progress := p.progress[replicaID]
	progress.confirmedLEO = replica.LEO()
	progress.lastFetchAt = now
	progress.lastAckAt = now

	p.addEventLocked(now, "epoch-reconcile", replicaID, p.epoch, response.EndOffset,
		fmt.Sprintf("query_epoch=%d truncate=%d removed=%d", requestedEpoch, response.EndOffset, len(removed)))

	return ReconcileResult{
		RequestedEpoch: requestedEpoch,
		LeaderEpoch:    p.epoch,
		TruncateOffset: response.EndOffset,
		RemovedRecords: removed,
		Inferred:       response.Inferred,
	}, nil
}

// Tick advances deterministic lag-time processing. It removes ISR members whose
// Fetch/contact age exceeds ReplicaLagTimeout and re-adds caught-up replicas.
func (p *Partition) Tick(now time.Time) []string {
	if now.IsZero() {
		now = time.Now()
	}
	p.mu.Lock()
	defer p.mu.Unlock()
	p.updateISRLocked(now)
	p.advanceHWLocked(now)
	return p.isrListLocked()
}

func (p *Partition) updateISRLocked(now time.Time) {
	timeout := p.cfg.ReplicaLagTimeout

	for _, id := range p.order {
		if id == p.leaderID {
			continue
		}
		if _, inISR := p.isr[id]; !inISR {
			continue
		}
		progress := p.progress[id]
		if now.Sub(progress.lastFetchAt) > timeout {
			delete(p.isr, id)
			progress.lastCaughtUpAt = time.Time{}
			p.addEventLocked(now, "isr-remove-timeout", id, p.epoch, progress.confirmedLEO,
				fmt.Sprintf("lag timeout %s; last_fetch=%s", timeout, progress.lastFetchAt.Format(time.RFC3339Nano)))
		}
	}

	for _, id := range p.order {
		if _, inISR := p.isr[id]; inISR {
			continue
		}
		replica := p.replicas[id]
		if replica.Crashed() {
			continue
		}
		progress := p.progress[id]
		recent := !progress.lastFetchAt.IsZero() && now.Sub(progress.lastFetchAt) <= timeout
		caughtUp := progress.confirmedLEO >= p.hw
		if recent && caughtUp {
			p.isr[id] = struct{}{}
			progress.lastCaughtUpAt = now
			p.addEventLocked(now, "isr-add-caught-up", id, p.epoch, progress.confirmedLEO,
				"replica caught up to HW and rejoined ISR")
		}
	}
}

func (p *Partition) advanceHWLocked(now time.Time) {
	leader := p.replicas[p.leaderID]
	leaderLEO := leader.LEO()
	firstCurrentEpochOffset := p.currentEpochFirstOffset

	if !p.epochGateOpen && leaderLEO > firstCurrentEpochOffset {
		allCurrentEpochConfirmed := true
		for id := range p.isr {
			if p.progress[id].confirmedLEO <= firstCurrentEpochOffset {
				allCurrentEpochConfirmed = false
				break
			}
		}
		if allCurrentEpochConfirmed {
			p.epochGateOpen = true
			p.addEventLocked(now, "epoch-hw-gate-open", p.leaderID, p.epoch, firstCurrentEpochOffset,
				"at least one current-epoch record is confirmed by every ISR replica")
		}
	}

	if !p.epochGateOpen {
		return
	}

	minConfirmedLEO := leaderLEO
	for id := range p.isr {
		if id == p.leaderID {
			continue
		}
		if confirmed := p.progress[id].confirmedLEO; confirmed < minConfirmedLEO {
			minConfirmedLEO = confirmed
		}
	}

	if minConfirmedLEO > p.hw {
		oldHW := p.hw
		p.hw = minConfirmedLEO
		p.replicas[p.leaderID].setHighWatermark(p.hw)
		p.addEventLocked(now, "hw-advance", p.leaderID, p.epoch, p.hw,
			fmt.Sprintf("HW %d -> %d; min ISR confirmed LEO", oldHW, p.hw))
	}
}

// ReadCommitted reads only offsets in [offset, HW), providing monotonic
// consumer access to committed records.
func (p *Partition) ReadCommitted(offset int64, maxRecords int) ([]Record, error) {
	p.mu.Lock()
	defer p.mu.Unlock()

	if p.leaderID == "" {
		return nil, ErrNotLeader
	}
	if offset < 0 {
		return nil, fmt.Errorf("%w: negative consumer offset", ErrBadOffset)
	}
	if offset >= p.hw {
		return []Record{}, nil
	}
	if maxRecords <= 0 {
		maxRecords = p.cfg.MaxFetchRecords
	}

	records, err := p.replicas[p.leaderID].Log().Read(offset, maxRecords)
	if err != nil {
		return nil, err
	}
	committed := make([]Record, 0, len(records))
	for _, record := range records {
		if record.Offset < p.hw {
			committed = append(committed, record)
		}
	}
	return committed, nil
}

// ReadFromLeader reads the leader log without HW filtering. It is intended for
// diagnostics and divergence inspection.
func (p *Partition) ReadFromLeader(offset int64, maxRecords int) ([]Record, error) {
	p.mu.Lock()
	defer p.mu.Unlock()
	if p.leaderID == "" {
		return nil, ErrNotLeader
	}
	return p.replicas[p.leaderID].Log().Read(offset, maxRecords)
}

// SortedReplicaIDs returns configured replica IDs sorted for deterministic
// external tooling.
func SortedReplicaIDs(ids []string) []string {
	out := append([]string(nil), ids...)
	sort.Strings(out)
	return out
}
