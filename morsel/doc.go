// Package morsel implements a morsel-driven parallel pipeline executor with
// a centralized memory budget and graceful out-of-core spilling, in the
// style of modern vectorized analytical engines (e.g. DuckDB).
//
// A query is a DAG of Pipelines separated by pipeline breakers. Inside one
// pipeline, input rows are split into fixed-size morsels (DataChunks) that
// are dynamically dispatched to a pool of workers through a lock-free
// atomic counter, which eliminates static-partition skew. Each pipeline
// strictly follows the Sink -> Combine -> Finalize -> Unblock-Downstream
// barrier: only after every worker finished its local sink, all local
// states have been combined into the global state, and Finalize ran
// exactly once, are dependent pipelines unblocked.
//
// A centralized BufferManager accounts for every byte held by operators.
// When the budget is exhausted it asks registered Spillable operators (in
// priority order) to evict partitions to an injectable virtual BlockStore.
// Spilled partitions are read back under a controlled memory window during
// Finalize / probing, so resident memory never exceeds the budget.
//
// Any operator error or a satisfied LIMIT atomically cancels the whole
// query: workers stop picking up new morsels, and all occupied memory and
// temporary blocks are released before Run returns.
//
// The package ships two fully parallel physical operators built on the
// framework: a spilling parallel HashAggregate and a two-phase
// build/probe parallel HashJoin.
//
// It has zero dependencies outside the Go standard library.
package morsel
