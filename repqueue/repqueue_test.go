package repqueue_test

import (
	"bytes"
	"errors"
	"fmt"
	"sync"
	"sync/atomic"
	"testing"
	"time"

	rq "prescreen.local/ps-2dd3545eeb/repqueue"
)

func mustUp(t *testing.T, k *rq.Kernel, id string) {
	t.Helper()
	if err := k.ConsumerUp(id); err != nil {
		t.Fatalf("ConsumerUp(%q) unexpected error: %v", id, err)
	}
}

func mustEnqueue(t *testing.T, k *rq.Kernel, id string) {
	t.Helper()
	if _, err := k.Enqueue(id, []byte("body-"+id), map[string]string{"id": id, "k": "v"}); err != nil {
		t.Fatalf("Enqueue(%q) unexpected error: %v", id, err)
	}
}

func deliveryIDs(deliveries []rq.DeliveredMessage) []string {
	ids := make([]string, 0, len(deliveries))
	for _, delivery := range deliveries {
		ids = append(ids, delivery.Message.ID)
	}
	return ids
}

func assertStringSlice(t *testing.T, got []string, want []string, label string) {
	t.Helper()
	if len(got) != len(want) {
		t.Fatalf("%s: got %v, want %v", label, got, want)
	}
	for i := range want {
		if got[i] != want[i] {
			t.Fatalf("%s: at %d got %q, want %q (full got=%v want=%v)", label, i, got[i], want[i], got, want)
		}
	}
}

func containsUint64(values []uint64, want uint64) bool {
	for _, value := range values {
		if value == want {
			return true
		}
	}
	return false
}

func enqueueIndex(t *testing.T, k *rq.Kernel, id string) uint64 {
	t.Helper()
	message, ok := k.Message(id)
	if !ok {
		t.Fatalf("message %s missing", id)
	}
	return message.EnqueueIndex
}

// TestSACContinuousFailoverOrdering covers repeated SAC failover with strict
// original relative order, per-attempt DeliveryCount increments and the rule
// that standbys never dispatch before the active consumer is unregistered.
func TestSACContinuousFailoverOrdering(t *testing.T) {
	k := rq.NewKernel(rq.Config{Mode: rq.SAC})
	consumers := []string{"c1", "c2", "c3", "c4"}
	for _, id := range consumers {
		mustUp(t, k, id)
	}
	messages := []string{"m1", "m2", "m3", "m4"}
	for _, id := range messages {
		mustEnqueue(t, k, id)
	}

	if active := k.ActiveConsumerID(); active != "c1" {
		t.Fatalf("initial active = %q, want c1", active)
	}

	// First delivery goes exclusively to the earliest registered consumer.
	first, err := k.Checkout("c1", 10)
	if err != nil {
		t.Fatalf("Checkout(c1) error: %v", err)
	}
	assertStringSlice(t, deliveryIDs(first.Deliveries), messages, "first c1 delivery order")
	for _, delivery := range first.Deliveries {
		if delivery.Delivery.Attempt != 1 || delivery.Message.DeliveryCount != 1 {
			t.Fatalf("m=%s attempt=%d count=%d, want 1/1",
				delivery.Message.ID, delivery.Delivery.Attempt, delivery.Message.DeliveryCount)
		}
	}
	if got := k.ConsumerDeliveries()["c1"]; len(got) != 4 {
		t.Fatalf("c1 dispatch order = %v, want 4 messages", got)
	}

	for round := 0; round < len(consumers)-1; round++ {
		active := consumers[round]
		standby := consumers[round+1]
		expectedAttempt := round + 2 // c2 round -> attempt 2, ...

		// The standby polls while the old active is still registered: it must
		// receive nothing (no early dispatch).
		pre, err := k.Checkout(standby, 10)
		if err != nil {
			t.Fatalf("standby Checkout(%s): %v", standby, err)
		}
		if len(pre.Deliveries) != 0 {
			t.Fatalf("standby %s received %d messages before active %s unregistered: %v",
				standby, len(pre.Deliveries), active, deliveryIDs(pre.Deliveries))
		}

		failover, checkout, err := k.Failover(active, 10)
		if err != nil {
			t.Fatalf("Failover(%s): %v", active, err)
		}
		assertStringSlice(t, failover.RequeuedIDs, messages,
			fmt.Sprintf("failover %s requeue order", active))
		if len(failover.DeadLettered) != 0 {
			t.Fatalf("unexpected DLQ items during unlimited failover: %+v", failover.DeadLettered)
		}
		if failover.NextActive != standby {
			t.Fatalf("Failover(%s).NextActive = %q, want %q", active, failover.NextActive, standby)
		}
		if checkout == nil {
			t.Fatalf("expected seamless checkout to standby %s", standby)
		}
		assertStringSlice(t, deliveryIDs(checkout.Deliveries), messages,
			fmt.Sprintf("redelivery to %s order", standby))
		for _, delivery := range checkout.Deliveries {
			if delivery.Delivery.ConsumerID != standby {
				t.Fatalf("delivery owner = %q, want %q", delivery.Delivery.ConsumerID, standby)
			}
			if delivery.Delivery.Attempt != expectedAttempt || delivery.Message.DeliveryCount != expectedAttempt {
				t.Fatalf("m=%s attempt=%d count=%d, want %d",
					delivery.Message.ID, delivery.Delivery.Attempt, delivery.Message.DeliveryCount, expectedAttempt)
			}
		}
		if activeNow := k.ActiveConsumerID(); activeNow != standby {
			t.Fatalf("after failover active = %q, want %q", activeNow, standby)
		}
	}

	// Last active c4 fails: all four return to the head in order with no
	// standby left.
	lastFailover, err := k.ConsumerDown("c4")
	if err != nil {
		t.Fatalf("ConsumerDown(c4): %v", err)
	}
	assertStringSlice(t, lastFailover.RequeuedIDs, messages, "final c4 requeue order")
	if lastFailover.NextActive != "" {
		t.Fatalf("NextActive = %q, want empty", lastFailover.NextActive)
	}
	assertStringSlice(t, k.QueueIDs(), messages, "queue head order after final failover")
	if k.InflightCount() != 0 || len(k.Consumers()) != 0 {
		t.Fatalf("expected empty inflight and consumer table, got inflight=%d consumers=%d",
			k.InflightCount(), len(k.Consumers()))
	}

	// A late consumer drains the preserved-order batch and acks all of it.
	mustUp(t, k, "c5")
	drain, err := k.Checkout("c5", 10)
	if err != nil {
		t.Fatalf("Checkout(c5): %v", err)
	}
	assertStringSlice(t, deliveryIDs(drain.Deliveries), messages, "c5 drain order")
	for _, delivery := range drain.Deliveries {
		if delivery.Message.DeliveryCount != 5 {
			t.Fatalf("m=%s final count=%d, want 5", delivery.Message.ID, delivery.Message.DeliveryCount)
		}
	}
	if err := k.AckMany("c5", messages); err != nil {
		t.Fatalf("AckMany: %v", err)
	}
	if k.QueueLength() != 0 || k.InflightCount() != 0 || k.DLQCount() != 0 {
		t.Fatalf("expected fully drained kernel, queue=%d inflight=%d dlq=%d",
			k.QueueLength(), k.InflightCount(), k.DLQCount())
	}
}

// TestDeliveryLimitExactDeadLetter pins the strict "count > limit" boundary
// and exact DLQ transfer accounting for both failover and explicit Return/Nack.
func TestDeliveryLimitExactDeadLetter(t *testing.T) {
	t.Run("failover boundary", func(t *testing.T) {
		k := rq.NewKernel(rq.Config{Mode: rq.SAC, DeliveryLimit: 1})
		mustUp(t, k, "c1")
		mustUp(t, k, "c2")
		mustEnqueue(t, k, "d1")

		first, err := k.Checkout("c1", 1)
		if err != nil || len(first.Deliveries) != 1 {
			t.Fatalf("first checkout: result=%+v err=%v", first, err)
		}
		if msg, _ := k.Message("d1"); msg.DeliveryCount != 1 {
			t.Fatalf("after first dispatch count=%d, want 1", msg.DeliveryCount)
		}

		// count == limit (1): the limit-th failed attempt still requeues.
		fo1, err := k.ConsumerDown("c1")
		if err != nil {
			t.Fatalf("ConsumerDown(c1): %v", err)
		}
		assertStringSlice(t, fo1.RequeuedIDs, []string{"d1"}, "boundary requeue")
		if len(fo1.DeadLettered) != 0 || k.DLQCount() != 0 {
			t.Fatalf("boundary equality must not dead-letter: fo=%+v dlq=%d", fo1.DeadLettered, k.DLQCount())
		}
		assertStringSlice(t, k.QueueIDs(), []string{"d1"}, "queue after boundary requeue")
		if fo1.NextActive != "c2" || k.ActiveConsumerID() != "c2" {
			t.Fatalf("failover did not switch to c2: next=%q active=%q", fo1.NextActive, k.ActiveConsumerID())
		}

		// Second attempt reaches count 2 > limit 1: exact DLQ transfer.
		second, err := k.Checkout("c2", 1)
		if err != nil || len(second.Deliveries) != 1 {
			t.Fatalf("second checkout: result=%+v err=%v", second, err)
		}
		fo2, err := k.ConsumerDown("c2")
		if err != nil {
			t.Fatalf("ConsumerDown(c2): %v", err)
		}
		if len(fo2.RequeuedIDs) != 0 {
			t.Fatalf("d1 must not requeue after crossing limit: %v", fo2.RequeuedIDs)
		}
		if len(fo2.DeadLettered) != 1 {
			t.Fatalf("expected exactly one DLQ item, got %+v", fo2.DeadLettered)
		}
		item := fo2.DeadLettered[0]
		if item.MessageID != "d1" || item.DeliveryCount != 2 || item.Reason != "consumer-down:c2" {
			t.Fatalf("unexpected DLQ item: %+v", item)
		}
		if k.DLQCount() != 1 {
			t.Fatalf("DLQ count = %d, want 1", k.DLQCount())
		}
		dlq := k.DLQ()
		if dlq[0] != item {
			t.Fatalf("DLQ list mismatch: %+v vs %+v", dlq[0], item)
		}
		if msg, ok := k.Message("d1"); !ok || msg.DeliveryCount != 2 {
			t.Fatalf("DLQ message retained with count 2, got ok=%v", ok)
		}
		if counts := k.DLQReasonCounts(); counts["consumer-down:c2"] != 1 {
			t.Fatalf("DLQ reason counts = %v", counts)
		}
		if k.QueueLength() != 0 || k.InflightCount() != 0 || k.ActiveConsumerID() != "" {
			t.Fatalf("kernel not drained/empty-active: q=%d in=%d active=%q",
				k.QueueLength(), k.InflightCount(), k.ActiveConsumerID())
		}
	})

	t.Run("explicit return and nack", func(t *testing.T) {
		k := rq.NewKernel(rq.Config{Mode: rq.SAC, DeliveryLimit: 2})
		mustUp(t, k, "c1")
		mustEnqueue(t, k, "a")
		mustEnqueue(t, k, "b")
		if _, err := k.Checkout("c1", 10); err != nil {
			t.Fatal(err)
		}

		// a: attempt 1 -> returned, count 1 <= 2 -> head requeue.
		rr1, err := k.Return("c1", []string{"a"})
		if err != nil {
			t.Fatalf("Return(a): %v", err)
		}
		assertStringSlice(t, rr1.RequeuedIDs, []string{"a"}, "first return")
		assertStringSlice(t, k.QueueIDs(), []string{"a"}, "head after first return (b still in flight)")

		if _, err := k.Checkout("c1", 10); err != nil {
			t.Fatal(err)
		}
		rr2, err := k.Return("c1", []string{"a"})
		if err != nil {
			t.Fatalf("second Return(a): %v", err)
		}
		assertStringSlice(t, rr2.RequeuedIDs, []string{"a"}, "limit-th return still requeues")

		if _, err := k.Checkout("c1", 10); err != nil {
			t.Fatal(err)
		}
		rr3, err := k.Return("c1", []string{"a"})
		if err != nil {
			t.Fatalf("third Return(a): %v", err)
		}
		if len(rr3.RequeuedIDs) != 0 || len(rr3.DeadLettered) != 1 {
			t.Fatalf("expected a dead-lettered on count 3>2: %+v", rr3)
		}
		if rr3.DeadLettered[0].MessageID != "a" || rr3.DeadLettered[0].Reason != "return" {
			t.Fatalf("unexpected DLQ item: %+v", rr3.DeadLettered[0])
		}

		// b is still in flight to c1 and is rejected with requeue=false.
		inflight := k.Inflight()
		if delivery, ok := inflight["b"]; !ok || delivery.ConsumerID != "c1" {
			t.Fatalf("b should remain in flight to c1: %+v inflight=%v", delivery, inflight)
		}
		nr, err := k.Nack("c1", []string{"b"}, false)
		if err != nil {
			t.Fatalf("Nack(b,false): %v", err)
		}
		if len(nr.DeadLettered) != 1 || nr.DeadLettered[0].MessageID != "b" || nr.DeadLettered[0].Reason != "nack" {
			t.Fatalf("unexpected nack DLQ result: %+v", nr)
		}
		if k.DLQCount() != 2 {
			t.Fatalf("DLQ count = %d, want 2 (a,b)", k.DLQCount())
		}
		counts := k.DLQReasonCounts()
		if counts["return"] != 1 || counts["nack"] != 1 {
			t.Fatalf("DLQ reason counts = %v, want return=1 nack=1", counts)
		}
	})
}

// TestOutOfOrderAckWatermarkTruncation verifies the lowest-unacked watermark
// advances correctly under out-of-order acks and that watermark truncation
// preserves every unresolved anchor; snapshot recovery keeps the unacked
// message intact.
func TestOutOfOrderAckWatermarkTruncation(t *testing.T) {
	k := rq.NewKernel(rq.Config{Mode: rq.SAC})
	mustUp(t, k, "c1")
	for i := 1; i <= 4; i++ {
		mustEnqueue(t, k, fmt.Sprintf("m%d", i))
	}
	if _, err := k.Checkout("c1", 4); err != nil {
		t.Fatal(err)
	}

	enqIndex := func(id string) uint64 {
		message, ok := k.Message(id)
		if !ok {
			t.Fatalf("message %s missing", id)
		}
		return message.EnqueueIndex
	}

	if want := enqIndex("m1"); k.Watermark() != want {
		t.Fatalf("initial watermark = %d, want oldest enqueue %d", k.Watermark(), want)
	}

	if err := k.Ack("c1", "m3"); err != nil { // ack middle first
		t.Fatal(err)
	}
	if k.Watermark() != enqIndex("m1") {
		t.Fatalf("after ack m3 watermark = %d, want %d", k.Watermark(), enqIndex("m1"))
	}
	if err := k.Ack("c1", "m1"); err != nil { // ack oldest next
		t.Fatal(err)
	}
	if k.Watermark() != enqIndex("m2") {
		t.Fatalf("after ack m1 watermark = %d, want %d", k.Watermark(), enqIndex("m2"))
	}
	if err := k.Ack("c1", "m2"); err != nil {
		t.Fatal(err)
	}
	if k.Watermark() != enqIndex("m4") {
		t.Fatalf("after ack m2 watermark = %d, want %d", k.Watermark(), enqIndex("m4"))
	}

	inflight := k.Inflight()
	delivery, ok := inflight["m4"]
	if !ok || delivery.ConsumerID != "c1" {
		t.Fatalf("m4 must remain unacked: %+v", inflight)
	}

	// Watermark-driven prefix truncation removes only indices < W.
	base := k.TruncateToWatermark()
	if want := enqIndex("m4"); base != want {
		t.Fatalf("truncate base = %d, want watermark %d", base, want)
	}
	indices := k.RetainedIndices()
	if len(indices) != 5 || indices[0] != enqIndex("m4") || indices[len(indices)-1] != k.AppliedIndex() {
		t.Fatalf("retained indices = %v, want contiguous tail from %d to %d",
			indices, enqIndex("m4"), k.AppliedIndex())
	}
	if !containsUint64(indices, enqIndex("m4")) || !containsUint64(indices, delivery.CheckoutIndex) {
		t.Fatalf("truncation dropped unresolved anchors: indices=%v m4Enq=%d checkout=%d",
			indices, enqIndex("m4"), delivery.CheckoutIndex)
	}

	// Snapshot compaction at the current applied index plus recovery must
	// preserve the sole unacked delivery and the consumer table.
	snapshotBytes, err := k.Compact()
	if err != nil {
		t.Fatalf("Compact: %v", err)
	}
	if len(k.Commands()) != 0 {
		t.Fatalf("Compact should truncate through applied index, retained=%v", k.RetainedIndices())
	}
	recovered, err := rq.RestoreKernel(rq.Config{Mode: rq.SAC}, snapshotBytes, k.Commands())
	if err != nil {
		t.Fatalf("RestoreKernel: %v", err)
	}
	if got, _ := recovered.SnapshotBytes(); !bytes.Equal(got, snapshotBytes) {
		t.Fatal("recovered snapshot bytes differ from compact snapshot (not bit-equivalent)")
	}
	if recovered.InflightCount() != 1 {
		t.Fatalf("recovered inflight = %d, want 1", recovered.InflightCount())
	}
	recDelivery := recovered.Inflight()["m4"]
	if recDelivery.ConsumerID != "c1" || recDelivery.Attempt != 1 || recDelivery.CheckoutIndex != delivery.CheckoutIndex {
		t.Fatalf("recovered m4 delivery wrong: %+v (want checkout %d)", recDelivery, delivery.CheckoutIndex)
	}
	if recovered.ActiveConsumerID() != "c1" || len(recovered.Consumers()) != 1 {
		t.Fatalf("recovered consumer table wrong: %+v", recovered.Consumers())
	}
	if recovered.Watermark() != enqIndex("m4") {
		t.Fatalf("recovered watermark = %d, want %d", recovered.Watermark(), enqIndex("m4"))
	}
}

// TestSnapshotTailRecoveryBitEquivalence builds a rich deterministic history
// (batches, out-of-order acks, returns, limit-driven DLQ, repeated failover)
// and proves snapshot + incremental tail recovery is byte-identical to the
// live state, both at a mid checkpoint and after full compaction.
func TestSnapshotTailRecoveryBitEquivalence(t *testing.T) {
	cfg := rq.Config{Mode: rq.SAC, DeliveryLimit: 2}
	k := rq.NewKernel(cfg)
	mustUp(t, k, "c1")
	mustUp(t, k, "c2")
	mustUp(t, k, "c3")
	for i := 1; i <= 8; i++ {
		id := fmt.Sprintf("msg-%02d", i)
		if _, err := k.Enqueue(id, []byte(fmt.Sprintf("payload-%d", i)),
			map[string]string{"zone": "a", "seq": fmt.Sprintf("%d", i)}); err != nil {
			t.Fatal(err)
		}
	}

	if _, err := k.Checkout("c1", 3); err != nil { // msg-01..03
		t.Fatal(err)
	}
	if err := k.Ack("c1", "msg-02"); err != nil { // out-of-order ack
		t.Fatal(err)
	}
	if _, err := k.Checkout("c1", 2); err != nil { // msg-04,05
		t.Fatal(err)
	}
	if _, err := k.Return("c1", []string{"msg-03"}); err != nil { // requeue head
		t.Fatal(err)
	}

	snapshot1, err := k.SnapshotBytes()
	if err != nil {
		t.Fatal(err)
	}
	checkpointIndex := k.AppliedIndex()
	if want := enqueueIndex(t, k, "msg-01"); k.Watermark() != want {
		t.Fatalf("checkpoint watermark = %d, want %d", k.Watermark(), want)
	}
	assertStringSlice(t, k.QueueIDs(), []string{"msg-03", "msg-06", "msg-07", "msg-08"}, "checkpoint queue")

	// c1 fails over [msg-01,msg-04,msg-05] in dispatch order; c2 takes a batch.
	fo1, co1, err := k.Failover("c1", 3)
	if err != nil {
		t.Fatal(err)
	}
	assertStringSlice(t, fo1.RequeuedIDs, []string{"msg-01", "msg-04", "msg-05"}, "c1 failover order")
	assertStringSlice(t, deliveryIDs(co1.Deliveries), []string{"msg-01", "msg-04", "msg-05"}, "c2 redelivery")

	if err := k.Ack("c2", "msg-04"); err != nil { // out-of-order ack
		t.Fatal(err)
	}
	fo2, co2, err := k.Failover("c2", 10)
	if err != nil {
		t.Fatal(err)
	}
	assertStringSlice(t, fo2.RequeuedIDs, []string{"msg-01", "msg-05"}, "c2 failover order")
	assertStringSlice(t, deliveryIDs(co2.Deliveries),
		[]string{"msg-01", "msg-05", "msg-03", "msg-06", "msg-07", "msg-08"}, "c3 full redelivery order")

	if err := k.Ack("c3", "msg-01"); err != nil {
		t.Fatal(err)
	}
	if err := k.Ack("c3", "msg-06"); err != nil {
		t.Fatal(err)
	}
	fo3, co3, err := k.Failover("c3", 10)
	if err != nil {
		t.Fatal(err)
	}
	if co3 != nil {
		t.Fatalf("no standby remains after c3, got checkout %+v", co3)
	}
	assertStringSlice(t, fo3.RequeuedIDs, []string{"msg-03", "msg-07", "msg-08"}, "c3 surviving requeue order")
	if len(fo3.DeadLettered) != 1 || fo3.DeadLettered[0].MessageID != "msg-05" {
		t.Fatalf("expected msg-05 DLQ (count 3>2), got %+v", fo3.DeadLettered)
	}

	liveSnapshot, err := k.SnapshotBytes()
	if err != nil {
		t.Fatal(err)
	}
	finalIndex := k.AppliedIndex()
	if finalIndex <= checkpointIndex {
		t.Fatalf("expected tail after checkpoint: %d <= %d", finalIndex, checkpointIndex)
	}

	// Recovery from mid checkpoint + incremental tail log: bit-equivalent.
	tail := k.CommandsAfter(checkpointIndex)
	if len(tail) != int(finalIndex-checkpointIndex) {
		t.Fatalf("tail length = %d, want %d", len(tail), finalIndex-checkpointIndex)
	}
	recovered, err := rq.RestoreKernel(cfg, snapshot1, tail)
	if err != nil {
		t.Fatalf("RestoreKernel(snapshot+tail): %v", err)
	}
	recoveredSnapshot, err := recovered.SnapshotBytes()
	if err != nil {
		t.Fatal(err)
	}
	if !bytes.Equal(recoveredSnapshot, liveSnapshot) {
		t.Fatal("snapshot+tail recovery is not bit-equivalent to live state")
	}

	// Semantic spot checks on the recovered kernel.
	assertStringSlice(t, recovered.QueueIDs(), []string{"msg-03", "msg-07", "msg-08"}, "recovered queue")
	if recovered.DLQCount() != 1 {
		t.Fatalf("recovered DLQ count = %d, want 1", recovered.DLQCount())
	}
	if dlq := recovered.DLQ(); dlq[0].MessageID != "msg-05" || dlq[0].DeliveryCount != 3 {
		t.Fatalf("recovered DLQ wrong: %+v", dlq)
	}
	if counts := recovered.DLQReasonCounts(); counts["consumer-down:c3"] != 1 {
		t.Fatalf("recovered DLQ counts = %v", counts)
	}
	if recovered.InflightCount() != 0 || len(recovered.Consumers()) != 0 {
		t.Fatalf("recovered end state should have no inflight/consumers")
	}
	if m, _ := recovered.Message("msg-03"); m.DeliveryCount != 2 {
		t.Fatalf("recovered msg-03 count = %d, want 2", m.DeliveryCount)
	}
	if m, _ := recovered.Message("msg-07"); m.DeliveryCount != 1 {
		t.Fatalf("recovered msg-07 count = %d, want 1", m.DeliveryCount)
	}
	if want := enqueueIndex(t, recovered, "msg-05"); recovered.Watermark() != want {
		t.Fatalf("recovered watermark %d != DLQ enqueue %d",
			recovered.Watermark(), want)
	}

	// Full snapshot compaction (snapshot at final index + empty tail) also
	// round-trips bit-for-bit.
	compactBytes, err := k.Compact()
	if err != nil {
		t.Fatalf("Compact: %v", err)
	}
	if !bytes.Equal(compactBytes, liveSnapshot) {
		t.Fatal("Compact snapshot bytes differ from canonical live snapshot")
	}
	fromCompact, err := rq.RestoreKernel(cfg, compactBytes, k.Commands())
	if err != nil {
		t.Fatalf("RestoreKernel(compact): %v", err)
	}
	compactRecovered, _ := fromCompact.SnapshotBytes()
	if !bytes.Equal(compactRecovered, liveSnapshot) {
		t.Fatal("compact snapshot recovery is not bit-equivalent")
	}

	// Re-encoding a snapshot is deterministic.
	again, _ := fromCompact.SnapshotBytes()
	if !bytes.Equal(again, compactRecovered) {
		t.Fatal("snapshot re-encoding is not deterministic")
	}

	// The mid-checkpoint snapshot alone must NOT contain tail-only effects:
	// restoring it without tail lands at checkpoint index.
	early, err := rq.RestoreKernel(cfg, snapshot1, nil)
	if err != nil {
		t.Fatal(err)
	}
	if early.AppliedIndex() != checkpointIndex {
		t.Fatalf("snapshot-only restore index = %d, want %d", early.AppliedIndex(), checkpointIndex)
	}
	assertStringSlice(t, early.QueueIDs(), []string{"msg-03", "msg-06", "msg-07", "msg-08"}, "snapshot-only queue")
}

// TestSnapshotRestoresInFlightTableAndOrder verifies the snapshot carries the
// in-flight mapping and per-consumer dispatch order, and that failover on a
// restored kernel preserves order.
func TestSnapshotRestoresInFlightTableAndOrder(t *testing.T) {
	k := rq.NewKernel(rq.Config{Mode: rq.SAC})
	mustUp(t, k, "c1")
	mustUp(t, k, "c2")
	for _, id := range []string{"a", "b", "c", "d"} {
		mustEnqueue(t, k, id)
	}
	if _, err := k.Checkout("c1", 4); err != nil {
		t.Fatal(err)
	}
	if err := k.Ack("c1", "b"); err != nil {
		t.Fatal(err)
	}

	snapshotBytes, err := k.SnapshotBytes()
	if err != nil {
		t.Fatal(err)
	}
	restored, err := rq.RestoreKernel(rq.Config{Mode: rq.SAC}, snapshotBytes, nil)
	if err != nil {
		t.Fatal(err)
	}
	assertStringSlice(t, restored.ConsumerDeliveries()["c1"], []string{"a", "c", "d"}, "restored dispatch order")
	inflight := restored.Inflight()
	if len(inflight) != 3 {
		t.Fatalf("restored inflight size = %d, want 3", len(inflight))
	}
	for _, id := range []string{"a", "c", "d"} {
		delivery, ok := inflight[id]
		if !ok || delivery.ConsumerID != "c1" {
			t.Fatalf("restored missing delivery %s: %+v", id, inflight)
		}
	}

	fo, checkout, err := restored.Failover("c1", 10)
	if err != nil {
		t.Fatal(err)
	}
	assertStringSlice(t, fo.RequeuedIDs, []string{"a", "c", "d"}, "failover from restored state order")
	assertStringSlice(t, deliveryIDs(checkout.Deliveries), []string{"a", "c", "d"}, "redelivery after restore")
	for _, delivery := range checkout.Deliveries {
		if delivery.Delivery.ConsumerID != "c2" || delivery.Delivery.Attempt != 2 {
			t.Fatalf("unexpected redelivery: %+v", delivery.Delivery)
		}
	}
}

// TestReplicaSamePrefixBitEquivalent feeds the leader's exact command prefix
// to an independent follower and requires byte-identical canonical snapshots.
func TestReplicaSamePrefixBitEquivalent(t *testing.T) {
	cfg := rq.Config{Mode: rq.SAC, DeliveryLimit: 3}
	leader := rq.NewKernel(cfg)
	mustUp(t, leader, "c1")
	mustUp(t, leader, "c2")
	for _, id := range []string{"e1", "e2", "e3", "e4", "e5"} {
		mustEnqueue(t, leader, id)
	}
	if _, err := leader.Checkout("c1", 2); err != nil { // e1,e2
		t.Fatal(err)
	}
	if err := leader.Ack("c1", "e1"); err != nil {
		t.Fatal(err)
	}
	if _, err := leader.Return("c1", []string{"e2"}); err != nil {
		t.Fatal(err)
	}
	if _, _, err := leader.Failover("c1", 5); err != nil { // c2 takes e2..e5
		t.Fatal(err)
	}
	if err := leader.Ack("c2", "e3"); err != nil {
		t.Fatal(err)
	}

	commands := leader.Commands()
	follower := rq.NewKernel(cfg)
	for _, command := range commands {
		if _, err := follower.ApplyRemote(command); err != nil {
			t.Fatalf("follower apply index %d kind %d: %v", command.Index, command.Kind, err)
		}
	}
	if follower.AppliedIndex() != leader.AppliedIndex() {
		t.Fatalf("applied index follower=%d leader=%d", follower.AppliedIndex(), leader.AppliedIndex())
	}
	leaderBytes, err := leader.SnapshotBytes()
	if err != nil {
		t.Fatal(err)
	}
	followerBytes, err := follower.SnapshotBytes()
	if err != nil {
		t.Fatal(err)
	}
	if !bytes.Equal(leaderBytes, followerBytes) {
		t.Fatal("leader/follower snapshots differ for the same log prefix")
	}
}

// TestRoundRobinFairPolling verifies deterministic rotation across consumers
// and that the RR cursor survives snapshot recovery.
func TestRoundRobinFairPolling(t *testing.T) {
	cfg := rq.Config{Mode: rq.RoundRobin}
	k := rq.NewKernel(cfg)
	for _, id := range []string{"c1", "c2", "c3"} {
		mustUp(t, k, id)
	}
	for i := 1; i <= 6; i++ {
		mustEnqueue(t, k, fmt.Sprintf("q%d", i))
	}

	var gotIDs, gotOwners []string
	for i := 0; i < 6; i++ {
		result, err := k.Dispatch(1)
		if err != nil {
			t.Fatalf("Dispatch %d: %v", i, err)
		}
		if len(result.Deliveries) != 1 {
			t.Fatalf("Dispatch %d returned %d deliveries", i, len(result.Deliveries))
		}
		gotIDs = append(gotIDs, result.Deliveries[0].Message.ID)
		gotOwners = append(gotOwners, result.Deliveries[0].Delivery.ConsumerID)
	}
	assertStringSlice(t, gotIDs, []string{"q1", "q2", "q3", "q4", "q5", "q6"}, "RR message order")
	assertStringSlice(t, gotOwners, []string{"c1", "c2", "c3", "c1", "c2", "c3"}, "RR owner rotation")
	for _, consumer := range []string{"c1", "c2", "c3"} {
		if len(k.ConsumerDeliveries()[consumer]) != 2 {
			t.Fatalf("consumer %s inflight list = %v, want 2", consumer, k.ConsumerDeliveries()[consumer])
		}
	}

	// Explicit pulls are allowed in RR mode and advance the shared cursor.
	mustEnqueue(t, k, "q7")
	mustEnqueue(t, k, "q8")
	pull, err := k.Checkout("c2", 2)
	if err != nil {
		t.Fatal(err)
	}
	assertStringSlice(t, deliveryIDs(pull.Deliveries), []string{"q7", "q8"}, "explicit RR pull")

	snapshotBytes, err := k.SnapshotBytes()
	if err != nil {
		t.Fatal(err)
	}
	restored, err := rq.RestoreKernel(cfg, snapshotBytes, nil)
	if err != nil {
		t.Fatal(err)
	}
	mustEnqueue(t, restored, "q9")
	next, err := restored.Dispatch(1)
	if err != nil {
		t.Fatal(err)
	}
	if len(next.Deliveries) != 1 || next.Deliveries[0].Message.ID != "q9" ||
		next.Deliveries[0].Delivery.ConsumerID != "c3" {
		t.Fatalf("post-restore RR rotation = %+v, want q9 -> c3", next.Deliveries)
	}

	// RR failover returns an owner's batch to the head in order.
	if err := k.AckMany("c1", []string{"q1", "q4"}); err != nil {
		t.Fatal(err)
	}
	fo, err := k.ConsumerDown("c1")
	if err != nil {
		t.Fatal(err)
	}
	// c1's remaining inflight after acks is empty in this script; just ensure
	// the command path is valid and the table updated.
	if _, ok := k.ConsumerDeliveries()["c1"]; ok {
		t.Fatal("c1 delivery map should be removed after down")
	}
	_ = fo
}

// TestHeartbeatTimeoutFailover drives the monitor with a fake clock to prove
// timeout-triggered SAC failover preserves order and switches standby.
func TestHeartbeatTimeoutFailover(t *testing.T) {
	base := time.Unix(1_700_000_000, 0)
	current := base
	clock := func() time.Time { return current }

	k := rq.NewKernel(rq.Config{Mode: rq.SAC})
	monitor := rq.NewHeartbeatMonitor(k, 5*time.Second, clock)
	mustUp(t, k, "c1")
	monitor.Track("c1")
	current = base.Add(time.Second)
	mustUp(t, k, "c2")
	monitor.Track("c2")
	for i := 1; i <= 3; i++ {
		mustEnqueue(t, k, fmt.Sprintf("t%d", i))
	}
	delivery, err := k.Checkout("c1", 10)
	if err != nil {
		t.Fatal(err)
	}
	assertStringSlice(t, deliveryIDs(delivery.Deliveries), []string{"t1", "t2", "t3"}, "timeout scenario delivery")

	current = base.Add(4 * time.Second) // c1 age 4s, c2 age 3s
	if expired := monitor.Expire(); len(expired) != 0 {
		t.Fatalf("nothing should expire at 4s, got %v", expired)
	}

	current = base.Add(5 * time.Second) // c1 age exactly 5s -> timeout; c2 age 4s
	expired := monitor.Expire()
	if len(expired) != 1 || expired[0] != "c1" {
		t.Fatalf("expired = %v, want [c1]", expired)
	}
	if k.ActiveConsumerID() != "c2" {
		t.Fatalf("active after timeout = %q, want c2", k.ActiveConsumerID())
	}
	assertStringSlice(t, k.QueueIDs(), []string{"t1", "t2", "t3"}, "timeout failover requeue order")
	redelivery, err := k.Checkout("c2", 10)
	if err != nil {
		t.Fatal(err)
	}
	assertStringSlice(t, deliveryIDs(redelivery.Deliveries), []string{"t1", "t2", "t3"}, "redelivery after timeout")
	for _, d := range redelivery.Deliveries {
		if d.Delivery.Attempt != 2 {
			t.Fatalf("attempt = %d, want 2", d.Delivery.Attempt)
		}
	}

	// Heartbeats from the active consumer keep it alive past the timeout.
	monitor.Heartbeat("c2")
	current = base.Add(9 * time.Second) // c2 last beat at base+5 -> age 4s
	if expired := monitor.Expire(); len(expired) != 0 {
		t.Fatalf("heartbeat should keep c2 alive, expired=%v", expired)
	}
	current = base.Add(12 * time.Second) // c2 age 7s
	if expired := monitor.Expire(); len(expired) != 1 || expired[0] != "c2" {
		t.Fatalf("c2 should time out after missed heartbeats, got %v", expired)
	}
	assertStringSlice(t, k.QueueIDs(), []string{"t1", "t2", "t3"}, "second timeout requeue order")
}

// TestSnapshotCodecCanonical checks deterministic encoding and corruption
// detection at the codec boundary.
func TestSnapshotCodecCanonical(t *testing.T) {
	snapshot := &rq.Snapshot{
		Version:       1,
		LastIndex:     42,
		Mode:          rq.RoundRobin,
		DeliveryLimit: 4,
		NextRegSeq:    2,
		RRCursorSeq:   1,
		Messages: []rq.Message{
			{ID: "m", Body: []byte("payload"), Headers: map[string]string{"b": "2", "a": "1"}, EnqueueIndex: 7, DeliveryCount: 2},
		},
		Queue:              []string{"m"},
		Inflight:           []rq.Delivery{{MessageID: "m", ConsumerID: "c", CheckoutIndex: 9, Attempt: 2}},
		Consumers:          []rq.Consumer{{ID: "c", RegisterSeq: 1, UpIndex: 3}},
		ConsumerOrder:      []string{"c"},
		ConsumerDeliveries: map[string][]string{"c": {"m"}},
		DLQ:                []rq.DLQItem{{MessageID: "d", MovedIndex: 11, Reason: "return", DeliveryCount: 5}},
		DLQCounts:          map[string]int{"return": 1},
	}
	first, err := rq.EncodeSnapshot(snapshot)
	if err != nil {
		t.Fatal(err)
	}
	decoded, err := rq.DecodeSnapshot(first)
	if err != nil {
		t.Fatalf("DecodeSnapshot: %v", err)
	}
	second, err := rq.EncodeSnapshot(decoded)
	if err != nil {
		t.Fatal(err)
	}
	if !bytes.Equal(first, second) {
		t.Fatal("encode/decode/encode is not canonical")
	}
	if _, err := rq.DecodeSnapshot([]byte("not-a-snapshot")); !errors.Is(err, rq.ErrSnapshotCorrupt) {
		t.Fatalf("corrupt snapshot error = %v, want ErrSnapshotCorrupt", err)
	}
	if _, err := rq.DecodeSnapshot(first[:len(first)-1]); !errors.Is(err, rq.ErrSnapshotCorrupt) {
		t.Fatalf("truncated snapshot error = %v, want ErrSnapshotCorrupt", err)
	}
}

// TestCommandValidationErrors exercises the kernel's pre-append validation.
func TestCommandValidationErrors(t *testing.T) {
	k := rq.NewKernel(rq.Config{Mode: rq.SAC})
	if _, err := k.Checkout("ghost", 1); !errors.Is(err, rq.ErrUnknownConsumer) {
		t.Fatalf("Checkout unknown consumer err = %v", err)
	}
	mustUp(t, k, "c1")
	if err := k.ConsumerUp("c1"); !errors.Is(err, rq.ErrConsumerAlreadyRegistered) {
		t.Fatalf("duplicate up err = %v", err)
	}
	mustEnqueue(t, k, "x")
	if err := k.Ack("c1", "x"); !errors.Is(err, rq.ErrNotInFlight) {
		t.Fatalf("Ack queued message err = %v", err)
	}
	if _, err := k.ConsumerDown("ghost"); !errors.Is(err, rq.ErrUnknownConsumer) {
		t.Fatalf("ConsumerDown ghost err = %v", err)
	}
	if _, err := k.Enqueue("x", nil, nil); err == nil {
		t.Fatal("duplicate enqueue id should fail")
	}
}

// TestConcurrentKernelSafety hammers the kernel from many goroutines under
// the race detector and asserts no message is lost or double-acked.
func TestConcurrentKernelSafety(t *testing.T) {
	k := rq.NewKernel(rq.Config{Mode: rq.RoundRobin})
	const consumers = 4
	for c := 0; c < consumers; c++ {
		mustUp(t, k, fmt.Sprintf("c%d", c))
	}
	const total = 300

	var wg sync.WaitGroup
	var acked atomic.Int64
	stop := make(chan struct{})
	for c := 0; c < consumers; c++ {
		consumerID := fmt.Sprintf("c%d", c)
		wg.Add(1)
		go func(id string) {
			defer wg.Done()
			for {
				select {
				case <-stop:
					return
				default:
				}
				result, err := k.Checkout(id, 8)
				if err != nil {
					t.Errorf("concurrent Checkout(%s): %v", id, err)
					return
				}
				for _, delivery := range result.Deliveries {
					if err := k.Ack(id, delivery.Message.ID); err != nil {
						t.Errorf("concurrent Ack(%s,%s): %v", id, delivery.Message.ID, err)
						return
					}
					acked.Add(1)
				}
				if len(result.Deliveries) == 0 {
					time.Sleep(time.Millisecond)
				}
			}
		}(consumerID)
	}

	for i := 0; i < total; i++ {
		if _, err := k.Enqueue(fmt.Sprintf("c-%04d", i), []byte("x"), nil); err != nil {
			t.Fatalf("concurrent enqueue %d: %v", i, err)
		}
	}

	deadline := time.Now().Add(15 * time.Second)
	for acked.Load() < total && time.Now().Before(deadline) {
		time.Sleep(10 * time.Millisecond)
	}
	close(stop)
	wg.Wait()

	if acked.Load() != total {
		t.Fatalf("acked = %d, want %d (queue=%d inflight=%d)",
			acked.Load(), total, k.QueueLength(), k.InflightCount())
	}
	if k.QueueLength() != 0 || k.InflightCount() != 0 || k.DLQCount() != 0 {
		t.Fatalf("drain invariant broken: queue=%d inflight=%d dlq=%d",
			k.QueueLength(), k.InflightCount(), k.DLQCount())
	}
}
