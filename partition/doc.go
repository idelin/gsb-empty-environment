// Package partition implements a zero-dependency, importable partition replica
// log with KIP-101-style leader epochs, dynamic ISR management, high-watermark
// advancement and epoch-based follower truncation.
//
// The package is intentionally in-process and deterministic: callers supply
// logical or wall-clock timestamps and drive Fetch, reconciliation, timeout and
// restart operations. The tests in consistency_test.go model multi-leader
// failover, crashes, restarts, divergent tails and consumer reads.
package partition
