// Package gcra provides an exact integer-nanosecond Generic Cell Rate
// Algorithm limiter and a sharded batch-lease quota coordination layer for
// distributed API gateways.
//
// The central Coordinator keeps one GCRA TAT per quota key and routes keys to
// fixed shards. Edge Node instances keep adaptive local lease caches, fetch
// batches through the LeaseFetcher protocol, settle expired leases, and use a
// bounded per-node fallback GCRA when the coordinator is unreachable. The
// package uses only the Go standard library.
package gcra
