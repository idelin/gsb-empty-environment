// Package chaos implements a dependency-free fault experiment orchestration
// and safety-fencing engine for site-reliability chaos engineering platforms.
//
// A [Plan] declaratively describes target selectors, injection actions
// (latency, packet loss, node isolation, ...), a hold duration and optional
// steady-state probes. [Engine.Run] enforces the hard blast-radius guardrails
// (maximum affected-instance percentage, per-service availability-zone spread
// and a protected-core label blocklist) and the process-wide coordination
// fence (no overlapping target sets or shared fault domains between concurrent
// runs) before any fault is injected.
//
// During the hold phase the engine evaluates steady-state probes at a fixed
// period and watches external kill-switch signals. A consecutive-failure
// threshold breach or a kill signal aborts the run; every injection that was
// actually applied is then recovered in reverse injection order through
// idempotent [Hook.Rollback] calls, with exponential-backoff retries. Targets
// that remain unrecovered are recorded in the residual dirty list and in the
// hash-chained audit [Ledger], which is always finalized for every run.
//
// The package only depends on the Go standard library.
package chaos
