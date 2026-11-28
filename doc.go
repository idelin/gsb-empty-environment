// Package tsdb implements a zero-dependency, Prometheus-compatible time
// series storage core: Gorilla XOR chunk encoding (delta-of-delta
// timestamps + IEEE-754 XOR float compression), an out-of-order (OOO)
// head buffer guarded by an out_of_order_time_window, tombstone-aware
// merge query iterators, and compaction of overlapping in-order/OOO
// blocks into fixed, aligned time windows with physical tombstone
// deletion and inverted index maintenance.
package tsdb
