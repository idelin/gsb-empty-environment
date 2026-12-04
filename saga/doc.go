// Package saga implements a persistent, embeddable Saga state machine for
// long-running microservice transactions, using only the Go standard library.
//
// A saga is modeled as a DAG of steps carrying one of three semantic markers:
//
//   - KindCompensatable: an ordinary step with an idempotent compensation
//     action; compensated in strict reverse topological order on rollback.
//   - KindPivot: the point of no return. At most one pivot may appear on any
//     path; once it commits, the saga never rolls back.
//   - KindRetriable: a mandatory post-pivot step driven forward until success.
//
// Every action invocation is preceded by a STEP_STARTED write-ahead record and
// followed by STEP_SUCCEEDED or STEP_FAILED. Each (sagaID, stepID, phase)
// gets a deterministic idempotency key reused across retries and replays.
// The FileLog is an fsynced JSON-lines WAL; a new Engine reopened on the same
// log rebuilds the state machine and converges to COMPLETED or COMPENSATED
// after arbitrary crashes, including a truncated tail.
//
// Typical usage:
//
//	graph, err := saga.NewGraph(steps...)
//	log, err := saga.OpenFileLog("saga.log")
//	engine, err := saga.NewEngine(saga.Config{
//	    SagaID: "order-123", Graph: graph, Handlers: handlers, Log: log,
//	})
//	status, err := engine.Run(ctx)
package saga
