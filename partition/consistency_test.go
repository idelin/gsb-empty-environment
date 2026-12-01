package partition_test

import (
	"errors"
	"fmt"
	"testing"
	"time"

	"prescreen.local/ps-49e98eb022/partition"
)

type wantRecord struct {
	value string
	epoch int32
}

type deterministicCluster struct {
	t              *testing.T
	p              *partition.Partition
	now            time.Time
	tick           time.Duration
	ids            []string
	consumerOffset int64
	consumed       []partition.Record
}

func newDeterministicCluster(t *testing.T, cfg partition.Config, ids ...string) *deterministicCluster {
	t.Helper()
	p, err := partition.NewPartition("orders", cfg, ids...)
	if err != nil {
		t.Fatalf("NewPartition: %v", err)
	}
	return &deterministicCluster{
		t:    t,
		p:    p,
		now:  time.Unix(1700000000, 0).UTC(),
		tick: 10 * time.Millisecond,
		ids:  append([]string(nil), ids...),
	}
}

func (c *deterministicCluster) must(err error) {
	c.t.Helper()
	if err != nil {
		c.t.Fatalf("unexpected error: %v", err)
	}
}

func (c *deterministicCluster) advance(d time.Duration) {
	c.t.Helper()
	c.now = c.now.Add(d)
	c.p.Tick(c.now)
}

func (c *deterministicCluster) bootstrap(id string) {
	c.t.Helper()
	c.must(c.p.Bootstrap(id, c.now))
}

func (c *deterministicCluster) elect(id string) {
	c.t.Helper()
	c.must(c.p.ElectLeader(id, c.now))
}

func (c *deterministicCluster) crash(id string) {
	c.t.Helper()
	c.must(c.p.CrashReplica(id, c.now))
}

func (c *deterministicCluster) restart(id string) {
	c.t.Helper()
	c.must(c.p.RestartReplica(id, c.now))
}

func (c *deterministicCluster) reconcile(id string) partition.ReconcileResult {
	c.t.Helper()
	result, err := c.p.ReconcileFollower(id, c.now)
	c.must(err)
	return result
}

func (c *deterministicCluster) sync(id string) {
	c.t.Helper()
	c.reconcile(id)
	_, err := c.p.CatchUpFollower(id, c.now, 256, 4)
	c.must(err)
}

func (c *deterministicCluster) produce(label string) partition.ProduceResult {
	c.t.Helper()
	result, err := c.p.Produce(c.now, []byte("key-"+label), []byte(label))
	c.must(err)
	return result
}

func (c *deterministicCluster) produceExpectError(label string, target error) {
	c.t.Helper()
	_, err := c.p.Produce(c.now, []byte("key-"+label), []byte(label))
	if !errors.Is(err, target) {
		c.t.Fatalf("produce %q error = %v, want %v", label, err, target)
	}
}

func (c *deterministicCluster) isrContains(id string) bool {
	c.t.Helper()
	for _, member := range c.p.ISR() {
		if member == id {
			return true
		}
	}
	return false
}

func (c *deterministicCluster) replica(id string) *partition.Replica {
	c.t.Helper()
	replica, err := c.p.Replica(id)
	c.must(err)
	return replica
}

// drainCommitted pages through newly committed records in small batches and
// verifies dense offsets at every consumer read.
func (c *deterministicCluster) drainCommitted() []partition.Record {
	c.t.Helper()
	var fresh []partition.Record
	for {
		records, err := c.p.ReadCommitted(c.consumerOffset, 2)
		c.must(err)
		if len(records) == 0 {
			break
		}
		for i, record := range records {
			expectedOffset := c.consumerOffset + int64(i)
			if record.Offset != expectedOffset {
				c.t.Fatalf("consumer offset regression/gap: got %d want %d", record.Offset, expectedOffset)
			}
		}
		c.consumerOffset = records[len(records)-1].Offset + 1
		fresh = append(fresh, records...)
		c.consumed = append(c.consumed, records...)
	}
	return fresh
}

func assertCanonicalLogs(t *testing.T, p *partition.Partition, ids []string, want []wantRecord) {
	t.Helper()
	for _, id := range ids {
		replica, err := p.Replica(id)
		if err != nil {
			t.Fatalf("Replica(%s): %v", id, err)
		}
		records := replica.Log().All()
		if len(records) != len(want) {
			t.Fatalf("replica %s has %d records, want %d", id, len(records), len(want))
		}
		for i, expected := range want {
			record := records[i]
			if record.Offset != int64(i) {
				t.Fatalf("replica %s record %d offset = %d", id, i, record.Offset)
			}
			if string(record.Value) != expected.value {
				t.Fatalf("replica %s offset %d value = %q, want %q", id, i, record.Value, expected.value)
			}
			if record.Epoch != expected.epoch {
				t.Fatalf("replica %s offset %d epoch = %d, want %d", id, i, record.Epoch, expected.epoch)
			}
		}
		if err := replica.EpochCache().Validate(); err != nil {
			t.Fatalf("replica %s epoch cache invalid: %v", id, err)
		}
	}
}

func assertConsumedCanonical(t *testing.T, consumed []partition.Record, want []wantRecord) {
	t.Helper()
	if len(consumed) != len(want) {
		t.Fatalf("consumed %d records, want %d: %s", len(consumed), len(want), recordValues(consumed))
	}
	for i, expected := range want {
		if consumed[i].Offset != int64(i) {
			t.Fatalf("consumed[%d].Offset = %d", i, consumed[i].Offset)
		}
		if string(consumed[i].Value) != expected.value {
			t.Fatalf("consumed[%d] = %q, want %q", i, consumed[i].Value, expected.value)
		}
		if consumed[i].Epoch != expected.epoch {
			t.Fatalf("consumed[%d] epoch = %d, want %d", i, consumed[i].Epoch, expected.epoch)
		}
	}
}

func recordValues(records []partition.Record) []string {
	out := make([]string, 0, len(records))
	for _, record := range records {
		out = append(out, string(record.Value))
	}
	return out
}

func TestSegmentedLogRotationTruncationAndEpochCache(t *testing.T) {
	cfg := partition.DefaultConfig()
	cfg.MaxSegmentRecords = 3
	cfg.MaxSegmentBytes = 1 << 20
	log := partition.NewLog(cfg)

	for i := 0; i < 7; i++ {
		record, err := log.Append(1, partition.Record{Value: []byte(fmt.Sprintf("r%d", i))})
		if err != nil {
			t.Fatalf("Append(%d): %v", i, err)
		}
		if record.Offset != int64(i) || record.Epoch != 1 {
			t.Fatalf("appended record = %+v", record)
		}
	}

	segments := log.Segments()
	gotBases := make([]int64, 0, len(segments))
	gotCounts := make([]int, 0, len(segments))
	for _, segment := range segments {
		gotBases = append(gotBases, segment.BaseOffset)
		gotCounts = append(gotCounts, segment.Records)
	}
	if fmt.Sprint(gotBases) != "[0 3 6]" || fmt.Sprint(gotCounts) != "[3 3 1]" {
		t.Fatalf("segments = bases %v counts %v", gotBases, gotCounts)
	}

	removed, err := log.TruncateTo(5)
	if err != nil {
		t.Fatalf("TruncateTo(5): %v", err)
	}
	if log.LEO() != 5 {
		t.Fatalf("LEO after truncate = %d, want 5", log.LEO())
	}
	if got := recordValues(log.All()); fmt.Sprint(got) != "[r0 r1 r2 r3 r4]" {
		t.Fatalf("log after truncate = %v", got)
	}
	removedValues := recordValues(removed)
	if fmt.Sprint(removedValues) != "[r5 r6]" {
		t.Fatalf("removed = %v, want [r5 r6]", removedValues)
	}

	cache := partition.NewLeaderEpochCache()
	if err := cache.Assign(0, 0); err != nil {
		t.Fatal(err)
	}
	if err := cache.Assign(1, 3); err != nil {
		t.Fatal(err)
	}
	if err := cache.Assign(2, 5); err != nil {
		t.Fatal(err)
	}
	if got := cache.EndOffset(0, 9); got != 3 {
		t.Fatalf("EndOffset(0) = %d, want 3", got)
	}
	if got := cache.EndOffset(1, 9); got != 5 {
		t.Fatalf("EndOffset(1) = %d, want 5", got)
	}
	if got := cache.EndOffset(2, 9); got != 9 {
		t.Fatalf("EndOffset(2) = %d, want LEO 9", got)
	}
	if err := cache.Assign(2, 4); err == nil {
		t.Fatal("conflicting epoch mapping was accepted")
	}
	if err := cache.Assign(1, 2); err == nil {
		t.Fatal("non-monotonic epoch assignment was accepted")
	}
	if err := cache.Validate(); err != nil {
		t.Fatalf("Validate: %v", err)
	}
}

func TestISRTimeoutRejoinAndMinInSyncWriteProtection(t *testing.T) {
	cfg := partition.DefaultConfig()
	cfg.MinInSyncReplicas = 2
	cfg.ReplicaLagTimeout = 80 * time.Millisecond
	cfg.MaxSegmentRecords = 8
	cfg.MaxFetchRecords = 2
	c := newDeterministicCluster(t, cfg, "a", "b", "c")

	c.bootstrap("a")
	c.sync("b")
	c.sync("c")

	for i := 0; i < 4; i++ {
		c.produce(fmt.Sprintf("base-%d", i))
		c.sync("b")
		c.sync("c")
	}
	if hw := c.p.HighWatermark(); hw != 4 {
		t.Fatalf("HW = %d, want 4", hw)
	}
	if fresh := c.drainCommitted(); len(fresh) != 4 {
		t.Fatalf("initial committed read = %d records", len(fresh))
	}

	// c stops fetching. Keep b active at each deterministic clock step so only
	// c crosses replica.lag.time.max.
	for i := 0; i < 6; i++ {
		c.now = c.now.Add(20 * time.Millisecond)
		c.sync("b")
		c.p.Tick(c.now)
	}
	if c.isrContains("c") {
		t.Fatalf("c should have been removed by lag timeout; ISR = %v", c.p.ISR())
	}
	if !c.isrContains("a") || !c.isrContains("b") {
		t.Fatalf("active ISR changed unexpectedly: %v", c.p.ISR())
	}

	result := c.produce("after-timeout-kick-4")
	if result.HighWatermark != 4 || result.Committed {
		t.Fatalf("new record committed before b ack: %+v", result)
	}
	c.sync("b")
	if hw := c.p.HighWatermark(); hw != 5 {
		t.Fatalf("HW after b ack = %d, want 5", hw)
	}
	if fresh := c.drainCommitted(); len(fresh) != 1 || string(fresh[0].Value) != "after-timeout-kick-4" {
		t.Fatalf("post-kick consumer read = %#v", fresh)
	}

	// Crash the only other ISR follower; min.insync.replicas=2 now blocks writes.
	c.crash("b")
	c.produceExpectError("blocked-by-min-isr", partition.ErrMinInSyncReplicas)
	if leo := c.replica("a").LEO(); leo != 5 {
		t.Fatalf("blocked write changed leader LEO to %d, want 5", leo)
	}

	// Restart b, reconcile and catch up; it rejoins the ISR.
	c.restart("b")
	c.sync("b")
	if !c.isrContains("b") {
		t.Fatalf("b did not rejoin ISR: %v", c.p.ISR())
	}

	// c resumes with OffsetsForLeaderEpoch/Fetch and rejoins after catch-up.
	c.sync("c")
	for _, id := range []string{"a", "b", "c"} {
		if !c.isrContains(id) {
			t.Fatalf("%s missing from ISR %v", id, c.p.ISR())
		}
	}
	assertCanonicalLogs(t, c.p, c.ids, []wantRecord{
		{value: "base-0", epoch: 0},
		{value: "base-1", epoch: 0},
		{value: "base-2", epoch: 0},
		{value: "base-3", epoch: 0},
		{value: "after-timeout-kick-4", epoch: 0},
	})
}

func TestEpochGateDoesNotExposeOldEpochTail(t *testing.T) {
	cfg := partition.DefaultConfig()
	cfg.MinInSyncReplicas = 2
	cfg.ReplicaLagTimeout = time.Hour
	cfg.MaxSegmentRecords = 16
	cfg.MaxFetchRecords = 4
	c := newDeterministicCluster(t, cfg, "a", "b")

	c.bootstrap("a")
	c.sync("b")

	base := "committed-base-0"
	c.produce(base)
	c.sync("b")
	if hw := c.p.HighWatermark(); hw != 1 {
		t.Fatalf("base HW = %d, want 1", hw)
	}
	c.drainCommitted()

	// a appends an old-epoch tail. It is replicated to b after an epoch flap
	// back to a, but a has not appended any record in the new current epoch.
	oldTail := "old-epoch-uncommitted-tail"
	c.produce(oldTail)

	c.elect("b")
	c.elect("a")
	if c.p.Epoch() != 2 || c.p.Leader() != "a" {
		t.Fatalf("unexpected epoch state leader=%s epoch=%d", c.p.Leader(), c.p.Epoch())
	}
	c.sync("b")

	if hw := c.p.HighWatermark(); hw != 1 {
		t.Fatalf("HW advanced across old-epoch tail without current epoch record: %d", hw)
	}
	committed, err := c.p.ReadCommitted(0, 16)
	c.must(err)
	assertConsumedCanonical(t, committed, []wantRecord{{value: base, epoch: 0}})
	if records, err := c.p.ReadFromLeader(0, 16); err != nil || len(records) != 2 {
		t.Fatalf("leader should retain old tail for diagnostics: %d records err=%v", len(records), err)
	}

	current := "current-epoch-record"
	result := c.produce(current)
	if result.Epoch != 2 || result.Committed || result.HighWatermark != 1 {
		t.Fatalf("current epoch record should initially be uncommitted: %+v", result)
	}
	c.sync("b")
	if hw := c.p.HighWatermark(); hw != 3 {
		t.Fatalf("HW after current epoch confirmation = %d, want 3", hw)
	}
	fresh := c.drainCommitted()
	if len(fresh) != 2 || fresh[0].Offset != 1 || string(fresh[0].Value) != oldTail || fresh[0].Epoch != 0 {
		t.Fatalf("first incremental record = %#v", fresh)
	}
	if fresh[1].Offset != 2 || string(fresh[1].Value) != current || fresh[1].Epoch != 2 {
		t.Fatalf("second incremental record = %#v", fresh)
	}
	assertConsumedCanonical(t, c.consumed, []wantRecord{
		{value: base, epoch: 0},
		{value: oldTail, epoch: 0},
		{value: current, epoch: 2},
	})
}

func TestLeaderEpochMultiFailoverDivergenceConvergence(t *testing.T) {
	cfg := partition.DefaultConfig()
	cfg.MinInSyncReplicas = 2
	cfg.ReplicaLagTimeout = time.Hour
	cfg.MaxSegmentRecords = 3
	cfg.MaxFetchRecords = 2
	c := newDeterministicCluster(t, cfg, "a", "b", "c")

	// Establish a dense committed prefix across all three replicas in epoch 0.
	c.bootstrap("a")
	c.sync("b")
	c.sync("c")

	baseWant := make([]wantRecord, 6)
	for i := 0; i < 6; i++ {
		label := fmt.Sprintf("base-%d", i)
		baseWant[i] = wantRecord{value: label, epoch: 0}
		c.produce(label)
		c.sync("b")
		c.sync("c")
	}
	if fresh := c.drainCommitted(); len(fresh) != 6 {
		t.Fatalf("base consumer records = %d, want 6", len(fresh))
	}
	if hw := c.p.HighWatermark(); hw != 6 {
		t.Fatalf("base HW = %d, want 6", hw)
	}
	assertCanonicalLogs(t, c.p, c.ids, baseWant)

	// Old leader a appends an uncommitted epoch-0 divergent tail, then crashes.
	badA := "divergent-a-epoch0-offset6"
	badAResult := c.produce(badA)
	if badAResult.Record.Offset != 6 || badAResult.Epoch != 0 || badAResult.Committed || badAResult.HighWatermark != 6 {
		t.Fatalf("uncommitted a branch result = %+v", badAResult)
	}
	if leo := c.replica("a").LEO(); leo != 7 {
		t.Fatalf("a LEO = %d, want 7", leo)
	}
	c.crash("a")

	// b is elected epoch 1 and c negotiates the epoch-0 boundary at offset 6.
	c.elect("b")
	if leader := c.p.Leader(); leader != "b" || c.p.Epoch() != 1 {
		t.Fatalf("after election leader=%s epoch=%d", leader, c.p.Epoch())
	}
	recCToB := c.reconcile("c")
	if recCToB.RequestedEpoch != 0 || recCToB.TruncateOffset != 6 || len(recCToB.RemovedRecords) != 0 {
		t.Fatalf("c->b reconcile = %+v", recCToB)
	}
	c.sync("c")

	// b creates its own uncommitted epoch-1 branch at the same offset, then crashes.
	badB := "divergent-b-epoch1-offset6"
	badBResult := c.produce(badB)
	if badBResult.Record.Offset != 6 || badBResult.Epoch != 1 || badBResult.Committed || badBResult.HighWatermark != 6 {
		t.Fatalf("uncommitted b branch result = %+v", badBResult)
	}
	c.crash("b")

	// c is elected epoch 2. Restarted a queries epoch 0; the leader cache jumps
	// to epoch 2's boundary and the exact divergent tail is truncated.
	c.elect("c")
	if leader := c.p.Leader(); leader != "c" || c.p.Epoch() != 2 {
		t.Fatalf("after second election leader=%s epoch=%d", leader, c.p.Epoch())
	}
	c.restart("a")
	recAToC := c.reconcile("a")
	if recAToC.TruncateOffset != 6 || recAToC.Inferred {
		t.Fatalf("a->c epoch0 boundary reconcile failed: %+v", recAToC)
	}
	if len(recAToC.RemovedRecords) != 1 || string(recAToC.RemovedRecords[0].Value) != badA {
		t.Fatalf("a truncation removed = %#v", recordValues(recAToC.RemovedRecords))
	}
	if leo := c.replica("a").LEO(); leo != 6 {
		t.Fatalf("a LEO after truncation = %d, want 6", leo)
	}
	c.sync("a")
	if !c.isrContains("a") {
		t.Fatalf("a did not rejoin ISR after restart: %v", c.p.ISR())
	}

	// c appends the winning epoch-2 record and replicates it to a. The epoch
	// gate permits HW advancement only after this current-epoch record is acked.
	winC := "canonical-c-epoch2-offset6"
	winCResult := c.produce(winC)
	if winCResult.Epoch != 2 || winCResult.Committed || winCResult.HighWatermark != 6 {
		t.Fatalf("winning c record before replication = %+v", winCResult)
	}
	c.sync("a")
	if hw := c.p.HighWatermark(); hw != 7 {
		t.Fatalf("HW after c epoch record = %d, want 7", hw)
	}
	if fresh := c.drainCommitted(); len(fresh) != 1 || string(fresh[0].Value) != winC || fresh[0].Epoch != 2 {
		t.Fatalf("consumer after c commit = %#v", fresh)
	}

	// Restart b and truncate its epoch-1 divergent tail using c's epoch cache.
	c.restart("b")
	recBToC := c.reconcile("b")
	if recBToC.RequestedEpoch != 1 || recBToC.TruncateOffset != 6 || !recBToC.Inferred {
		t.Fatalf("b->c reconcile = %+v", recBToC)
	}
	if len(recBToC.RemovedRecords) != 1 || string(recBToC.RemovedRecords[0].Value) != badB {
		t.Fatalf("b truncation removed = %#v", recordValues(recBToC.RemovedRecords))
	}
	c.sync("b")
	if !c.isrContains("b") {
		t.Fatalf("b did not rejoin ISR: %v", c.p.ISR())
	}

	// Extend the committed canonical log in epoch 2.
	round2 := []wantRecord{
		{value: "canonical-round2-offset7", epoch: 2},
		{value: "canonical-round2-offset8", epoch: 2},
	}
	for _, expected := range round2 {
		c.produce(expected.value)
		c.sync("a")
		c.sync("b")
	}
	if hw := c.p.HighWatermark(); hw != 9 {
		t.Fatalf("HW after round2 = %d, want 9", hw)
	}
	if fresh := c.drainCommitted(); len(fresh) != 2 {
		t.Fatalf("round2 consumer records = %d, want 2", len(fresh))
	}

	// c now carries another uncommitted branch. Fail it over to a in epoch 3.
	badC := "divergent-c-epoch2-offset9"
	c.produce(badC)
	c.crash("c")
	c.elect("a")
	if leader := c.p.Leader(); leader != "a" || c.p.Epoch() != 3 {
		t.Fatalf("after third election leader=%s epoch=%d", leader, c.p.Epoch())
	}
	c.sync("b")

	winA := "canonical-a-epoch3-offset9"
	winAResult := c.produce(winA)
	if winAResult.Epoch != 3 || winAResult.Record.Offset != 9 || winAResult.Committed || winAResult.HighWatermark != 9 {
		t.Fatalf("winning a epoch3 record before ack = %+v", winAResult)
	}
	c.sync("b")
	if hw := c.p.HighWatermark(); hw != 10 {
		t.Fatalf("final HW after epoch3 commit = %d, want 10", hw)
	}
	if fresh := c.drainCommitted(); len(fresh) != 1 || string(fresh[0].Value) != winA || fresh[0].Epoch != 3 {
		t.Fatalf("final consumer read = %#v", fresh)
	}

	// Restart c; its stale epoch-2 tail is truncated at the epoch-3 boundary.
	c.restart("c")
	recCToA := c.reconcile("c")
	if recCToA.RequestedEpoch != 2 || recCToA.TruncateOffset != 9 {
		t.Fatalf("c->a reconcile = %+v", recCToA)
	}
	if len(recCToA.RemovedRecords) != 1 || string(recCToA.RemovedRecords[0].Value) != badC {
		t.Fatalf("c truncation removed = %#v", recordValues(recCToA.RemovedRecords))
	}
	c.sync("c")
	for _, id := range c.ids {
		if !c.isrContains(id) {
			t.Fatalf("final ISR missing %s: %v", id, c.p.ISR())
		}
	}

	want := append(baseWant,
		wantRecord{value: winC, epoch: 2},
		round2[0],
		round2[1],
		wantRecord{value: winA, epoch: 3},
	)
	assertCanonicalLogs(t, c.p, c.ids, want)
	assertConsumedCanonical(t, c.consumed, want)

	committed, err := c.p.ReadCommitted(0, 128)
	c.must(err)
	assertConsumedCanonical(t, committed, want)

	for _, forbidden := range []string{badA, badB, badC} {
		for _, record := range committed {
			if string(record.Value) == forbidden {
				t.Fatalf("divergent record %q was exposed as committed", forbidden)
			}
		}
	}

	events := c.p.Events()
	var elections, reconciliations, hwAdvances int
	for _, event := range events {
		switch event.Type {
		case "leader-elected":
			elections++
		case "epoch-reconcile":
			reconciliations++
		case "hw-advance":
			hwAdvances++
		}
	}
	if elections < 4 { // bootstrap plus b, c, a
		t.Fatalf("leader election events = %d, want >= 4", elections)
	}
	if reconciliations < 6 {
		t.Fatalf("epoch reconcile events = %d, want >= 6", reconciliations)
	}
	if hwAdvances < 3 {
		t.Fatalf("HW advance events = %d, want >= 3", hwAdvances)
	}
}
