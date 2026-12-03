// Package saga implements a durable, write-ahead-logged Saga state machine
// with strict reverse-order compensation and crash recovery.
//
// # Transaction model
//
// A Definition is a sequence of Stages. A linear Stage runs its steps in
// order. A parallel Stage fans its steps out concurrently and waits for every
// branch to settle. A Step is either a forward/compensation action pair or an
// inline nested Definition. Every successful leaf, including nested-saga
// leaves, participates in one global completion order recorded in the journal.
// Backward recovery compensates that order strictly in reverse.
//
// Before the pivot transaction commits, a permanent (business-rejection)
// failure immediately starts backward recovery. Transient failures are retried
// according to the forward policy and only exhaust into backward recovery when
// their attempt budget is spent. Compensation uses a separate coordination
// policy. A transient compensation failure retries the same step and never
// advances to an earlier step. A permanently failing compensation stops the
// recovery at that step, leaving earlier steps uncompensated rather than
// silently skipping them.
//
// Once a declared pivot leaf succeeds, the run is irreversible. Later
// failures are retried forward, including otherwise-permanent business
// rejections, and backward recovery is forbidden. If forward retries exhaust
// after the pivot, the engine returns ErrForwardOnlyStalled and leaves the
// durable state for an operator or a later Run with a larger budget.
// A pivot declared inside a nested definition is global to the enclosing run.
//
// # Durability and recovery
//
// Engine writes saga_started, step_started, step_succeeded, step_failed,
// saga_compensating, compensation_started, compensation_succeeded,
// compensation_skipped, compensation_failed, pivot_reached, saga_committed,
// and saga_compensated records. FileJournal fsyncs every append before
// returning. Run loads the journal, rebuilds state, skips already committed
// forward steps, resumes pending forward attempts, and either resumes
// compensation at the exact in-flight step or completes a previously started
// compensation sequence.
//
// A crash can occur after an external side effect but before its success
// record is durable. Such an action is in doubt, so every Action receives a
// stable Scope.IdempotencyKey. Forward and compensation actions must be
// idempotent under that key; the key does not change across retries, crashes,
// or recovery. A step whose success record is durable is never executed
// forward again, and a compensation whose success record is durable is never
// executed again.
//
// # Example
//
//	journal, _ := saga.NewFileJournal("/var/lib/orchestrator/saga-wal")
//	engine, _ := saga.NewEngine(journal, saga.Options{})
//
//	def := &saga.Definition{
//	    Name: "provision",
//	    PivotStep: "commit/bind",
//	    ForwardPolicy: saga.RetryPolicy{MaxAttempts: 3},
//	    CompensationPolicy: saga.RetryPolicy{MaxAttempts: 5},
//	    Stages: []saga.Stage{
//	        {ID: "reserve", Steps: []saga.Step{{
//	            ID: "quota",
//	            Forward: func(ctx context.Context, s *saga.Scope) error { return reserve(ctx, s.IdempotencyKey) },
//	            Compensate: func(ctx context.Context, s *saga.Scope) error { return release(ctx, s.IdempotencyKey) },
//	        }}},
//	        {ID: "parallel", Parallel: true, Steps: []saga.Step{
//	            {ID: "network", Forward: attachNetwork, Compensate: detachNetwork},
//	            {ID: "storage", Forward: mountStorage, Compensate: unmountStorage},
//	        }},
//	    },
//	}
//
//	result, err := engine.Run(ctx, "provision-42", def)
//	// result.Status is committed or compensated; a failed branch has caused
//	// every completed step to be compensated in strict reverse order.
package saga
