// Package apf implements a self-contained, standard-library-only model of
// Kubernetes API Priority and Fairness (APF) for a cloud-native control-plane
// gateway.
//
// It provides three cooperating layers:
//
//   - Classification: FlowSchema rules are sorted by MatchingPrecedence and
//     matched exactly (with APF-style "*" wildcards) against request subjects
//     (User / Group / ServiceAccount), structured resource rules
//     (apiGroup/resource/verb/namespace) and non-resource URL paths. The
//     matched FlowSchema's FlowDistinguisherMethod derives a flow key
//     (ByUser / ByNamespace).
//
//   - Shuffle sharding: a FlowDistinguisher is hashed deterministically into
//     a hand of HandSize queue indices out of Queues shards; the shard with the
//     lightest current backlog in that hand receives the request. A per-shard
//     QueueLengthLimit bounds waiting requests and overflow is rejected.
//
//   - Virtual-time Seat-Based Fair Queuing (SBFQ): every PriorityLevel owns a
//     seat budget and a set of shard FIFO queues. Requests carry a
//     WorkEstimate; their seat width is derived from it (with a mandatory
//     InitialSeats floor). Virtual finish tags are measured in seat-seconds
//     (seats x estimated duration) and the dispatcher serves the queue head
//     with the smallest tag that currently fits. Waiting requests past
//     MaxQueueWait are evicted.
//
//   - Cross-priority borrowing: a level's BorrowingLimitPercent caps the seats
//     it may borrow (BorrowingCL = round(NominalCL * pct/100), pct may exceed
//     100) and LendablePercent caps what it lends from idle nominal seats
//     (LendableCL = round(NominalCL * pct/100), 0..100). A higher-Priority
//     level that cannot fit reclaims borrowed leases held by lower-priority
//     running requests; the preempted requests are requeued and retry, so no
//     tenant is permanently starved.
//
// The Scheduler is driven by an explicit virtual clock: Enqueue/Admit place
// requests, Dispatch runs one scheduling pass and Advance moves virtual time,
// completing estimated work and evicting timed-out waiters. All exported
// methods are safe for concurrent use.
//
// Typical usage:
//
//	sched, err := apf.NewScheduler(apf.Config{
//	    Schemas: []apf.FlowSchema{ /* ... */ },
//	    Levels:  []apf.PriorityLevelConfig{ /* ... */ },
//	})
//	h, err := sched.Admit(apf.Request{Username: "controller-a", Resource: "pods"})
//	for !h.Info().Terminal() {
//	    sched.Advance(5 * time.Millisecond)
//	}
package apf
