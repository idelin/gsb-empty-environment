// Package bookkeeper implements the core Apache BookKeeper ledger
// protocol for a distributed log engine: striped entry placement with
// (E, Qw, Qa) quorums, pipelined single-writer appends with ordered
// LAC (Last Add Confirmed) advancement, failure-driven ensemble
// changes guarded by versioned metadata CAS, and fence-based ledger
// recovery with tail repair and atomic close.
//
// The package has zero external dependencies. It ships an in-memory
// metadata store with compare-and-swap semantics and a simulated
// bookie with fault injection so the full protocol can be exercised
// deterministically in tests and simulations.
package bookkeeper
